#include "Krpcapplication.h"
#include "../user.pb.h"
#include "Krpccontroller.h"
#include <iostream>
#include <atomic>
#include <thread>
#include <chrono>
#include <vector>
#include <algorithm>
#include <cstdint>
#include "KrpcLogger.h"
#include "KrpcConnectPool.h"

constexpr int kThreadCount = 100;
constexpr int kWarmupRequests = 200;      // 预热期每线程请求数(不计时)
constexpr int kRequestsPerThread = 1000;  // 每线程每轮请求数
constexpr int kMeasureRounds = 3;         // 统计轮数

// 单轮结果:成功请求的延迟(us) + 成败计数 + 墙钟时间
struct RoundResult
{
    std::vector<int64_t> latencies_us;
    int success = 0;
    int fail = 0;
    double wall_sec = 0.0;
};

static void run_thread(int thread_id, int requests,
                       std::vector<int64_t> &latencies,
                       std::atomic<int> &success, std::atomic<int> &fail)
{
    Kuser::UserServiceRpc_Stub stub(new KrpcChannel(false), google::protobuf::Service::STUB_OWNS_CHANNEL);

    Kuser::LoginRequest request;
    request.set_name("zhangsan");
    request.set_pwd("123456");

    Kuser::LoginResponse response;
    Krpccontroller controller;

    for (int i = 0; i < requests; ++i)
    {
        controller.Reset();

        auto t0 = std::chrono::steady_clock::now();
        stub.Login(&controller, &request, &response, nullptr);
        auto t1 = std::chrono::steady_clock::now();

        if (controller.Failed())
        {
            fail.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        if (response.success() && response.result().errcode() == 0)
        {
            success.fetch_add(1, std::memory_order_relaxed);
            latencies.push_back(std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        }
        else
        {
            fail.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

static RoundResult run_round(int requests_per_thread)
{
    RoundResult rr;
    std::vector<std::vector<int64_t>> per_thread(kThreadCount);
    std::atomic<int> success(0), fail(0);

    auto start = std::chrono::steady_clock::now();

    std::vector<std::thread> threads;
    for (int i = 0; i < kThreadCount; ++i)
    {
        threads.emplace_back([i, requests_per_thread, &per_thread, &success, &fail]() {
            run_thread(i, requests_per_thread, per_thread[i], success, fail);
        });
    }
    for (auto &t : threads)
    {
        t.join();
    }

    auto end = std::chrono::steady_clock::now();
    rr.wall_sec = std::chrono::duration<double>(end - start).count();
    rr.success = success.load();
    rr.fail = fail.load();
    for (auto &v : per_thread)
    {
        rr.latencies_us.insert(rr.latencies_us.end(), v.begin(), v.end());
    }
    return rr;
}

static int64_t percentile(const std::vector<int64_t> &sorted, double p)
{
    if (sorted.empty()) return 0;
    size_t idx = static_cast<size_t>(p * sorted.size());
    if (idx >= sorted.size()) idx = sorted.size() - 1;
    return sorted[idx];
}

static void print_round(const char *tag, const RoundResult &rr)
{
    double qps = rr.success / rr.wall_sec;
    auto sorted = rr.latencies_us;
    std::sort(sorted.begin(), sorted.end());

    double mean = 0;
    if (!sorted.empty())
    {
        int64_t sum = 0;
        for (int64_t v : sorted) sum += v;
        mean = static_cast<double>(sum) / sorted.size();
    }

    LOG(INFO) << tag
              << " success=" << rr.success
              << " fail=" << rr.fail
              << " QPS=" << qps
              << " mean=" << mean << "us"
              << " p50=" << percentile(sorted, 0.50) << "us"
              << " p95=" << percentile(sorted, 0.95) << "us"
              << " p99=" << percentile(sorted, 0.99) << "us"
              << " p999=" << percentile(sorted, 0.999) << "us"
              << " max=" << (sorted.empty() ? 0 : sorted.back()) << "us";
}

int main(int argc, char **argv)
{
    KrpcApplication::Init(argc, argv);
    FLAGS_logbufsecs = 5;
    KrpcLogger logger("MyRPC");
    std::string ip = KrpcApplication::GetConfig().Load("rpcserverip");
    uint16_t port = atoi(KrpcApplication::GetConfig().Load("rpcserverport").c_str());

    // 预热 100 个长连接 + 一轮请求(连接建立、编译、缓存就位,不计时)
    KrpcConnectPool::GetInstance().WarmUp(ip, port, kThreadCount);
    {
        RoundResult wu = run_round(kWarmupRequests);
        LOG(INFO) << "warmup done: success=" << wu.success << " fail=" << wu.fail;
    }

    // 多轮统计,输出分位延迟
    RoundResult agg;
    for (int r = 0; r < kMeasureRounds; ++r)
    {
        RoundResult rr = run_round(kRequestsPerThread);
        print_round(("round " + std::to_string(r + 1) + ":").c_str(), rr);
        agg.success += rr.success;
        agg.fail += rr.fail;
        agg.wall_sec += rr.wall_sec;
        agg.latencies_us.insert(agg.latencies_us.end(), rr.latencies_us.begin(), rr.latencies_us.end());
    }

    print_round("AGG:", agg);

    return 0;
}
