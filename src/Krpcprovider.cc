#include "Krpcprovider.h"
#include "Krpcapplication.h"
#include "Krpcheader.pb.h"
#include "KrpcLogger.h"
#include <iostream>

// 线程池任务队列上限(OnMessage 背压判断与此一致)
static constexpr size_t kMaxQueueSize = 4096;

class KrpcClosure : public google::protobuf::Closure
{
public:
    // 字段化闭包:免 std::function 装箱,直接持有上下文
    KrpcClosure(KrpcProvider *provider,
                muduo::net::TcpConnectionPtr conn,
                google::protobuf::Message *response,
                google::protobuf::Message *request)
        : provider_(provider),
          conn_(std::move(conn)),
          response_(response),
          request_(request)
    {
    }

    void Run() override
    {
        provider_->SendRpcResponse(conn_, response_, request_);
        delete this;
    }

private:
    KrpcProvider *provider_;
    muduo::net::TcpConnectionPtr conn_;
    google::protobuf::Message *response_;
    google::protobuf::Message *request_;
};

void KrpcProvider::NotifyService(google::protobuf::Service *service)
{
    ServiceInfo service_info;
    const google::protobuf::ServiceDescriptor *psd = service->GetDescriptor();
    std::string service_name = psd->name();
    int method_count = psd->method_count();

    std::cout << "service_name=" << service_name << std::endl;

    for (int i = 0; i < method_count; ++i)
    {
        const google::protobuf::MethodDescriptor *pmd = psd->method(i);
        std::string method_name = pmd->name();
        std::cout << "method_name=" << method_name << std::endl;
        service_info.method_map.emplace(method_name, pmd); 
    }
    service_info.service = service;                  
    service_map.emplace(service_name, service_info); 
}

void KrpcProvider::Run()
{
    std::string ip = KrpcApplication::GetInstance().GetConfig().Load("rpcserverip");
    int port = atoi(KrpcApplication::GetInstance().GetConfig().Load("rpcserverport").c_str());

    muduo::net::InetAddress address(ip, port);
    std::shared_ptr<muduo::net::TcpServer> server = std::make_shared<muduo::net::TcpServer>(&event_loop, address, "KrpcProvider");

    server->setConnectionCallback(std::bind(&KrpcProvider::OnConnection, this, std::placeholders::_1));
    server->setMessageCallback(std::bind(&KrpcProvider::OnMessage, this, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3));

    // IO线程数量 (负责收发字节流)
    server->setThreadNum(4);

    // 有界任务队列:满则 OnMessage 触发背压断开连接,防止无限积压
    // (setMaxQueueSize 必须在 start 之前调用)
    m_thread_pool.setMaxQueueSize(kMaxQueueSize);
    m_thread_pool.start(100);

    ZkClient zkclient;
    zkclient.Start(); 
                      
    for (auto &sp : service_map)
    {
        std::string service_path = "/" + sp.first;
        zkclient.Create(service_path.c_str(), nullptr, 0);

        std::string ip_port = ip + ":" + std::to_string(port);
        std::string instance_path = service_path + "/" + ip_port;
        zkclient.Create(instance_path.c_str(), ip_port.c_str(), ip_port.length(), ZOO_EPHEMERAL);
    }

    std::cout << "RpcProvider start service at ip:" << ip << " port:" << port << std::endl;

    server->start();
    event_loop.loop(); 
}

void KrpcProvider::OnConnection(const muduo::net::TcpConnectionPtr &conn)
{
    if (!conn->connected())
    {
        conn->shutdown();
    }
}

