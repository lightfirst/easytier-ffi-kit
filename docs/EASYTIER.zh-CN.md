# EasyTier 联机：设计、配置与运行

本文是这套件面向使用者的一面：联机需要什么、各项设置什么意思、一次联机如何进行、出了
问题怎么办。接入侧——如何把桥接进一个游戏——见 [PORTING.zh-CN.md](PORTING.zh-CN.md)。

## 目录

1. [前提条件](#1-前提条件)
2. [一次联机如何进行](#2-一次联机如何进行)
3. [配置](#3-配置)
4. [开始游戏](#4-开始游戏)
5. [排错](#5-排错)
6. [限制](#6-限制)

---

## 1. 前提条件

* **每位玩家使用同一版本的游戏。** 游戏自己的协议通常会校验版本，虚拟网络解决不了版本
  不一致。
* **游戏旁边有 EasyTier FFI 库**（Windows 是 `easytier_ffi.dll`，Linux 和 Android 是
  `libeasytier_ffi.so`，macOS 是 `libeasytier_ffi.dylib`）。库在运行时加载，游戏并不
  链接它。Android 上它随 APK 一起发布。
* **一个可达的汇合节点。** 默认是 EasyTier 的公共共享节点
  `tcp://public.easytier.cn:11010`。私有节点也可以，通常对同一地区的玩家更快。
* **所有玩家共用的房间号。** 房主选一个并告诉其他人。它会成为虚拟网络的名字和密钥，
  所以要选猜不到的（`K7Q2-M4X9-P8L3`，而不是 `1234`）。

## 2. 一次联机如何进行

```text
启动      加载库、解析配置、启动实例
          （no_tun = true，network_name = "<前缀>-<房间号>"）
             |
连接      实例连上汇合节点，然后与其他每个节点建立连接
             |
地址      EasyTier 的 DHCP 分配虚拟 IP（198.18.0.0/16）
             |
数据面    游戏的数据报在它自己的 socket 与 overlay 之间转发
          （每个虚拟端口一个 overlay UDP socket）
             |
游戏      游戏的 LAN / Ad Hoc 代码原样跑在上面
```

首次连接需要几秒：连接汇合节点，然后与每个对等端做 NAT 穿透。如果双方都在对称 NAT
后面，EasyTier 会通过公共节点中继，延迟更高，但仍然可以玩。

日志里应该能看到（具体措辞由游戏决定）：

```text
Online: EasyTier starting for room ABCD-1234 (network ss-delta-ABCD-1234), bridge 127.0.0.1:54321
Online: EasyTier ready, VIP 198.18.0.1/16
Online: UDP 36991 <-> loopback 127.0.0.1:36991 (VIP 198.18.0.1:36991)
```

## 3. 配置

参考实现读取以下设置。把它们映射到你游戏的配置文件或设置界面。

| 设置 | 含义 | 默认值 |
| --- | --- | --- |
| `network` | `online` 选择 EasyTier 路径；其他取值是游戏自己的 LAN 与本地模式 | 依平台而定 |
| `room_code` | 所有玩家共用；转大写后作为网络名后缀和密钥 | 无——没有房间号联机模式不会启动 |
| `easytier_peers` | 汇合节点，逗号、分号或空格分隔；所有玩家必须使用同一列表 | `tcp://public.easytier.cn:11010` |
| `easytier_ipv4` | 固定本节点的虚拟 IP（`198.18.0.1/16`）。留空则由 DHCP 分配 | 空 |

库会从可执行文件旁边（`searchDir`）查找；如果你给 `etdp::Load(dllPath, searchDir)`
传了显式路径，也可以从指定路径加载——只有玩家确实需要时才把它做成设置项。

ss-delta 格式的示例：

```ini
[multiplayer]
network = online
room_code = K7Q2-M4X9-P8L3
easytier_peers = tcp://public.easytier.cn:11010
; easytier_ipv4 = 198.18.0.1/16   ; 留空则自动分配
```

修改房间号或汇合节点列表后要重启游戏：网络只在启动时加入一次。

**私有汇合节点。** 在一台所有玩家都能访问的主机上运行
`easytier-core --network-name <name> --network-secret <secret>`（节点本身不需要公网 IP，
但必须能被玩家访问到），再把它的 `tcp://host:11010` 或 `udp://host:11010` 填进
`easytier_peers`。

## 4. 开始游戏

1. 所有玩家用相同的房间号和汇合节点列表启动游戏。
2. 房主在游戏自己的联机菜单里创建房间。
3. 其他玩家搜索并加入。

不需要别的：不用 VPN、不用虚拟网卡、不用端口映射。游戏的 LAN / Ad Hoc 代码没有改动，
overlay 位于它的 socket 之下。

## 5. 排错

**找不到库。** 把库放到可执行文件旁边（Android 上是放进 APK），或者把完整路径传给
`etdp::Load`。Linux 上 `ldd libeasytier_ffi.so` 能看出缺少的运行库。Android 上如果库在
APK 里却加载失败，`adb logcat` 会给出链接器的原因。

**拿不到虚拟 IP。** 汇合节点不可达，或者两边房间号不同。检查 `easytier_peers`、防火墙
和房间号。

**搜不到房间。** 确认所有玩家使用相同的房间号和版本、房主已经创建房间、汇合节点可达。
如果游戏的 socket 层有数据报跟踪，打开它看广播是否离开了 guest。

**延迟高。** EasyTier 正在走中继。直连需要 UDP 打洞；两端都是对称 NAT 时会退回公共
节点。离玩家更近的私有汇合节点会有帮助。

**两个人拿到同一个虚拟 IP。** EasyTier 的 DHCP 通常会化解冲突。如果持续出现，在一台
机器上固定 `easytier_ipv4` 来定位问题。

**已经离开的玩家仍在列表里。** 虚拟网络不会通知有人离开。游戏自己的超时机制会把该
对等端清掉；如果游戏没有这种机制，加一个心跳。

## 6. 限制

* **参考桥只转发 UDP。** FFI 封装本身也有 TCP（`TcpListen`、`TcpConnect`、`TcpRead`、
  `TcpWriteAll`），但桥转发的是数据报。需要流式 socket 的游戏要在同一数据面上再写一个
  回环 TCP 代理。
* **每个进程一个会话。** 一个进程只打开一个数据面会话；第二次打开返回 `kSessionBusy`。
* **桌面与 Android。** 库按平台构建；参考集成不支持 iOS。
* **一个房间号对应一个网络。** 房间号映射到一个虚拟网络；两组人共用同一个房间号就会在
  同一个网络里。
* **不建 TUN，不需要 root。** `no_tun = true` 让这套方案不需要管理员权限、也不需要虚拟
  网卡；这也是为什么游戏的 socket 必须被桥接，而不是被替换。
