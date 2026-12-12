#ifndef CONSISTENT_HASH_H
#define CONSISTENT_HASH_H

#include <vector>
#include <string>
#include <unordered_map>
#include <algorithm>
#include <shared_mutex>
#include <atomic>
#include <thread>
#include <functional>
#include <cmath>
#include <mutex>
#include <memory>
// 一致性哈希配置
struct HashConfig
{
    int replicas;             // 初始每个节点的虚拟节点数
    int min_replicas;         // 最小虚拟节点数限制
    int max_replicas;         // 最大虚拟节点数限制
    double balance_threshold; // 负载不均阈值 (例如 0.25)
};

// 服务端点(ip 为网络序,可直接填入 sockaddr_in)
struct NodeEndpoint
{
    uint32_t ip = 0;
    uint16_t port = 0;
    uint16_t pad = 0;
};

// 哈希环的不可变快照:发布后只读,读者无锁访问,写者 copy-on-write 整包替换
struct RingSnapshot
{
    std::vector<uint32_t> keys;                                               // 排序后的虚拟节点哈希
    std::unordered_map<uint32_t, std::pair<std::string, NodeEndpoint>> ring;  // 哈希 -> (节点名, 端点)
    std::unordered_map<std::string, std::unique_ptr<std::atomic<long long>>> stats; // 每节点请求计数
    mutable std::atomic<long long> total_requests{0};                         // 当前 epoch 总请求数(采样写入)
};

class ConsistentHash
{
public:
    // 构造函数
    ConsistentHash(HashConfig cfg = {10, 5, 200, 0.25});

    // 析构函数
    ~ConsistentHash();

    // 添加节点
    void AddNodes(const std::vector<std::string> &nodes);

    // 移除节点
    void RemoveNode(const std::string &node);

    // 根据 Key(直接 uint64,免字符串分配)获取目标节点端点
    NodeEndpoint GetTargetNode(uint64_t key);

    void UpdateNodes(const std::vector<std::string> &nodes);
    // 获取统计信息
    std::unordered_map<std::string, double> GetStats();

private:
    // CRC32 哈希(用于虚拟节点)
    uint32_t hash_func(const std::string &data);

    void start_balancer();
    void check_and_rebalance();
    void rebalance_logic(const std::shared_ptr<const RingSnapshot> &old_snap);
    // 前提:持有 m_rw_mtx 写锁。全量重建并发布快照
    void build_snapshot_locked();

private:
    HashConfig m_config;

    std::unordered_map<std::string, int> m_node_replicas;  // 节点 -> 虚拟节点数(写者侧)

    mutable std::shared_timed_mutex m_rw_mtx;              // 仅写者(UpdateNodes/balancer)互斥
    std::atomic<std::shared_ptr<const RingSnapshot>> m_snapshot; // 已发布的不可变快照
    std::thread m_balancer_thread;
    std::atomic<bool> m_stop_balancer;
};

#endif