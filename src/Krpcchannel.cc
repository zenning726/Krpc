#include "Krpcchannel.h"
#include "Krpcheader.pb.h"
#include "Krpcapplication.h"
#include "Krpccontroller.h"
#include <errno.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <arpa/inet.h>
#include <cstdint>
#include <cstring>
#include "KrpcLogger.h"
#include "KrpcConnectPool.h"

static std::atomic<uint64_t> g_req_id{0};

// 响应体上限:防恶意长度头导致无限分配(DoS)
static constexpr size_t kMaxResponseSize = 16u * 1024 * 1024;

// thread_local 复用缓冲:稳态每请求 0 堆分配
static thread_local std::string t_args;
static thread_local std::string t_header;
static thread_local std::vector<char> t_recv;

ssize_t KrpcChannel::recv_exact(int fd, char *buf, size_t size) {
    size_t total_read = 0;
    while (total_read < size) {
        // 首读用 MSG_WAITALL,尽量一次拿齐;循环兜底处理部分读/EINTR
        ssize_t ret = recv(fd, buf + total_read, size - total_read, MSG_WAITALL);
        if (ret == 0) return 0;
        if (ret == -1) {
            if (errno == EINTR) continue;
            return -1;
        }
        total_read += ret;
    }
    return total_read;
}

// 循环发送 iov,处理部分写与 EINTR;用 sendmsg(MSG_NOSIGNAL) 替代 writev,
// 保留原 send(..., MSG_NOSIGNAL) 屏蔽 SIGPIPE 的语义(对端关闭时不杀进程)
static bool write_all(int fd, struct iovec *iov, int iovcnt) {
    size_t total = 0;
    for (int i = 0; i < iovcnt; ++i) total += iov[i].iov_len;

    size_t done = 0;
    while (done < total) {
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = iov;
        msg.msg_iovlen = iovcnt;
        ssize_t n = sendmsg(fd, &msg, MSG_NOSIGNAL);
        if (n == -1) {
            if (errno == EINTR) continue;
            return false;
        }
        done += n;
        // 跳过已写完的段,推进到当前段
        size_t rem = static_cast<size_t>(n);
        while (iovcnt > 0 && rem >= iov[0].iov_len) {
            rem -= iov[0].iov_len;
            ++iov;
            --iovcnt;
        }
        if (iovcnt > 0 && rem > 0) {
            iov[0].iov_base = static_cast<char *>(iov[0].iov_base) + rem;
            iov[0].iov_len -= rem;
        }
    }
    return true;
}

void KrpcChannel::CallMethod(const ::google::protobuf::MethodDescriptor *method,
                             ::google::protobuf::RpcController *controller,
                             const ::google::protobuf::Message *request,
                             ::google::protobuf::Message *response,
                             ::google::protobuf::Closure *done)
{
    // method->service()->name()/name() 返回内部 const std::string&,零拷贝别名
    const std::string &service_name = method->service()->name();
    const std::string &method_name = method->name();

    static std::once_flag init_flag;
    std::call_once(init_flag, []() { ServiceDiscovery::GetInstance().Init(); });

    uint64_t req_id = g_req_id.fetch_add(1, std::memory_order_relaxed);

    // 路由键直接 uint64,免 to_string/字符串拼接/substr/atoi
    NodeEndpoint ep = ServiceDiscovery::GetInstance().GetTargetNode(service_name, req_id);
    if (ep.ip == 0 || ep.port == 0) {
        controller->SetFailed("Hash ring returned empty node!");
        return;
    }

    int clientfd = KrpcConnectPool::GetInstance().BorrowConnection(ep.ip, ep.port);
    if (clientfd == -1) {
        controller->SetFailed("Borrow connection from pool failed!");
        return;
    }

    bool is_bad = false;

    if (!request->SerializeToString(&t_args)) {
        controller->SetFailed("Serialize request fail");
        is_bad = true;
    } else {
        Krpc::RpcHeader krpcheader;
        krpcheader.set_service_name(service_name);
        krpcheader.set_method_name(method_name);
        krpcheader.set_args_size(t_args.size());
        krpcheader.SerializeToString(&t_header);

        uint32_t header_size = t_header.size();
        uint32_t total_len = 4 + header_size + t_args.size();
        uint32_t net_total_len = htonl(total_len);
        uint32_t net_header_len = htonl(header_size);

        // 4 段 sendmsg 单系统调用发出,免拼大串(MSG_NOSIGNAL 防 SIGPIPE)
        struct iovec iov[4];
        iov[0].iov_base = &net_total_len;
        iov[0].iov_len = 4;
        iov[1].iov_base = &net_header_len;
        iov[1].iov_len = 4;
        iov[2].iov_base = t_header.data();
        iov[2].iov_len = t_header.size();
        iov[3].iov_base = t_args.data();
        iov[3].iov_len = t_args.size();

        if (!write_all(clientfd, iov, 4)) {
            controller->SetFailed("Send rpc request error!");
            is_bad = true;
        } else {
            uint32_t response_len = 0;
            if (recv_exact(clientfd, (char *)&response_len, 4) != 4) {
                controller->SetFailed("Recv response header error!");
                is_bad = true;
            } else {
                response_len = ntohl(response_len);
                if (response_len > kMaxResponseSize) {
                    // 超限不分配,直接判坏
                    controller->SetFailed("Response too large!");
                    is_bad = true;
                } else {
                    t_recv.resize(response_len);
                    if (recv_exact(clientfd, t_recv.data(), response_len) != (ssize_t)response_len) {
                        controller->SetFailed("Recv response body error!");
                        is_bad = true;
                    } else {
                        if (!response->ParseFromArray(t_recv.data(), response_len)) {
                            controller->SetFailed("Parse response error!");
                            is_bad = true;
                        }
                    }
                }
            }
        }
    }

    KrpcConnectPool::GetInstance().ReturnConnection(ep.ip, ep.port, clientfd, is_bad);
}
