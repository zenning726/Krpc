#ifndef _zookeeperutil_h_
#define _zookeeperutil_h_

#include<semaphore.h>
#include<zookeeper/zookeeper.h>
#include <vector>
#include <string>
#include <functional>
//封装的zk客户端
class ZkClient
{
public:
    ZkClient();
    ~ZkClient();
    //zkclient启动连接zkserver
    void Start();
    //在zkserver中创建一个节点，根据指定的path
    void Create(const char* path,const char* data,int datalen,int state=0);
    //根据参数指定的znode节点路径，或者znode节点值
    std::string GetData(const char* path);
    // 成功填 out(可为空)并返回 true;失败返回 false(与"无子节点"可区分)
    bool GetChildren(const char* path, watcher_fn fn, void* cbContext, std::vector<std::string>* out);

    // 会话状态监听:重连后子节点 watch 全部失效,用于重建
    using SessionListener = std::function<void(int state)>;
    void RegisterSessionListener(SessionListener cb);
private:
    //Zk的客户端句柄
    zhandle_t* m_zhandle;
};
#endif
