#include "ConsistentHash.h"
#include "KrpcLogger.h"
#include <arpa/inet.h>
#include <cstdlib>
#include <iostream>

// CRC32 查找表 (完整版)
static const uint32_t kCrc32Table[256] = {
    0x00000000,
    0x77073096,
    0xee0e612c,
    0x990951ba,
    0x076dc419,
    0x706af48f,
    0xe963a535,
    0x9e6495a3,
    0x0edb8832,
    0x79dcb8a4,
    0xe0d5e91e,
    0x97d2d988,
    0x09b64c2b,
    0x7eb17cbd,
    0xe7b82d07,
    0x90bf1d91,
    0x1db71064,
    0x6ab020f2,
    0xf3b97148,
    0x84be41de,
    0x1adad47d,
    0x6ddde4eb,
    0xf4d4b551,
    0x83d385c7,
    0x136c9856,
    0x646ba8c0,
    0xfd62f97a,
    0x8a65c9ec,
    0x14015c4f,
    0x63066cd9,
    0xfa0f3d63,
    0x8d080df5,
    0x3b6e20c8,
    0x4c69105e,
    0xd56041e4,
    0xa2677172,
    0x3c03e4d1,
    0x4b04d447,
    0xd20d85fd,
    0xa50ab56b,
    0x35b5a8fa,
    0x42b2986c,
    0xdbbbc9d6,
    0xacbcf940,
    0x32d86ce3,
    0x45df5c75,
    0xdcd60dcf,
    0xabd13d59,
    0x26d930ac,
    0x51de003a,
    0xc8d75180,
    0xbfd06116,
    0x21b4f4b5,
    0x56b3c423,
    0xcfba9599,
    0xb8bda50f,
    0x2802b89e,
    0x5f058808,
    0xc60cd9b2,
    0xb10be924,
    0x2f6f7c87,
    0x58684c11,
    0xc1611dab,
    0xb6662d3d,
    0x76dc4190,
    0x01db7106,
    0x98d220bc,
    0xefd5102a,
    0x71b18589,
    0x06b6b51f,
    0x9fbfe4a5,
    0xe8b8d433,
    0x7807c9a2,
    0x0f00f934,
    0x9609a88e,
    0xe10e9818,
    0x7f6a0dbb,
    0x086d3d2d,
    0x91646c97,
    0xe6635c01,
    0x6b6b51f4,
    0x1c6c6162,
    0x856530d8,
    0xf262004e,
    0x6c0695ed,
    0x1b01a57b,
    0x8208f4c1,
    0xf50fc457,
    0x65b0d9c6,
    0x12b7e950,
    0x8bbeb8ea,
    0xfcb9887c,
    0x62dd1ddf,
    0x15da2d49,
    0x8cd37cf3,
    0xfbd44c65,
    0x4db26158,
    0x3ab551ce,
    0xa3bc0074,
    0xd4bb30e2,
    0x4adfa541,
    0x3dd895d7,
    0xa4d1c46d,
    0xd3d6f4fb,
    0x4369e96a,
    0x346ed9fc,
    0xad678846,
    0xda60b8d0,
    0x44042d73,
    0x33031de5,
    0xaa0a4c5f,
    0xdd0d7cc9,
    0x5005713c,
    0x270241aa,
    0xbe0b1010,
    0xc90c2086,
    0x5768b525,
    0x206f85b3,
    0xb966d409,
    0xce61e49f,
    0x5edef90e,
    0x29d9c998,
    0xb0d09822,
    0xc7d7a8b4,
    0x59b33d17,
    0x2eb40d81,
    0xb7bd5c3b,
    0xc0ba6cad,
    0xedb88320,
    0x9abfb3b6,
    0x03b6e20c,
    0x74b1d29a,
    0xead54739,
    0x9dd277af,
    0x04db2615,
    0x73dc1683,
    0xe3630b12,
    0x94643b84,
    0x0d6d6a3e,
    0x7a6a5aa8,
    0xe40ecf0b,
    0x9309ff9d,
    0x0a00ae27,
    0x7d079eb1,
    0xf00f9344,
    0x8708a3d2,
    0x1e01f268,
    0x6906c2fe,
    0xf762575d,
    0x806567cb,
    0x196c3671,
    0x6e6b06e7,
    0xfed41b76,
    0x89d32be0,
    0x10da7a5a,
    0x67dd4acc,
    0xf9b9df6f,
    0x8ebeeff9,
    0x17b7be43,
    0x60b08ed5,
    0xd6d6a3e8,
    0xa1d1937e,
    0x38d8c2c4,
    0x4fdff252,
    0xd1bb67f1,
    0xa6bc5767,
    0x3fb506dd,
    0x48b2364b,
    0xd80d2bda,
    0xaf0a1b4c,
    0x36034af6,
    0x41047a60,
    0xdf60efc3,
    0xa867df55,
    0x316e8eef,
    0x4669be79,
    0xcb61b38c,
    0xbc66831a,
    0x256fd2a0,
    0x5268e236,
    0xcc0c7795,
    0xbb0b4703,
    0x220216b9,
    0x5505262f,
    0xc5ba3bbe,
    0xb2bd0b28,
    0x2bb45a92,
    0x5cb36a04,
    0xc2d7ffa7,
    0xb5d0cf31,
    0x2cd99e8b,
    0x5bdeae1d,
    0x9b64c2b0,
    0xec63f226,
    0x756aa39c,
    0x026d930a,
    0x9c0906a9,
    0xeb0e363f,
    0x72076785,
    0x05005713,
    0x95bf4a82,
    0xe2b87a14,
    0x7bb12bae,
    0x0cb61b38,
    0x92d28e9b,
    0xe5d5be0d,
    0x7cdcefb7,
    0x0bdbdf21,
    0x86d3d2d4,
    0xf1d4e242,
    0x68ddb3f8,
    0x1fda836e,
    0x81be16cd,
    0xf6b9265b,
    0x6fb077e1,
    0x18b74777,
    0x88085ae6,
    0xff0f6a70,
    0x66063bca,
    0x11010b5c,
    0x8f659eff,
    0xf862ae69,
    0x616bffd3,
    0x166ccf45,
    0xa00ae278,
    0xd70dd2ee,
    0x4e048354,
    0x3903b3c2,
    0xa7672661,
    0xd06016f7,
    0x4969474d,
    0x3e6e77db,
    0xaed16a4a,
    0xd9d65adc,
    0x40df0b66,
    0x37d83bf0,
    0xa9bcae53,
    0xdebb9ec5,
    0x47b2cf7f,
    0x30b5ffe9,
    0xbdbdf21c,
    0xcabac28a,
    0x53b39330,
    0x24b4a3a6,
    0xbad03605,
    0xcdd70693,
    0x54de5729,
    0x23d967bf,
    0xb3667a2e,
    0xc4614ab8,
    0x5d681b02,
    0x2a6f2b94,
    0xb40bbe37,
    0xc30c8ea1,
    0x5a05df1b,
    0x2d02ef8d,
};

