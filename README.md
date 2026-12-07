# EasyTier FFI Integration Kit / EasyTier FFI 移植套件

**中文** | [English](#english)

把 EasyTier 的去中心化联机能力接到别的游戏里：不用 VPN、不用 TUN 网卡、不用端口映射，
玩家用房间号加入同一个虚拟网络，游戏自己的 LAN / Ad Hoc 代码原样运行。

代码提取自 ss-delta（Vita3K fork）提交 `4569dcf`，逐字节原样，未做改写；文档为中英双语。

## 目录结构

| 路径 | 内容 |
| --- | --- |
| `src/` | 可复用源码：`et_dataplane`（FFI 封装）、`easytier_net`（实例生命周期）、`online`（回环桥，参考实现） |
| `reference/vita3k/` | Vita3K 侧胶水与补丁，说明「游戏 socket 如何接到桥上」 |
| `setup/` | `build-easytier-ffi.py`：从固定的 EasyTier 提交构建 FFI（桌面与 Android） |
| `tests/` | mock `easytier-ffi` 与三个宿主测试，不需要网络 |
| `docs/` | 移植指南、设计/配置/运行说明、上游 ABI 规范、ss-delta 原始文档 |
| `patches/` | 完整集成补丁 `0043`，便于一次看全整个改动 |

## 快速开始

```sh
# 1. 构建 FFI（需要 Rust、C/C++ 工具链、CMake、libclang）
python setup/build-easytier-ffi.py --bin-dir build/bin

# 2. 跑宿主测试（只需要 g++）
sh tests/build-and-run.sh

# 3. 读移植指南
#    docs/PORTING.zh-CN.md   中文
#    docs/PORTING.md         English
```

## 三分钟理解

```text
游戏（不改）
  └─ 你的 socket 层
       └─ guest UDP socket：127.0.0.<n>:<port>   （真实宿主 socket）
            └─ 回环桥 online.cpp
                 └─ EasyTier 数据面 UDP socket（虚拟网络，no_tun）
```

关键点：游戏的 socket 必须保持「真实」——它要在描述符上 select、依赖接收超时、会
abort。桥只在数据报这一层搬运，不替换 socket。

## 许可证

* 本包中的 C++ 代码来自 Vita3K，许可证为 **GPL-2.0**。
* EasyTier 本身为 **LGPL-3.0**；库在运行时通过 `dlopen` / `LoadLibrary` 加载，你的程序
  不链接它。
* 移植到其他项目前，请确认你的项目许可证与两者兼容。

---

# English

**[中文](#easytier-ffi-integration-kit--easytier-ffi-移植套件)** | **English**

Give another game decentralized online play through EasyTier: no VPN, no TUN
device, no port forwarding. Players join one virtual network by room code, and
the game's own LAN / Ad Hoc code runs unchanged.

The code is extracted verbatim from ss-delta (a Vita3K fork) at commit
`4569dcf`; the documentation is in Chinese and English.

## Layout

| Path | Contents |
| --- | --- |
| `src/` | Reusable sources: `et_dataplane` (FFI wrapper), `easytier_net` (instance lifecycle), `online` (the loopback bridge, reference implementation) |
| `reference/vita3k/` | The Vita3K glue and its patches: how the game's sockets reach the bridge |
| `setup/` | `build-easytier-ffi.py`: builds the FFI from the pinned EasyTier commit, for desktop and Android |
| `tests/` | A mock `easytier-ffi` and three host tests; no network needed |
| `docs/` | The porting guide, design/configuration/operation notes, the upstream ABI spec, the original ss-delta document |
| `patches/` | The complete integration as patch `0043`, for reading the whole change at once |

## Quick start

```sh
# 1. Build the FFI (needs Rust, a C/C++ toolchain, CMake, libclang)
python setup/build-easytier-ffi.py --bin-dir build/bin

# 2. Run the host tests (needs only g++)
sh tests/build-and-run.sh

# 3. Read the porting guide
#    docs/PORTING.md         English
#    docs/PORTING.zh-CN.md   Chinese
```

## The idea in one picture

```text
Game (unchanged)
  └─ your socket layer
       └─ guest UDP socket: 127.0.0.<n>:<port>   (a real host socket)
            └─ the loopback bridge, online.cpp
                 └─ EasyTier data-plane UDP socket (virtual network, no_tun)
```

The point: the game's sockets must stay real — it selects on their descriptors,
relies on receive timeouts, and aborts them. The bridge moves datagrams only; it
does not replace the sockets.

## Licence

* The C++ code in this package comes from Vita3K and is **GPL-2.0**.
* EasyTier itself is **LGPL-3.0**; the library is loaded at run time through
  `dlopen` / `LoadLibrary`, so your program does not link it.
* Before porting into another project, check that its licence is compatible
  with both.
