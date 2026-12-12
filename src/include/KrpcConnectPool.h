#ifndef KRPC_CONNECT_POOL_H
#define KRPC_CONNECT_POOL_H

#include <string>
#include <unordered_map>
#include <atomic>
#include <mutex>
#include <memory>
#include <vector>
#include <cstdint>
#include "LockFreeQueue.h" // 引用之前写的无锁队列

struct ConnectionBucket
{
    // 使用无锁队列存放空闲的 fd(全局存储)
    std::unique_ptr<MPMCQueue<int>> free_fds;
    // 记录该地址当前已建立的连接总数（包括正在使用的和空闲的）
    std::atomic<int> active_count;

    ConnectionBucket(size_t capacity)
        : free_fds(new MPMCQueue<int>(capacity)), active_count(0) {}
};

class KrpcConnectPool
{
public:
    static KrpcConnectPool &GetInstance();

    // 借用连接:ip 为网络序,直接组成 key 与 sockaddr,免字符串拼接/解析
    int BorrowConnection(uint32_t ip, uint16_t port);

    // 归还连接
    void ReturnConnection(uint32_t ip, uint16_t port, int fd, bool is_bad = false);

    // 预热连接(仅入口保留字符串 API,内部转网络序)
    void WarmUp(const std::string &ip, uint16_t port, int count);

private:
    KrpcConnectPool();
    ~KrpcConnectPool();

    ConnectionBucket *find_or_create_bucket(uint32_t ip, uint16_t port);

    static uint64_t make_key(uint32_t ip, uint16_t port)
    {
        return (static_cast<uint64_t>(ip) << 16) | port;
    }

    int m_max_conn_per_node;
    // 全局 Bucket 映射表,key 为 (ip<<16)|port
    std::unordered_map<uint64_t, ConnectionBucket *> m_pools;
    std::mutex m_global_mtx; // 仅创建新 Bucket / 线程首次使用该桶时加锁
};

#endif
