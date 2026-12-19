# Krpc

Krpc 是一个 C++20 RPC 学习项目，使用 Muduo 处理 TCP I/O、Protobuf 定义服务和序列化消息、ZooKeeper 注册与发现服务。仓库包含一个模拟登录服务和并发客户端，可在 Linux 或 WSL 中运行。

## 调用流程

1. **服务注册。** 服务端用 Protobuf descriptor 建立服务和方法的索引，并把实例登记为 ZooKeeper 临时节点，例如 `/UserServiceRpc/127.0.0.1:8000`。
2. **服务发现与选址。** 客户端读取服务的子节点，用 ZooKeeper watch 感知变化，由后台线程刷新节点列表。一致性哈希环将请求编号映射到一个实例。
3. **连接与传输。** 客户端从目标实例的连接池借用 TCP 长连接，发送请求并读取完整响应。连接池用 MPMC 队列保存空闲连接，通信失败时关闭连接并回收名额。
4. **解析与执行。** 服务端用长度字段从 TCP 字节流中提取完整请求，再把业务调用交给 Muduo 线程池。业务回调序列化结果并写回连接。

服务发现和哈希环使用原子发布的快照，让常见读路径无需获取写侧互斥锁。后台平衡线程根据采样计数调整虚拟节点数。服务端的任务队列有容量上限。

### TCP 帧格式

| 方向 | 帧字段顺序 |
| --- | --- |
| 请求 | `总长度(4 B) · RPC 头长度(4 B) · RpcHeader · 请求消息` |
| 响应 | `响应体长度(4 B) · 响应消息` |

长度字段使用网络字节序。请求总长度从 RPC 头长度字段开始计数。[`RpcHeader`](src/Krpcheader.proto) 包含服务名、方法名和参数字节数。

## 编译和运行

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

客户端预热 100 条连接，并用 100 个线程发起模拟登录调用。预热后运行三轮，每轮每个线程发出 1,000 次请求。输出包含成功和失败次数、QPS，以及成功请求的平均延迟、p50、p95、p99、p99.9 和最大值。服务端在登录处理里模拟 5 ms 的业务耗时。

### 一次本地运行结果

环境为 WSL 2 / Ubuntu 24.04，Intel Core i9-12900K，GCC 13.3，CMake 3.28.3，Protobuf 3.21.12，ZooKeeper 3.9.1。服务端、客户端和 ZooKeeper 在同一台机器上通过回环地址通信。以下为 Release 构建下三轮测量的汇总，预热轮次未计入。

| 成功 | 失败 | QPS | 平均延迟 | p95 | p99 |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 300,000 | 0 | 19,029.6 | 5.245 ms | 5.447 ms | 5.639 ms |

## 源码入口

| 文件 | 职责 |
| --- | --- |
| [`src/Krpcchannel.cc`](src/Krpcchannel.cc) | 客户端调用、请求组帧和响应读取 |
| [`src/Krpcprovider.cc`](src/Krpcprovider.cc) | 服务注册、收包、任务分发和响应 |
| [`src/ServiceDiscovery.cc`](src/ServiceDiscovery.cc) | ZooKeeper watch 与服务实例快照刷新 |
| [`src/ConsistentHash.cc`](src/ConsistentHash.cc) | 虚拟节点、请求路由和采样再平衡 |
| [`src/KrpcConnectPool.cc`](src/KrpcConnectPool.cc) | 按实例借还和复用连接 |
| [`example/user.proto`](example/user.proto) | 示例服务和请求、响应定义 |

## 代码来源与参考

本仓库整理了 Krpc 的一个学习版本，部分应用配置、RPC 控制器和 Protobuf 定义与 [CV-dalao/RPC-main](https://github.com/CV-dalao/RPC-main) 共用代码。参考仓库提供了 Krpc 的实现和 WSL 搭建文档。本页的运行结果来自本仓库版本的本地验证。
