#include "ServiceDiscovery.h"
#include "KrpcLogger.h"

ServiceDiscovery &ServiceDiscovery::GetInstance()
{
    static ServiceDiscovery instance;
    return instance;
}

ServiceDiscovery::ServiceDiscovery() = default;

ServiceDiscovery::~ServiceDiscovery()
{
    {
        std::lock_guard<std::mutex> lock(m_updater_mtx);
        m_stop = true;
    }
    m_updater_cv.notify_all();
    if (m_updater_thread.joinable())
        m_updater_thread.join();
}

void ServiceDiscovery::Init()
{
    m_zkClient.Start();

    // 会话重连后所有子节点 watch 会失效(ZK 不会自动重挂),
    // 注册会话监听,CONNECTED 时重建全部 watch。
    // 注意:listener 在 ZK 分发线程上执行,同步 ZK 调用会死锁,只入队由刷新线程执行。
    m_zkClient.RegisterSessionListener([](int state)
    {
        if (state == ZOO_CONNECTED_STATE)
        {
            ServiceDiscovery::GetInstance().enqueue_refresh(std::string());  // 空串=全量刷新
        }
    });

    // 启动独立刷新线程(进程退出时在析构中 stop + join)
    {
        std::lock_guard<std::mutex> lock(m_updater_mtx);
        m_stop = false;
    }
    m_updater_thread = std::thread(&ServiceDiscovery::updater_loop, this);
}

void ServiceDiscovery::enqueue_refresh(const std::string &path)
{
    {
        std::lock_guard<std::mutex> lock(m_updater_mtx);
        m_pending_refresh.push_back(path);
    }
    m_updater_cv.notify_one();
}

void ServiceDiscovery::updater_loop()
{
    for (;;)
    {
        std::string path;
        {
            std::unique_lock<std::mutex> lock(m_updater_mtx);
            m_updater_cv.wait(lock, [this] { return m_stop || !m_pending_refresh.empty(); });
            if (m_stop && m_pending_refresh.empty())
                return;
            path = std::move(m_pending_refresh.front());
            m_pending_refresh.pop_front();
        }

        if (path.empty())
            refresh_all_watches();
        else
            refresh_service(path);
    }
}

NodeEndpoint ServiceDiscovery::GetTargetNode(const std::string &service_name, uint64_t key)
{
    // 读路径零锁:一次原子取快照
    auto snap = m_table.load(std::memory_order_acquire);
    if (snap)
    {
        auto it = snap->services.find(service_name);
        if (it != snap->services.end())
        {
            return it->second->GetTargetNode(key);
        }
    }

    // 服务缺失:去 ZK 拉取(CAS 插入),失败返回空端点由调用方处理
    auto ch = ensure_service(service_name);
    if (!ch)
        return NodeEndpoint();
    return ch->GetTargetNode(key);
}

std::shared_ptr<ConsistentHash> ServiceDiscovery::ensure_service(const std::string &service_name)
{
    std::string path = "/" + service_name;

    // 拉取失败:不建空环、不缓存,下次调用重试(避免把故障缓存成"空服务")
    std::vector<std::string> nodes;
    if (!m_zkClient.GetChildren(path.c_str(), WatcherCallback, this, &nodes))
    {
        LOG(ERROR) << "ServiceDiscovery: fetch children failed, service=" << service_name;
        return nullptr;
    }

    auto ch = std::make_shared<ConsistentHash>();
    ch->UpdateNodes(nodes);

    // CAS 循环:整包 COW 复制现有表再插入
    for (;;)
    {
        auto snap = m_table.load(std::memory_order_acquire);
        auto new_table = snap ? std::make_shared<ServiceTable>(*snap)
                              : std::make_shared<ServiceTable>();
        auto &slot = new_table->services[service_name];
        if (slot)
        {
            return slot;  // 已有其他线程先插入,用它的(避免重复 ch)
        }
        slot = ch;
        if (m_table.compare_exchange_strong(snap, new_table,
                                            std::memory_order_release,
                                            std::memory_order_acquire))
        {
            return ch;
        }
        // CAS 失败:别的线程抢先提交,重试
    }
}

void ServiceDiscovery::WatcherCallback(zhandle_t *zh, int type, int state, const char *path, void *watcherCtx)
{
    if (type != ZOO_CHILD_EVENT || path == nullptr)
        return;

    // ZK 分发线程上做同步 GetChildren 会死锁(响应只能由同一线程处理),
    // 这里只入队,由独立刷新线程执行拉取 + 更新环
    ServiceDiscovery *sd = static_cast<ServiceDiscovery *>(watcherCtx);
    sd->enqueue_refresh(path);
}

void ServiceDiscovery::refresh_service(const std::string &path)
{
    std::string service_name = path.substr(1);  // 去掉前导 '/'

    std::vector<std::string> nodes;
    // 重拉失败则保留旧环(不再用空 vector 误清空),等下个事件或会话重连
    if (!m_zkClient.GetChildren(path.c_str(), WatcherCallback, this, &nodes))
    {
        LOG(ERROR) << "ServiceDiscovery: refresh service failed, keep old ring, service=" << service_name;
        return;
    }

    auto snap = m_table.load(std::memory_order_acquire);
    if (!snap)
        return;
    auto it = snap->services.find(service_name);
    if (it != snap->services.end())
    {
        it->second->UpdateNodes(nodes);
    }
}

void ServiceDiscovery::refresh_all_watches()
{
    auto snap = m_table.load(std::memory_order_acquire);
    if (!snap)
        return;
    for (auto const &kv : snap->services)
    {
        std::string path = "/" + kv.first;
        std::vector<std::string> nodes;
        // 成功即同时重挂 watch;失败保留现有节点,等下个会话事件
        if (m_zkClient.GetChildren(path.c_str(), WatcherCallback, this, &nodes))
        {
            kv.second->UpdateNodes(nodes);
        }
        else
        {
            LOG(ERROR) << "ServiceDiscovery: refresh watch failed, service=" << kv.first;
        }
    }
}