void KrpcProvider::OnMessage(const muduo::net::TcpConnectionPtr &conn, muduo::net::Buffer *buffer, muduo::Timestamp receive_time)
{
    // 单帧上限 16MB,与客户端 kMaxResponseSize 对应
    static const uint32_t kMaxFrameSize = 16u * 1024 * 1024;

    while (buffer->readableBytes() >= 4)
    {
        uint32_t total_len = 0;
        std::memcpy(&total_len, buffer->peek(), 4);
        total_len = ntohl(total_len);

        // 帧长度校验:total_len 至少要有 4 字节 header_len,过大则断连防 DoS
        if (total_len < 4 || total_len > kMaxFrameSize)
        {
            LOG(ERROR) << "invalid frame total_len=" << total_len << ", close conn";
            conn->shutdown();
            return;
        }

        // 帧未收齐,等下一个包
        if (buffer->readableBytes() < 4 + total_len)
        {
            break;
        }

        const char *data_ptr = buffer->peek() + 4;  // 跳过 total_len,指向 header_len

        uint32_t header_len = 0;
        std::memcpy(&header_len, data_ptr, 4);
        header_len = ntohl(header_len);

        // header_len 校验:防止 args_size 无符号下溢成巨数
        if (header_len == 0 || header_len > total_len - 4)
        {
            LOG(ERROR) << "invalid header_len=" << header_len << ", close conn";
            buffer->retrieve(4 + total_len);  // 丢弃该帧再断
            conn->shutdown();
            return;
        }

        uint32_t args_size = total_len - 4 - header_len;

        // 解析先于 retrieve:protobuf 同步解析并把字段拷贝进 message,
        // retrieve 后不再持有指向 buffer 的指针,可安全交给 worker 线程
        Krpc::RpcHeader krpcHeader;
        if (!krpcHeader.ParseFromArray(data_ptr + 4, header_len))
        {
            LOG(ERROR) << "header parse error, skip frame";
            buffer->retrieve(4 + total_len);
            continue;  // 跳帧不丢帧,继续处理同 buffer 剩余帧
        }

        std::string service_name = krpcHeader.service_name();
        std::string method_name = krpcHeader.method_name();

        auto it = service_map.find(service_name);
        if (it == service_map.end())
        {
            LOG(ERROR) << service_name << " is not exist! skip frame";
            buffer->retrieve(4 + total_len);
            continue;
        }
        auto mit = it->second.method_map.find(method_name);
        if (mit == it->second.method_map.end())
        {
            LOG(ERROR) << service_name << "." << method_name << " is not exist! skip frame";
            buffer->retrieve(4 + total_len);
            continue;
        }

        google::protobuf::Service *service = it->second.service;
        const google::protobuf::MethodDescriptor *method = mit->second;

        google::protobuf::Message *request = service->GetRequestPrototype(method).New();
        if (!request->ParseFromArray(data_ptr + 4 + header_len, args_size))
        {
            delete request;
            LOG(ERROR) << "request parse error, skip frame";
            buffer->retrieve(4 + total_len);
            continue;
        }
        google::protobuf::Message *response = service->GetResponsePrototype(method).New();

        // 线程池任务队列已满:背压,断开连接让客户端重连,不无限积压。
        // (muduo isFull() 为 private,用 public 的 queueSize() 前置判断)
        if (m_thread_pool.queueSize() >= kMaxQueueSize)
        {
            delete request;
            delete response;
            LOG(ERROR) << "thread pool queue full, close conn";
            buffer->retrieve(4 + total_len);
            conn->shutdown();
            return;
        }

        buffer->retrieve(4 + total_len);  // 帧消费完毕再分发

        google::protobuf::Closure *done = new KrpcClosure(this, conn, response, request);
        m_thread_pool.run([service, method, request, response, done]() {
            service->CallMethod(method, nullptr, request, response, done);
        });
    }
}

void KrpcProvider::SendRpcResponse(const muduo::net::TcpConnectionPtr &conn, google::protobuf::Message *response, google::protobuf::Message *request)
{
    // thread_local 单缓冲:一次序列化一处拷贝,稳态零堆分配。
    // muduo 的 conn->send 会把数据拷入输出缓冲,返回后复用 t_send 安全。
    thread_local std::string t_send;
    t_send.clear();

    uint32_t zero = 0;
    t_send.append(reinterpret_cast<const char *>(&zero), 4);  // 先占住长度头

    if (response->AppendToString(&t_send))
    {
        uint32_t len = static_cast<uint32_t>(t_send.size()) - 4;
        uint32_t net_len = htonl(len);
        std::memcpy(&t_send[0], &net_len, 4);

        // muduo 的 conn->send 是线程安全的，它会自动将发送任务转回原来的 I/O 线程执行
        conn->send(t_send);
    }
    else
    {
        LOG(ERROR) << "serialize response error!";
    }

    delete response;
    delete request;
}

KrpcProvider::~KrpcProvider()
{
    std::cout << "~KrpcProvider()" << std::endl;
    for (auto &sp : service_map)
    {
        if (sp.second.service != nullptr)
        {
            delete sp.second.service;
            sp.second.service = nullptr;
        }
    }
    event_loop.quit(); 
}
