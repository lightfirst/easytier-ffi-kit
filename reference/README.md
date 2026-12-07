# Reference: the Vita3K glue / 参考：Vita3K 侧胶水

These files show how the bridge is wired into Vita3K. They are **not** part of
the reusable kit: they exist so you can see, in one place, what "hook your
socket layer" means in practice.

这些文件展示桥是如何接进 Vita3k 的。它们**不属于**可复用部分，只是把「挂住你的 socket
层」具体化，供对照参考。

| File | What it shows |
| --- | --- |
| `p2psocket.cpp` | `P2PSocket::bind/send_packet/recv_packet/connect/close` in online mode: bind the guest socket on `127.0.0.<n>`, ask the bridge for an overlay socket (`online::bindUdp`), send frames to the bridge, receive frames back and turn them into guest addresses |
| `socket.h.patch` | The fields the socket carries in online mode: the overlay handle, the guest-visible port and virtual port, the connected peer |
| `net.cpp.patch` | Where the online address provider is registered, so `SceNetCtl` reports the virtual IP to the game |
| `net.CMakeLists.txt.patch` | Adding the three source files and the `dl` library to the `net` target |
| `CMakeLists.txt.patch` | `add_game` links `net` into the game target and copies the FFI library next to the game (`EASYTIER_FFI_DIR`) |

| 文件 | 说明 |
| --- | --- |
| `p2psocket.cpp` | 联机模式下的 `P2PSocket::bind/send_packet/recv_packet/connect/close`：把 guest socket 绑到 `127.0.0.<n>`，向桥申请 overlay socket（`online::bindUdp`），把帧发给桥，收帧并还原成 guest 地址 |
| `socket.h.patch` | socket 在联机模式下携带的字段：overlay 句柄、guest 可见的端口与虚拟端口、已连接的对等端 |
| `net.cpp.patch` | 注册联机地址提供者的位置，让 `SceNetCtl` 向游戏报告虚拟 IP |
| `net.CMakeLists.txt.patch` | 把三个源文件和 `dl` 库加进 `net` 目标 |
| `CMakeLists.txt.patch` | `add_game` 把 `net` 链进游戏目标，并把 FFI 库拷到游戏旁边（`EASYTIER_FFI_DIR`） |

## Reading order / 阅读顺序

1. `socket.h.patch` — what state a bridged socket carries.
2. `p2psocket.cpp` — the bind and send/recv paths.
3. `net.cpp.patch` — how the game learns the virtual IP.
4. The two CMake patches — how the sources and the library get into the build.

1. `socket.h.patch`——被桥接的 socket 需要携带哪些状态。
2. `p2psocket.cpp`——bind 与收发路径。
3. `net.cpp.patch`——游戏如何得知虚拟 IP。
4. 两个 CMake 补丁——源码与库如何进入构建。
