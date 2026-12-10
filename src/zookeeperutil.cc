#include "zookeeperutil.h"
#include "Krpcapplication.h"
#include <mutex>
#include "KrpcLogger.h"
#include <condition_variable>

std::mutex cv_mutex;
std::condition_variable cv;
bool is_connected = false;

// 会话状态监听注册表:默认 watcher 收到 SESSION_EVENT 时逐个通知
std::mutex g_listener_mtx;
std::vector<ZkClient::SessionListener> g_session_listeners;

void global_watcher(zhandle_t *zh, int type, int status, const char *path, void *watcherCtx) {
    if (type == ZOO_SESSION_EVENT) {
        if (status == ZOO_CONNECTED_STATE) {
            std::lock_guard<std::mutex> lock(cv_mutex);
            is_connected = true;
        }
        // 通知注册的监听器(会话重连后重建 watch)
        std::vector<ZkClient::SessionListener> cbs;
        {
            std::lock_guard<std::mutex> lock(g_listener_mtx);
            cbs = g_session_listeners;
        }
        for (auto &cb : cbs) {
            if (cb) cb(status);
        }
    }
    cv.notify_all();
}

ZkClient::ZkClient() : m_zhandle(nullptr) {}

ZkClient::~ZkClient() {
    if (m_zhandle != nullptr) {
        zookeeper_close(m_zhandle);
    }
}

void ZkClient::Start() {
    std::string host = KrpcApplication::GetInstance().GetConfig().Load("zookeeperip");
    std::string port = KrpcApplication::GetInstance().GetConfig().Load("zookeeperport");
    std::string connstr = host + ":" + port;

    m_zhandle = zookeeper_init(connstr.c_str(), global_watcher, 6000, nullptr, nullptr, 0);
    if (nullptr == m_zhandle) {
        LOG(ERROR) << "zookeeper_init error";
        exit(EXIT_FAILURE);
    }

    std::unique_lock<std::mutex> lock(cv_mutex);
    cv.wait(lock, [] { return is_connected; });
    LOG(INFO) << "zookeeper_init success";
}

void ZkClient::Create(const char *path, const char *data, int datalen, int state) {
    char path_buffer[128];
    int bufferlen = sizeof(path_buffer);

    int flag = zoo_create(m_zhandle, path, data, datalen, &ZOO_OPEN_ACL_UNSAFE, state, path_buffer, bufferlen);
    if (flag == ZOK) {
        LOG(INFO) << "znode create success... path:" << path;
    } else if (flag == ZNODEEXISTS) {
        if (state == ZOO_EPHEMERAL) {
            // 旧会话遗留的瞬时节点(ip:port 重启时旧会话未过期会撞名):
            // 删除旧节点后重建,确保本会话真正持有注册,否则旧会话一过期本实例即"隐身"
            zoo_delete(m_zhandle, path, -1);
            flag = zoo_create(m_zhandle, path, data, datalen, &ZOO_OPEN_ACL_UNSAFE, state, path_buffer, bufferlen);
            if (flag == ZOK) {
                LOG(INFO) << "znode recreate success(陈旧瞬时节点已清理)... path:" << path;
            } else {
                LOG(ERROR) << "znode create failed... path:" << path;
                exit(EXIT_FAILURE);
            }
        } else {
            // 持久父节点已存在(多实例共享),视为成功
            LOG(INFO) << "znode already exists (persistent)... path:" << path;
        }
    } else {
        LOG(ERROR) << "znode create failed... path:" << path << " flag=" << flag;
        exit(EXIT_FAILURE);
    }
}

std::string ZkClient::GetData(const char *path) {
    char buf[64] = {0};
    int bufferlen = sizeof(buf);

    int flag = zoo_get(m_zhandle, path, 0, buf, &bufferlen, nullptr);
    if (flag != ZOK) {
        LOG(ERROR) << "zoo_get error";
        return "";
    }
    return buf;
}

bool ZkClient::GetChildren(const char* path, watcher_fn fn, void* cbContext, std::vector<std::string>* out) {
    struct String_vector nodes;
    out->clear();

    int flag = zoo_wget_children(m_zhandle, path, fn, cbContext, &nodes);
    if (flag != ZOK) {
        LOG(ERROR) << "zoo_wget_children error, path: " << path;
        return false;   // 失败:与"成功但无子节点"区分开
    }

    for (int i = 0; i < nodes.count; ++i) {
        std::string child_path = std::string(path);
        if (child_path.back() != '/') child_path += "/";
        child_path += nodes.data[i];

        std::string data = GetData(child_path.c_str());
        if (!data.empty()) {
            out->push_back(data);
        }
    }
    deallocate_String_vector(&nodes);
    return true;
}

void ZkClient::RegisterSessionListener(SessionListener cb) {
    std::lock_guard<std::mutex> lock(g_listener_mtx);
    g_session_listeners.push_back(std::move(cb));
}