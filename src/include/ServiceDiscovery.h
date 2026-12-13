#ifndef SERVICE_DISCOVERY_H
#define SERVICE_DISCOVERY_H

#include "zookeeperutil.h"
#include "ConsistentHash.h"
#include <string>
#include <vector>
#include <unordered_map>
#include <memory>
#include <atomic>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>

class ServiceDiscovery
{
public:
    static ServiceDiscovery &GetInstance();
    void Init();
    // 返回服务节点端点:读路径零锁(COW 快照 + chash 内部无锁);key 直接 uint64 免字符串
    NodeEndpoint GetTargetNode(const std::string &service_name, uint64_t key);

private:
    ServiceDiscovery();
    ~ServiceDiscovery();
    ServiceDiscovery(const ServiceDiscovery &) = delete;
    ServiceDiscovery &operator=(const ServiceDiscovery &) = delete;

    // COW 服务表:发布后只读;写者整包复制替换
    struct ServiceTable
    {
        std::unordered_map<std::string, std::shared_ptr<ConsistentHash>> services;
    };

    // 服务缺失时去 ZK 拉取并 CAS 插入;失败返回 nullptr(不缓存空环)
    std::shared_ptr<ConsistentHash> ensure_service(const std::string &service_name);
    // 会话重连后子节点 watch 全部失效,重新拉取并重挂 watch
    void refresh_all_watches();
    // 单个服务路径的子节点刷新(仅刷新线程调用)
    void refresh_service(const std::string &path);
    // 把刷新请求入队;path 为空表示全量刷新(仅 ZK 分发线程/回调调用,不做同步 ZK 调用)
    void enqueue_refresh(const std::string &path);
    // 独立刷新线程:ZK 分发线程里做同步 GetChildren 会死锁(响应只能由同一线程处理),
    // 所有"重新拉取子节点"工作统一移到这里
    void updater_loop();

    ZkClient m_zkClient;
    std::atomic<std::shared_ptr<const ServiceTable>> m_table;

    // 刷新线程与工作队列
    std::thread m_updater_thread;
    std::mutex m_updater_mtx;
    std::condition_variable m_updater_cv;
    std::deque<std::string> m_pending_refresh;
    bool m_stop = false;

    static void WatcherCallback(zhandle_t *zh, int type, int state, const char *path, void *watcherCtx);
};

#endif
