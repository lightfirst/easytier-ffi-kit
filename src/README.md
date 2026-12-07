# Source map / 源码说明

Code extracted from the ss-delta fork of Vita3K, commit `4569dcf`
(`ss-delta: online Ad Hoc Play through EasyTier (no TUN)`). Every file is
verbatim; nothing was rewritten for this package.

代码提取自 ss-delta（Vita3K fork）提交 `4569dcf`，逐字节原样，未做改写。

## Reusable as-is / 可直接复用

| File | Role | Depends on |
| --- | --- | --- |
| `et_dataplane.h/.cpp` | Runtime loader + C++ wrapper of EasyTier's native data-plane ABI v3 (control plane, TCP, UDP, async send, error text). No link-time dependency on the Rust cdylib. | C++17, `LoadLibrary`/`dlopen` |
| `easytier_net.h/.cpp` | Instance lifecycle: builds the TOML, starts the instance on a thread, waits for the virtual IP, exposes status/peers. | `et_dataplane`, a logging macro header (`util/log.h`) |

`et_dataplane` is game-agnostic: it knows nothing about sockets of the emulated
system. `easytier_net` is game-agnostic too, apart from three defaults you may
want to rename (see below).

`et_dataplane` 与游戏无关：它只封装 EasyTier 的原生 ABI，不知道模拟器socket 的存在。
`easytier_net` 也与游戏无关，只有三处默认值可能需要改（见下）。

### Three defaults to rename / 需要改的三处默认值

1. `EasyTierSettings::instanceName` (default `"ss-delta"`) — the EasyTier
   instance name; must match the name passed to `OpenSession`.
2. `Settings::instanceName` in `online.h` (default `"ss-delta"`).
3. The network name prefix in `online.cpp`: `et.networkName = "ss-delta-" + code`
   (the room code is upper-cased, and the same string is used as the network
   secret). Change the prefix when porting, so two games do not join each
   other's networks.

## Reference implementation / 参考实现（需要按你的系统改写）

| File | Role |
| --- | --- |
| `online.h/.cpp` | The loopback bridge: keeps the guest's P2P sockets as real host UDP sockets on `127.0.0.<n>` and forwards every datagram to an EasyTier data-plane UDP socket bound to the same combined port (`3658 + vport`). 28-byte frame header, broadcast fan-out, VIP helpers. |
| `../reference/vita3k/p2psocket.cpp` | Vita3K's `P2PSocket` bind/send/recv/connect/close over the bridge in online mode. |
| `../reference/vita3k/*.patch` | The hooks in Vita3K itself: `net/socket.h`, `net.cpp` (address provider), `net/CMakeLists.txt`, root `CMakeLists.txt` (`add_game` copies the FFI next to the game). |

`online.cpp` is written against Vita3K's socket types (`SceNetSockaddr`,
`SceNetSockaddrIn`, `sin_vport`). The bridge logic itself (frame build/parse,
bind, fan-out, threads) is portable; the address conversion at the edges is
not.

`online.cpp` 依赖 Vita3K 的 socket 类型（`SceNetSockaddr`、`sin_vport`）。
桥的核心逻辑（帧的构造/解析、绑定、广播扇出、线程）可以移植，边缘的地址转换需要按
你的系统改写。

## Project headers you must supply / 需要你提供的两个头文件

The sources include two project headers. The kit ships test stubs for them
(`../tests/stub/util/log.h`, `../tests/stub/util/net_utils.h`); in a real port,
point the include path at your own logging and address helpers.

| Header | Used for | Stub |
| --- | --- | --- |
| `util/log.h` | `LOG_INFO/LOG_WARN/LOG_ERROR("...{}", args)` | `tests/stub/util/log.h` (fprintf) |
| `util/net_utils.h` | `net_utils::hton32` style helpers in `online.cpp` | `tests/stub/util/net_utils.h` |

## Thread model / 线程模型

* `EasyTierStartup` runs the whole start sequence on its own thread and signals
  a condition variable; `EasyTierWaitReady` blocks on it with a timeout.
* `online::start` starts the EasyTier thread, a loopback receive thread per
  guest socket and one overlay receive thread per bound port.
* `online::stop` closes guest sockets first, then stops the bridge, then shuts
  EasyTier down. Keep that order: the game may still be polling its sockets.

## Build requirements / 构建要求

* C++17 or newer (`std::bit_cast` is used by the Vita3K glue, not by the kit).
* On POSIX: link `${CMAKE_DL_LIBS}` (`-ldl`).
* On Windows: `ws2_32` for the socket calls in `online.cpp`; the wrapper itself
  only needs `kernel32`.