uint32_t ConsistentHash::hash_func(const std::string &data)
{
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < data.length(); ++i)
    {
        crc = kCrc32Table[(crc ^ static_cast<uint8_t>(data[i])) & 0xFF] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFF;
}

// 路由键哈希:对 8 字节 uint64 直接做 splitmix64 终结器,分布均匀且免字符串分配
static uint32_t hash_route_key(uint64_t key)
{
    key += 0x9e3779b97f4a7c15ULL;
    key = (key ^ (key >> 30)) * 0xbf58476d1ce4e5b9ULL;
    key = (key ^ (key >> 27)) * 0x94d049bb133111ebULL;
    key = key ^ (key >> 31);
    return static_cast<uint32_t>(key);
}

// 解析 "ip:port" 为网络序端点;失败返回全零端点
static NodeEndpoint parse_endpoint(const std::string &node)
{
    NodeEndpoint ep;
    size_t pos = node.find(':');
    if (pos == std::string::npos)
        return ep;
    ep.ip = inet_addr(node.substr(0, pos).c_str());
    ep.port = static_cast<uint16_t>(atoi(node.c_str() + pos + 1));
    return ep;
}

ConsistentHash::ConsistentHash(HashConfig cfg)
    : m_config(cfg), m_stop_balancer(false)
{
    start_balancer();
}

