#include "KrpcConnectPool.h"
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
#include "KrpcLogger.h"

// 假设每个 IP:Port 最多建立 1024 个长连接（必须是 2 的幂）
static const int MAX_CONN_SIZE = 1024;

// per-thread 桶指针缓存:热路径零 mutex、零 map 查找、零字符串。
// 注意:这里刻意不做 per-thread fd 囤积——多节点下哈希环让线程在多个桶间
// 切换,囤积会导致 fd 滞留线程栈、全局队列被掏空后新建打满上限而饿死。
// 桶指针缓存已消除原实现每次借还的全局锁/map 开销,fd 复用统一走 MPMC 队列。
static thread_local ConnectionBucket *t_bucket = nullptr;
static thread_local uint64_t t_bucket_key = 0;

KrpcConnectPool &KrpcConnectPool::GetInstance() {
    static KrpcConnectPool instance;
    return instance;
}

KrpcConnectPool::KrpcConnectPool() : m_max_conn_per_node(MAX_CONN_SIZE) {}

KrpcConnectPool::~KrpcConnectPool() {
    std::lock_guard<std::mutex> lock(m_global_mtx);
    for (auto &pair : m_pools) {
        int fd;
        while (pair.second->free_fds->pop(fd)) {
            close(fd);
        }
        delete pair.second;
    }
}

ConnectionBucket *KrpcConnectPool::find_or_create_bucket(uint32_t ip, uint16_t port) {
    uint64_t key = make_key(ip, port);
    std::lock_guard<std::mutex> lock(m_global_mtx);
    auto it = m_pools.find(key);
    if (it == m_pools.end()) {
        ConnectionBucket *b = new ConnectionBucket(MAX_CONN_SIZE);
        m_pools[key] = b;
        return b;
    }
    return it->second;
}

// 【新增核心功能】：预热连接
void KrpcConnectPool::WarmUp(const std::string &ip, uint16_t port, int count) {
    uint32_t ip_n = inet_addr(ip.c_str());
    ConnectionBucket *bucket = find_or_create_bucket(ip_n, port);

    int success_count = 0;
    for (int i = 0; i < count; ++i) {
        if (bucket->active_count.load(std::memory_order_relaxed) >= m_max_conn_per_node) break;

        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd == -1) continue;

        // 禁用Nagle
        int opt = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));

        struct sockaddr_in addr;
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = ip_n;

        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            bucket->active_count.fetch_add(1, std::memory_order_relaxed);
            if (!bucket->free_fds->push(fd)) {
                // 队列若满（理论上由 active_count 控制不会发生），则回滚
                close(fd);
                bucket->active_count.fetch_sub(1, std::memory_order_relaxed);
            } else {
                success_count++;
            }
        } else {
            close(fd);
        }
    }
    LOG(INFO) << "[ConnectPool] WarmUp complete: " << success_count
              << " connections ready for " << ip << ":" << port;
}

int KrpcConnectPool::BorrowConnection(uint32_t ip, uint16_t port) {
    uint64_t key = make_key(ip, port);

    // 1. per-thread 桶指针缓存:首次或换桶才走全局锁
    if (t_bucket == nullptr || t_bucket_key != key) {
        t_bucket = find_or_create_bucket(ip, port);
        t_bucket_key = key;
    }
    ConnectionBucket *bucket = t_bucket;

    // 2. 优先复用全局无锁队列中的空闲 fd
    int fd = -1;
    if (bucket->free_fds->pop(fd)) {
        return fd;
    }

    // 3. 无现成连接:动态新建(单次 relaxed fetch_add + 失败回滚)
    if (bucket->active_count.load(std::memory_order_relaxed) < m_max_conn_per_node) {
        if (bucket->active_count.fetch_add(1, std::memory_order_relaxed) < m_max_conn_per_node) {
            fd = socket(AF_INET, SOCK_STREAM, 0);
            if (fd == -1) {
                bucket->active_count.fetch_sub(1, std::memory_order_relaxed);
                return -1;
            }
            int opt = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));

            struct sockaddr_in addr;
            addr.sin_family = AF_INET;
            addr.sin_port = htons(port);
            addr.sin_addr.s_addr = ip;   // 网络序直接用

            if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
                return fd;
            }
            close(fd);
            bucket->active_count.fetch_sub(1, std::memory_order_relaxed);
            return -1;
        }
        bucket->active_count.fetch_sub(1, std::memory_order_relaxed);
    }
    return -1;
}

void KrpcConnectPool::ReturnConnection(uint32_t ip, uint16_t port, int fd, bool is_bad) {
    uint64_t key = make_key(ip, port);
    if (t_bucket == nullptr || t_bucket_key != key) {
        t_bucket = find_or_create_bucket(ip, port);
        t_bucket_key = key;
    }
    ConnectionBucket *bucket = t_bucket;

    if (is_bad) {
        close(fd);
        bucket->active_count.fetch_sub(1, std::memory_order_relaxed);
        return;
    }

    // 归还到全局无锁队列;队列满则关闭(active_count 回滚)
    if (!bucket->free_fds->push(fd)) {
        close(fd);
        bucket->active_count.fetch_sub(1, std::memory_order_relaxed);
    }
}
