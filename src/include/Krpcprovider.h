#ifndef _Krpcprovider_H__
#define _Krpcprovider_H__
#include "google/protobuf/service.h"
#include "zookeeperutil.h"
#include <muduo/net/TcpServer.h>
#include <muduo/net/EventLoop.h>
#include <muduo/net/InetAddress.h>
#include <muduo/net/TcpConnection.h>
#include <muduo/base/ThreadPool.h> // 【修改点1】：引入muduo线程池头文件
#include <google/protobuf/descriptor.h>
#include <functional>
#include <string>
#include <unordered_map>

class KrpcProvider
{
    // 字段化闭包需要调用私有 SendRpcResponse
    friend class KrpcClosure;
public:
    void NotifyService(google::protobuf::Service* service);
    ~KrpcProvider();
    void Run();
    // 优雅退出:通知事件循环退出。Run() 返回后,其内局部的 ZkClient 析构会关闭
    // ZK 会话,瞬时节点立即删除,客户端可快速 failover(而非等 6s 会话超时)
    void Quit() { event_loop.quit(); }
private:
    muduo::net::EventLoop event_loop;
    

    muduo::ThreadPool m_thread_pool; 

    struct ServiceInfo
    {
        google::protobuf::Service* service;
        std::unordered_map<std::string, const google::protobuf::MethodDescriptor*> method_map;
    };
    std::unordered_map<std::string, ServiceInfo>service_map;
    
    void OnConnection(const muduo::net::TcpConnectionPtr& conn);
    void OnMessage(const muduo::net::TcpConnectionPtr& conn, muduo::net::Buffer* buffer, muduo::Timestamp receive_time);
    
    void SendRpcResponse(const muduo::net::TcpConnectionPtr& conn, google::protobuf::Message* response, google::protobuf::Message* request);
};
#endif