ConsistentHash::~ConsistentHash()
{
    m_stop_balancer = true;
    if (m_balancer_thread.joinable())
    {
        m_balancer_thread.join();
    }
}

// 前提:持有 m_rw_mtx 写锁。根据 m_node_replicas 全量重建快照并发布。
void ConsistentHash::build_snapshot_locked()
{
    auto ns = std::make_shared<RingSnapshot>();
    for (auto const &pair : m_node_replicas)
    {
        const std::string &node = pair.first;
        int replicas = pair.second;

        NodeEndpoint ep = parse_endpoint(node);
        // inet_addr 失败返回 INADDR_NONE(0xFFFFFFFF),连同 ip==0 一并跳过
        if (ep.ip == 0 || ep.ip == (uint32_t)INADDR_NONE || ep.port == 0)
        {
            LOG(ERROR) << "ConsistentHash: skip bad node: " << node;
            continue;
        }

        // 全量建计数,不漏节点(根除空指针链)
        ns->stats[node] = std::make_unique<std::atomic<long long>>(0);
        for (int i = 0; i < replicas; ++i)
        {
            std::string virtual_name = node + "#" + std::to_string(i);
            uint32_t h = hash_func(virtual_name);
            ns->keys.push_back(h);
            ns->ring[h] = std::make_pair(node, ep);
        }
    }
    std::sort(ns->keys.begin(), ns->keys.end());
    m_snapshot.store(std::move(ns), std::memory_order_release);
}

void ConsistentHash::AddNodes(const std::vector<std::string> &nodes)
{
    std::unique_lock<std::shared_timed_mutex> lock(m_rw_mtx);
    for (auto const &n : nodes)
    {
        if (!n.empty())
        {
            m_node_replicas[n] = m_config.replicas;
        }
    }
    build_snapshot_locked();
}

void ConsistentHash::RemoveNode(const std::string &node)
{
    std::unique_lock<std::shared_timed_mutex> lock(m_rw_mtx);
    auto it = m_node_replicas.find(node);
    if (it == m_node_replicas.end())
        return;
    m_node_replicas.erase(it);
    build_snapshot_locked();
}

NodeEndpoint ConsistentHash::GetTargetNode(uint64_t key)
{
    auto snap = m_snapshot.load(std::memory_order_acquire);  // 零锁
    if (!snap || snap->keys.empty())
        return NodeEndpoint();

    uint32_t h = hash_route_key(key);
    auto it = std::lower_bound(snap->keys.begin(), snap->keys.end(), h);
    if (it == snap->keys.end())
        it = snap->keys.begin();

    auto const &entry = snap->ring.at(*it);  // .at():build_snapshot 保证该哈希必存在
    NodeEndpoint ep = entry.second;

    // 采样计数:每 100 次请求 relaxed 写一次,负载是近似值
    thread_local int sample_counter = 0;
    if (++sample_counter >= 100)
    {
        auto it_s = snap->stats.find(entry.first);
        if (it_s != snap->stats.end())
        {
            it_s->second->fetch_add(100, std::memory_order_relaxed);
        }
        snap->total_requests.fetch_add(100, std::memory_order_relaxed);
        sample_counter = 0;
    }

    return ep;
}

void ConsistentHash::start_balancer()
{
    m_balancer_thread = std::thread([this]()
                                    {
        while (!m_stop_balancer) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            if (!m_stop_balancer) check_and_rebalance();
        } });
}

