# 把 EasyTier 联机移植到其他游戏

本包是 ss-delta（Vita3K fork）的 EasyTier 联机实现，按「与游戏无关」和「与 Vita3K
绑定」两部分拆开。它给出了一条可行路径：不装 VPN、不建 TUN 网卡、不做端口映射，让玩家
用房间号加入同一个虚拟网络，游戏自己的 LAN / Ad Hoc 代码原样跑在上面。

同样的部件可以用于其他游戏、其他模拟器。需要改的是胶水层：游戏自己的 socket 如何接到
桥上，以及游戏如何得知自己的虚拟地址。

* [包里有什么](#1-包里有什么)
* [适不适合你的游戏](#2-适不适合你的游戏)
* [工作原理](#3-工作原理)
* [接入步骤](#4-接入步骤)
* [必须按这些行为设计](#5-必须按这些行为设计)
* [Android](#6-android)
* [测试](#7-测试)
* [排错](#8-排错)
* [移植检查清单](#9-移植检查清单)

---

## 1. 包里有什么

| 路径 | 内容 | 能否直接复用 |
| --- | --- | --- |
| `src/et_dataplane.h/.cpp` | EasyTier 原生数据面 ABI v3 的运行时加载与 C++ 封装：控制面、TCP、UDP、异步发送、错误文本。与 Rust 库没有链接期依赖。 | 可以，原样使用 |
| `src/easytier_net.h/.cpp` | 实例生命周期：拼 TOML 配置、在后台线程启动实例、等待虚拟 IP、提供状态和对等端列表。 | 可以，改三处默认值 |
| `src/online.h/.cpp` | 回环桥：让 guest 的 socket 仍然是真实的宿主 UDP socket，把每个数据报转发到虚拟网络里的 EasyTier socket。 | 参考，边缘需要改写 |
| `reference/vita3k/` | Vita3K 侧胶水：`p2psocket.cpp`，以及 `net/socket.h`、`net.cpp`、`net/CMakeLists.txt`、根 `CMakeLists.txt` 的补丁。 | 仅作参考 |
| `setup/build-easytier-ffi.py` | 从固定的 EasyTier 提交构建 `easytier-ffi`，支持桌面与 Android。 | 可以 |
| `tests/` | 一个 mock 的 `easytier-ffi` 和三个宿主测试，不需要网络。 | 可以 |
| `patches/0043-*.patch` | 完整集成补丁，便于一次看全整个改动。 | 参考 |
| `docs/EASYTIER.md` | 设计、配置与日常运行。 | — |
| `docs/DATA_PLANE_ABI.md` | 封装所调用的 ABI 的上游规范。 | — |

代码是 GPL-2.0（来自 Vita3K）。EasyTier 本身是 LGPL-3.0；库在运行时通过
`dlopen`/`LoadLibrary` 加载，你的程序并不链接它。移植前请对照你目标项目的许可证确认
两者都兼容。

---

## 2. 适不适合你的游戏

接入需要你这边具备三件事：

1. **一层可以拦截的 socket。** 参考实现挂的是模拟器的 P2P socket 类。游戏有自己的
   socket 封装、可以改写的 `accept`/`recvfrom` 垫片，或能改道的 `sendto`/`recvfrom`
   调用，都可以。
2. **宿主 socket。** 桥把 guest 的 socket 保留为 `127.0.0.<n>` 上的真实 UDP socket，
   在它们与 overlay 之间转发数据报。你需要能创建宿主 UDP socket 和线程。
3. **一种把地址告诉游戏的方式。** 游戏必须能看到虚拟 IP（例如通过 `getsockname`、
   网卡地址查询，或系统提供的「我的 IP」调用）。

选择接入层级：

| 层级 | 适用场景 | 你需要写 |
| --- | --- | --- |
| **A. 只用 FFI 封装**（`et_dataplane`） | 游戏已有一层 socket 抽象，可以让它改走另一个 socket | 在你的 socket 与 `etdp::UdpSendTo/UdpRecvFrom` 之间写收发循环 |
| **B. 封装 + 生命周期**（`et_dataplane` + `easytier_net`） | 希望由本包启动、配置、监控 EasyTier，数据路径自己写 | 数据路径 |
| **C. 完整桥**（再加 `online.cpp`） | 游戏要求 socket 是真实的（在描述符上 epoll/select、依赖接收超时、会 abort socket）。ss-delta 就是这一层 | 边缘胶水：地址转换、bind/close、地址提供者 |

C 层工作量最大，但行为最稳：游戏保留自己的 socket 语义，新增的只有桥。

---

## 3. 工作原理

```text
游戏（LAN / Ad Hoc 代码不改）
  └─ 你的 socket 层
       └─ guest UDP socket：127.0.0.<player>:<port>     （真实的宿主 socket）
            └─ 回环桥（online.cpp）
                 ├─ EasyTier 数据面 UDP socket，绑定到虚拟网络里的同一组合端口
                 ├─ EasyTier 实例：no_tun = true，network = "<前缀>-<房间号>"
                 └─ EasyTier 汇合节点 + NAT 穿透 / 中继
```

**为什么用回环桥，而不把游戏的 socket 直接接进 EasyTier？** 因为游戏的代码依赖 socket
是真实的：它会在描述符上 select，会设置接收超时，会 abort socket。一个只存在于库内部的
虚拟 socket 会同时破坏这三件事。桥让 guest 一侧保持真实，只搬运数据报。

**帧格式。** guest socket 与桥之间的每个数据报都带一个 28 字节的头，主机字节序（两端在
同一台机器上）：

| 偏移 | 大小 | 字段 | 含义 |
| --- | --- | --- | --- |
| 0 | 4 | `magic` | `0x53444554`（"SDET"） |
| 4 | 2 | `version` | 1 |
| 6 | 2 | `flags` | 保留 |
| 8 | 4 | `dstIp` | 目的虚拟 IP，主机序 |
| 12 | 2 | `dstPort` | 目的端口 |
| 14 | 2 | `dstVport` | 目的虚拟端口（游戏自己的端口号） |
| 16 | 4 | `srcIp` | 发送方虚拟 IP |
| 20 | 2 | `srcPort` | 发送方端口 |
| 22 | 2 | `srcVport` | 发送方虚拟端口 |
| 24 | 2 | `payloadLen` | 头之后的字节数 |
| 26 | 2 | `reserved` | 0 |

**端口映射。** 游戏 socket 使用「端口 + 虚拟端口」两个值（PS Vita 的 P2P socket 就是
这样）。桥为每个虚拟端口绑定一个 overlay socket，端口是 `port + vport`，两个值都写进
帧头。如果你的游戏只有一个端口号，虚拟端口传 0，映射就退化成每个端口一个 overlay
socket。

**地址。** EasyTier 的 DHCP 从 `198.18.0.0/16`（RFC 2544 基准测试段）给每个节点分配
地址。所有对等端看到的同一个节点地址相同——当游戏协议在载荷里携带 IP 地址时，这一点
很关键。

**广播。** 发往 `255.255.255.255` 的数据报会经过 EasyTier，它的 peer manager 会转发给
每一个有 IPv4 路由的对等端。桥还会向每个已连接对等端的虚拟 IP 各发一份，作为不支持
受限广播的协议栈的兜底。

---

## 4. 接入步骤

### 4.1 构建 FFI 库

桌面，在源码树里：

```sh
python setup/build-easytier-ffi.py --bin-dir build/bin
```

脚本会克隆固定提交（`dbd665d247bfdb50a5a31e9897c72dc0a3e44154`）的 EasyTier，执行
`cargo build -p easytier-ffi --release --features c-abi,ffi-dataplane`，再把 cdylib
拷到游戏旁边。需要 Rust、C/C++ 工具链、CMake 和 `protoc`；Android 上还需要给
`kcp-sys` 的 bindgen 用的 `libclang`。首次构建约 10–25 分钟。

Android：

```sh
python setup/build-easytier-ffi.py --android --bin-dir build/android/bin
```

见 [Android](#6-android)。

### 4.2 把源码加进构建

本包需要 C++17，POSIX 上还需要动态加载器：

```cmake
add_library(easytier STATIC
    src/et_dataplane.cpp
    src/easytier_net.cpp
    src/online.cpp          # 仅 C 层
)
target_include_directories(easytier PUBLIC src)
if(NOT WIN32)
    target_link_libraries(easytier PUBLIC ${CMAKE_DL_LIBS})
endif()
```

源码 include 的是 `<net/online/*.h>`：要么保持这个目录结构，要么改 include 路径。它们还
include 了 `<util/log.h>` 和 `<util/net_utils.h>`：把 include 路径指向你自己的日志头，
或者先用 `tests/stub/util/` 里的桩头文件跑通第一版。

### 4.3 运行时加载库

`etdp::Load` 接受一个显式路径和一个搜索目录：先试显式路径，再试
`<searchDir>/<库文件名>`，最后试裸名字。`easytier_net` 把可执行文件所在目录作为
`searchDir`，在 Windows、Linux、macOS 上都能找到游戏旁边的库。

```cpp
etdp::Load(nullptr, exeDir);          // 桌面
etdp::Load(nullptr, nullptr);         // Android：用裸名字，从 APK 里解析
```

Android 上游戏是 APK 原生库目录里的 `lib<game>.so`，没有「可执行文件旁边的目录」。用
裸名字（`libeasytier_ffi.so`）请求，app 的 class-loader namespace 会从同一个 APK 里
解析它。Vita3K 的胶水随后还会退回到自己的目录，所以手工拷进去的库也能加载。

### 4.4 配置

`easytier_net` 从 `EasyTierSettings` 拼出 EasyTier 的 TOML：

```cpp
EasyTierSettings s;
s.instanceName  = "my-game";              // 实例名，也要传给 OpenSession
s.networkName   = "my-game-" + roomCode;  // 房间号转大写
s.networkSecret = roomCode;               // 房间号就是密钥，要选猜不到的
s.peers         = "tcp://public.easytier.cn:11010";  // 汇合节点，逗号分隔
s.noTun         = true;                   // 不建 TUN，不需要 root，不建虚拟网卡
s.dhcpCidr      = "198.18.0.0/16";        // 自动分配虚拟 IP
```

生成的配置是：

```toml
instance_name = "my-game"
dhcp = "198.18.0.0/16"          # 或 ipv4 = "198.18.0.1/16" + dhcp = false
listeners = []                  # 不监听：汇合节点就是会合点
[network_identity]
network_name = "my-game-ABCD-1234"
network_secret = "ABCD-1234"
[[peer]]
uri = "tcp://public.easytier.cn:11010"
[flags]
no_tun = true
latency_first = true
multi_thread = true
bind_device = false
disable_upnp = true
data_compress_algo = 2
```

两条规则决定房间能不能凑齐人：所有玩家的 `peers` 列表必须一致；房间号在变成网络名之前
要归一化（转大写、去空白），这样两个人输入大小写不同也能进同一个房间。

### 4.5 生命周期

```cpp
EasyTierStartup(settings);            // 只有立即的配置错误才返回 false
EasyTierWaitReady(30000);             // 阻塞到拿到虚拟 IP
std::string vip = EasyTierGetVip();   // "198.18.0.1"
std::vector<uint32_t> peers = EasyTierGetPeerVips();
EasyTierShutdown();                   // 关会话、停实例、卸载库
```

`EasyTierStartup` 在自己的线程里跑完整流程：加载库、解析配置、启动实例、等待实例信息里
出现 `virtual_ipv4`、打开数据面会话。界面用 `EasyTierStatus()` 轮询即可；等待超时不要
重启实例，这个等待是可以重试的。

### 4.6 桥（C 层）

`online.cpp` 里的参考桥做四件事：

1. **在 `127.0.0.<n>` 上建一个回环 socket**，并把桥的地址告诉游戏。游戏的 socket 把数据
   报发到这里。
2. **`bindUdp(port, vport, guestIp, guestPort)`** 创建 overlay socket：在虚拟网络里
   `etdp::UdpBind(port + vport)`，再起一个线程收数据并写成帧发给 guest socket。
3. **发送路径**：从 guest socket 收到帧后解析，用 `etdp::UdpSendTo` 把载荷发到
   `(dstIp, dstPort + dstVport)`。广播发往 `255.255.255.255`；`broadcastFanout` 打开时，
   再向每个已连接对等端的虚拟 IP 各发一份。
4. **对等端表**：`peerPollLoop` 每秒向实例查询一次对等端，刷新扇出列表。

发送路径在数据包循环里使用 `UdpSendToAsync`，这样一个已经掉线的对等端不会卡住发送方；
字节在 FFI 返回前就被复制走了。

### 4.7 把地址告诉游戏

游戏需要在「我的局域网地址」的位置看到虚拟 IP。Vita3K 里这是 `net_utils` 的一个钩子：

```cpp
net_utils::set_online_address_provider([](uint32_t &addr, uint32_t &broadcast) {
    if (!waitReady(15000))
        return false;
    addr = htonl(localVip());
    broadcast = htonl(0xFFFFFFFFu);
    return true;
});
```

在你的系统里找到等价的位置：guest socket 上的 `getsockname`、网卡地址查询，或者游戏用来
构造对等端表的系统调用。

### 4.8 关闭顺序

先关 guest socket，再停桥的线程，最后关 EasyTier。拆桥的时候游戏可能还在轮询自己的
socket；先关 EasyTier 会让这些调用在 FFI 内部失败。

---

## 5. 必须按这些行为设计

以下几条来自原始集成，也写在封装的注释里，是实战中真正会踩到的：

* **connect 成功不代表对端有服务。** 要做应用层握手，3–5 秒没有回应就断开。
* **对端退出不会收到通知。** 用心跳和超时；虚拟网络会保留该地址。
* **数据报不要超过 1200 字节**，避免分片。
* **实例启动后的最初几秒，操作可能返回 `kInstanceStopped`。** 当成可重试，不要当成失败。
* **`GetInstanceInfo` 和 `WaitInstanceReady` 是同步 RPC。** 不要高频轮询；桥对对等端列表
  的轮询是每秒一次。
* **每个进程只有一个数据面会话。** 第二次 `OpenSession` 返回 `kSessionBusy`。
* **虚拟 IP 就是身份。** 把 IP 地址写进载荷的游戏（房间列表、匹配）依赖所有对等端看到
  同一个地址。

---

## 6. Android

FFI 用 NDK 交叉编译，随 APK 一起发布：

```sh
python setup/build-easytier-ffi.py --android --bin-dir build/android/bin
```

* **ABI**：默认 `arm64-v8a`；`--abi arm64-v8a,x86_64` 会加上模拟器的架构。
* **页大小**：库以 `-Wl,-z,max-page-size=16384` 链接，这是 Android 15 的 16 KiB 页所要求
  的对齐。手工构建 crate 时也要保留这个参数。
* **bindgen**：`kcp-sys` 在构建期生成绑定，传给 bindgen 的是裸的
  `aarch64-linux-android` 三元组，而 r26 起 NDK 的 sysroot 不接受未带版本的三元组。脚本
  会用带版本的三元组设置 `BINDGEN_EXTRA_CLANG_ARGS`。
* **打包**：把库放进 `jniLibs/<abi>/`，Gradle 会把它和 `lib<game>.so` 打在一起；设备上用
  裸名字加载（见 4.3）。
* **NDK 版本**：桥周围的 Vita3K C++ 需要 NDK r27 或更新（`std::ranges::to`、
  `std::ranges::contains`）；FFI 本身不需要。

---

## 7. 测试

包里带一个 mock 的 `easytier-ffi`，用进程内队列实现数据面 ABI，另外有三个不需要网络的
宿主测试：

```sh
sh tests/build-and-run.sh
```

* `test_et_dataplane`——针对 mock 的加载、配置、实例、会话、UDP bind/send/recv。
* `test_easytier_net`——生命周期、虚拟 IP 与对等端解析。
* `test_online`——桥的回环：guest socket 发一帧，桥转发，mock 回送，guest 收到。

要在同一台 PC 上做真实双人测试，用不同的 `loopbackOctet`（1 和 2）和相同的房间号启动
两份游戏；它们会像两台机器一样通过汇合节点相遇。

---

## 8. 排错

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `easytier_ffi not found` | 库不在搜索路径里 | 放到可执行文件旁边，或给 `etdp::Load` 传显式路径；Android 上用 `unzip -l app.apk \| grep easytier` 检查 |
| `no virtual IP: DHCP did not assign one` | 汇合节点不可达，或两边房间号不同 | 检查 `peers`、防火墙，确认所有人用同一个房间号 |
| 搜不到房间 | 广播没有送到对等端 | 检查每台机器的房间号与版本；在 socket 层打开数据报跟踪，看广播是否离开了 guest |
| 延迟高 | EasyTier 正在通过公共节点中继 | 直连需要 UDP 打洞；两端都是对称 NAT 时会退回中继。离玩家更近的私有汇合节点会有帮助 |
| 两个人拿到同一个虚拟 IP | DHCP 冲突 | 在一台机器上固定 `ipv4` 来定位问题 |
| 启动时 `kInstanceStopped` | 实例还在启动 | 重试；最初几秒把它当作暂时状态 |
| `kSessionBusy` | 同一进程开了第二个会话 | 每个进程只保留一个会话 |

---

## 9. 移植检查清单

1. 确定接入层级（A、B 或 C）。
2. 为各平台构建 FFI；Android 上检查 16 KiB 对齐和 `jniLibs` 目录结构。
3. 把 `et_dataplane`（以及 `easytier_net`）加进构建；提供或桩掉 `util/log.h`、
   `util/net_utils.h`。
4. 改掉三处默认值：`EasyTierSettings::instanceName`、`Settings::instanceName`，以及
   `"ss-delta-"` 这个网络名前缀。
5. 把游戏的配置映射到 `EasyTierSettings`：房间号、汇合节点、可选的固定 IP。
6. 实现数据路径：要么在 `etdp::Udp*` 上写收发循环，要么使用回环桥（C 层）。
7. 用游戏查询「我的 IP」的那个调用，把虚拟地址交给它。
8. 检查游戏协议的数据报大小、心跳与超时。
9. 跑三个宿主测试，再在同一台 PC 上跑双实例测试。
10. 保持关闭顺序：guest socket → 桥 → EasyTier。
