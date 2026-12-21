# Krpc

**基于 C++20 的 RPC 框架**，使用 Protobuf 定义服务接口，使用 ZooKeeper 注册和发现服务，通过 Muduo 处理服务端 TCP 通信。

仓库提供了一个可直接运行的模拟登录服务。客户端调用 `stub.Login(...)` 时，框架负责选择服务实例、借用长连接、发送请求并解析响应。服务端按服务名和方法名找到对应的业务函数，执行完成后通过原连接返回结果。

[运行示例](#运行示例) · [调用链路](#调用链路) · [通信协议](#通信协议) · [项目目录](#项目目录) · [常见问题](#常见问题)

## 性能实测

在 WSL 2 单机回环环境下，100 个客户端线程并发调用 `Login`。服务端每次调用模拟 5 ms 业务耗时，三轮共完成 **300,000 次成功调用**。

| 成功 | 失败 | QPS | 平均延迟 | P95 | P99 |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 300,000 | 0 | 19,029.6 | 5.245 ms | 5.447 ms | 5.639 ms |

- **环境**　Intel Core i9-12900K，Ubuntu 24.04，GCC 13.3，CMake 3.28.3，Protobuf 3.21.12，ZooKeeper 3.9.1，Release 构建。
- **预热**　客户端预建 100 条连接，每个线程先调用 200 次。这 20,000 次请求不计入结果。
- **计量**　每轮每线程同步调用 1,000 次，共三轮。QPS 取成功总数除以三轮总用时，延迟分位数取三轮合并后的成功请求样本。
- **成功条件**　RPC 控制器未报告错误，且响应同时满足 `success() == true` 和 `result().errcode() == 0`。

在这个负载下，每个线程等待上一条响应后才发送下一条请求。仅按 5 ms 业务耗时估算，100 个线程每秒约能完成 20,000 次调用。实测延迟包含业务等待、线程调度和通信时间，不能据此推算跨机器吞吐量或框架的纯网络开销。

## 调用链路

```mermaid
sequenceDiagram
    participant C as 客户端 Stub
    participant R as 服务发现与路由
    participant Z as ZooKeeper
    participant P as TCP 连接池
    participant S as KrpcProvider
    participant W as 业务线程池
    S->>Z: 注册临时节点 /UserServiceRpc/127.0.0.1:8000
    R->>Z: 获取实例列表并设置 Watch
    Z-->>R: 返回可用实例
    loop 每次 Login 调用
        C->>R: 按服务名和请求编号选址
        R-->>C: 返回实例地址
        C->>P: 借用该实例的连接
        P-->>C: 返回 TCP 连接
        C->>S: 发送请求帧
        S->>W: 分发 UserServiceRpc.Login
        W-->>S: 回调并序列化响应
        S-->>C: 返回响应帧
        C->>P: 归还可复用的连接
    end
    Z-->>R: 实例变化时通知后台刷新
```

### 服务实例如何更新

服务端根据 Protobuf 描述符建立服务和方法索引，并将实例地址注册为 ZooKeeper 临时节点。客户端订阅服务目录的子节点变化，后台线程刷新实例列表和哈希环，再通过原子操作发布新快照。正常选址时，客户端直接读取本地快照，无需逐次查询 ZooKeeper。

[一致性哈希](src/ConsistentHash.cc)通过虚拟节点分配请求，后台线程根据采样计数调整虚拟节点数量。当前路由键是递增的请求编号，同一用户连续登录时可能访问不同实例。

### 并发请求如何处理

- **客户端**　[连接池](src/KrpcConnectPool.cc)按目标实例管理长连接，通过多生产者多消费者队列保存空闲连接。一次同步调用独占一条连接，收发失败时关闭异常连接并释放名额。
- **服务端**　[服务提供端](src/Krpcprovider.cc)使用 4 个 Muduo I/O 线程处理网络事件，将业务调用交给 100 个工作线程。任务队列上限为 4,096，入队前检测到队列已满时关闭当前连接。

## 通信协议

TCP 提供连续字节流，一次读取可能只包含半个请求，也可能包含多个请求。Krpc 使用固定长度的前缀标记消息边界。下图中的长度字段均为 4 字节无符号整数，采用网络字节序。

```text
请求  | total_len | header_len | RpcHeader | 请求消息 |
响应  | body_len  | 响应消息 |
```

`total_len` 不包含自身，等于 `4 + header_len + 请求消息字节数`。[RpcHeader](src/Krpcheader.proto) 包含服务名、方法名和参数字节数。例如，头部为 24 字节、请求消息为 16 字节时，`total_len` 为 44，完整请求占 48 字节。

服务端等到缓冲区中至少有 `4 + total_len` 字节才解析请求，消费一帧后继续检查剩余数据。服务端限制 `total_len` 最大为 16 MiB，客户端限制响应体最大为 16 MiB。

## 运行示例

以下步骤以 Ubuntu 24.04 为例，也适用于 Windows 上的 WSL 2。示例使用本机回环地址。

### 安装依赖

```bash
sudo apt update
sudo apt install -y build-essential cmake git libboost-dev \
  protobuf-compiler libprotobuf-dev libzookeeper-mt-dev \
  libgoogle-glog-dev libgflags-dev zookeeperd
```

在 Krpc 源码目录之外编译并安装 [Muduo](https://github.com/chenshuo/muduo)。下面固定到用于本地验证的提交。

```bash
git clone https://github.com/chenshuo/muduo.git
git -C muduo checkout --detach f1fc77e0c13b80e5086ff457362c8a86d1b609d4
cmake -S muduo -B muduo/build -DCMAKE_BUILD_TYPE=Release \
  -DMUDUO_BUILD_EXAMPLES=OFF -DCMAKE_INSTALL_PREFIX=/usr/local
cmake --build muduo/build --parallel
sudo cmake --install muduo/build
sudo ldconfig
```

### 编译 Krpc

获取 Krpc 源码，进入项目根目录编译。构建产物为 `bin/server` 和 `bin/client`。

```bash
git clone https://github.com/zenning726/Krpc.git
cd Krpc
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

仓库中的 `.pb.cc` 和 `.pb.h` 由 `protoc 3.21.12` 生成。如果本机 Protobuf C++ 库提示版本不匹配，用与该库配套的 `protoc` 重新生成，再执行构建。

```bash
pb_dir=$(mktemp -d)
protoc -I src --cpp_out="$pb_dir" src/Krpcheader.proto
cp "$pb_dir/Krpcheader.pb.cc" src/
cp "$pb_dir/Krpcheader.pb.h" src/include/
protoc -I example --cpp_out=example example/user.proto
cmake --build build --parallel
```

### 启动 ZooKeeper 和示例

先启动 ZooKeeper，再从项目根目录分别在两个终端运行服务端和客户端。[`example/krpc.conf`](example/krpc.conf) 使用本机的 `2181` 和 `8000` 端口。

```bash
sudo service zookeeper start
./bin/server -i example/krpc.conf
```

```bash
./bin/client -i example/krpc.conf
```

客户端依次打印预热结果、三轮测量结果和汇总行。查看最后一行 `AGG:`，确认 `success=300000`、`fail=0`。终端中的延迟单位为微秒（`us`），上方表格已换算为毫秒。

## 项目目录

```text
Krpc/
├── CMakeLists.txt          # 顶层构建配置
├── src/                    # krpc_core 静态库
│   ├── include/            # 框架头文件
│   ├── Krpcheader.proto    # RPC 请求头
│   ├── Krpcchannel.cc      # 客户端调用与收发
│   ├── Krpcprovider.cc     # 服务注册与请求分发
│   ├── ServiceDiscovery.cc # 服务发现
│   ├── ConsistentHash.cc   # 一致性哈希路由
│   └── KrpcConnectPool.cc  # TCP 连接复用
├── example/
│   ├── caller/Kclient.cc   # 并发客户端与指标统计
│   ├── callee/Kserver.cc   # 模拟登录服务
│   ├── user.proto          # 服务接口与业务消息
│   └── krpc.conf           # 服务端及 ZooKeeper 地址
├── .gitignore
└── README.md
```

首次阅读源码时，可以从 [Login 接口](example/user.proto) 出发，沿着 [客户端调用](example/caller/Kclient.cc) → [请求组帧](src/Krpcchannel.cc) → [服务端分发](src/Krpcprovider.cc) → [业务实现](example/callee/Kserver.cc) 跟踪一次请求。要了解节点变化如何影响选址，可单独阅读 [ServiceDiscovery.cc](src/ServiceDiscovery.cc)。

## 常见问题

| 现象 | 排查方法 |
| --- | --- |
| 客户端提示 `Hash ring returned empty node!` | 检查 ZooKeeper 是否启动、服务端是否完成注册，以及双方是否连接到同一个 ZooKeeper。 |
| 客户端提示 `Borrow connection from pool failed!` | 确认服务端仍在监听，且客户端能访问注册的 IP 和端口。单机示例可用 `ss -lnt` 查看 8000 和 2181 端口。 |
| 编译时提示 Protobuf 版本不兼容 | 用 `protoc --version` 检查编译器版本，按上文步骤使用与 C++ 库配套的编译器重新生成两组文件。 |
| 想调整并发量或业务耗时 | 修改 [客户端](example/caller/Kclient.cc) 的 `kThreadCount`、`kRequestsPerThread`、`kMeasureRounds` 或 [服务端](example/callee/Kserver.cc) 的 `sleep_for`，重新编译后再运行。 |