void ConsistentHash::check_and_rebalance()
{
    auto snap = m_snapshot.load(std::memory_order_acquire);
    if (!snap || snap->total_requests.load(std::memory_order_relaxed) < 500)
        return;

    std::unique_lock<std::shared_timed_mutex> lock(m_rw_mtx);
    if (m_node_replicas.empty())
        return;

    auto cur = m_snapshot.load(std::memory_order_acquire);  // 锁内重读
    if (!cur)
        return;
    long long total = cur->total_requests.load(std::memory_order_relaxed);
    if (total < 500)
        return;

    double avg = static_cast<double>(total) / m_node_replicas.size();
    double max_skew = 0.0;
    for (auto const &pair : cur->stats)
    {
        double count = static_cast<double>(pair.second->load(std::memory_order_relaxed));
        double skew = std::abs(count - avg) / (avg > 0 ? avg : 1.0);
        if (skew > max_skew)
            max_skew = skew;
    }

    if (max_skew > m_config.balance_threshold)
    {
        rebalance_logic(cur);
    }
}

void ConsistentHash::rebalance_logic(const std::shared_ptr<const RingSnapshot> &old_snap)
{
    long long total = old_snap->total_requests.load(std::memory_order_relaxed);
    if (m_node_replicas.empty() || total <= 0)
        return;

    long long rep_sum = 0;
    for (auto const &pair : m_node_replicas)
        rep_sum += pair.second;
    if (rep_sum <= 0)
        return;

    // 从旧快照读出各节点计数
    std::unordered_map<std::string, long long> counts;
    for (auto const &pair : old_snap->stats)
        counts[pair.first] = pair.second->load(std::memory_order_relaxed);

    // 对称比例目标 + 迟滞
    std::unordered_map<std::string, int> new_replicas;
    for (auto const &pair : m_node_replicas)
    {
        const std::string &node = pair.first;
        int old_rep = pair.second;
        long long c = counts.count(node) ? counts[node] : 0;
        int target = static_cast<int>(std::lround(static_cast<double>(c) * rep_sum / static_cast<double>(total)));
        target = std::max(m_config.min_replicas, std::min(m_config.max_replicas, target));
        if (std::abs(target - old_rep) < 2)
            target = old_rep;   // 迟滞:变化小于 2 不动,抑制震荡
        new_replicas[node] = target;
    }

    // 单轮迁移上限:最多增加 rep_sum/10 个虚拟节点,防迁移风暴
    long long added = 0;
    for (auto const &pair : new_replicas)
    {
        auto it = m_node_replicas.find(pair.first);
        long long old_r = (it != m_node_replicas.end()) ? it->second : 0;
        added += std::max(0LL, static_cast<long long>(pair.second) - old_r);
    }
    long long cap = std::max<long long>(5, rep_sum / 10);
    if (added > cap)
    {
        for (auto &pair : new_replicas)
        {
            auto it = m_node_replicas.find(pair.first);
            long long old_r = (it != m_node_replicas.end()) ? it->second : 0;
            long long inc = std::max(0LL, static_cast<long long>(pair.second) - old_r);
            if (inc > 0)
                pair.second = static_cast<int>(old_r + inc * cap / added);
        }
    }

    if (new_replicas == m_node_replicas)
        return;   // 已收敛

    m_node_replicas = std::move(new_replicas);
    build_snapshot_locked();  // 全量重建计数,根除空指针链
}

std::unordered_map<std::string, double> ConsistentHash::GetStats()
{
    auto snap = m_snapshot.load(std::memory_order_acquire);
    std::unordered_map<std::string, double> stats;
    if (!snap)
        return stats;
    long long total = snap->total_requests.load(std::memory_order_relaxed);
    if (total == 0)
        return stats;
    for (auto const &pair : snap->stats)
    {
        stats[pair.first] = static_cast<double>(pair.second->load(std::memory_order_relaxed)) / total;
    }
    return stats;
}

void ConsistentHash::UpdateNodes(const std::vector<std::string> &nodes)
{
    // 全量更新:重建节点副本表 + 快照
    std::unique_lock<std::shared_timed_mutex> lock(m_rw_mtx);
    m_node_replicas.clear();
    for (size_t i = 0; i < nodes.size(); ++i)
    {
        if (!nodes[i].empty())
        {
            m_node_replicas[nodes[i]] = m_config.replicas;
        }
    }
    build_snapshot_locked();
}