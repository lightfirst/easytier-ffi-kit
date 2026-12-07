# Porting EasyTier online play to another game

This package is the EasyTier integration of ss-delta (a Vita3K fork), split
into the parts that are game-agnostic and the parts that are tied to Vita3K.
It shows one working way to give a game peer-to-peer play over the internet
without a VPN, without a TUN device and without port forwarding: the players
join a virtual network by room code, and the game's own LAN/Ad Hoc code runs
unchanged on top of it.

The same pieces fit other games and other emulators. What changes is the glue:
how your game's sockets reach the bridge, and how the game learns its virtual
address.

* [What is in the package](#1-what-is-in-the-package)
* [Will it fit your game?](#2-will-it-fit-your-game)
* [How it works](#3-how-it-works)
* [Step by step](#4-step-by-step)
* [Behaviour you must design for](#5-behaviour-you-must-design-for)
* [Android](#6-android)
* [Testing](#7-testing)
* [Troubleshooting](#8-troubleshooting)
* [Porting checklist](#9-porting-checklist)

---

## 1. What is in the package

| Path | What it is | Reusable? |
| --- | --- | --- |
| `src/et_dataplane.h/.cpp` | Runtime loader and C++ wrapper of EasyTier's native data-plane ABI v3: control plane, TCP, UDP, asynchronous send, error text. No link-time dependency on the Rust library. | Yes, unchanged |
| `src/easytier_net.h/.cpp` | Instance lifecycle: builds the TOML config, starts the instance on a thread, waits for the virtual IP, reports status and peers. | Yes, after renaming three defaults |
| `src/online.h/.cpp` | The loopback bridge: keeps the guest's sockets as real host UDP sockets and forwards every datagram to an EasyTier socket in the virtual network. | Reference; rewrite the edges |
| `reference/vita3k/` | The Vita3K glue: `p2psocket.cpp`, and patches for `net/socket.h`, `net.cpp`, `net/CMakeLists.txt` and the root `CMakeLists.txt`. | Reference only |
| `setup/build-easytier-ffi.py` | Builds `easytier-ffi` from the pinned EasyTier commit, for desktop and Android. | Yes |
| `tests/` | A mock `easytier-ffi` and three host tests; no network needed. | Yes |
| `patches/0043-*.patch` | The complete integration as one patch, for reading the whole change at once. | Reference |
| `docs/EASYTIER.md` | Design, configuration and day-to-day operation. | — |
| `docs/DATA_PLANE_ABI.md` | Upstream specification of the ABI the wrapper calls. | — |

The code is GPL-2.0 (it comes from Vita3K). EasyTier itself is LGPL-3.0; the
library is loaded at run time through `dlopen`/`LoadLibrary`, so your program
does not link it. Check both licences against the project you are porting into.

---

## 2. Will it fit your game?

The integration needs three things from your side:

1. **A socket layer you can intercept.** The reference implementation hooks the
   emulator's P2P socket class. A game with its own socket wrapper, an
   `accept`/`recvfrom` shim, or a `sendto`/`recvfrom` pair you can reroute is
   enough.
2. **Host sockets.** The bridge keeps the guest's sockets as real UDP sockets
   on `127.0.0.<n>` and forwards datagrams between them and the overlay. You
   need to be able to create host UDP sockets and a thread.
3. **A way to tell the game its address.** The game must see the virtual IP
   (for example through `getsockname`, an interface-address query, or the
   system's "my IP" call).

Choose the integration level:

| Level | Use when | You write |
| --- | --- | --- |
| **A. FFI wrapper only** (`et_dataplane`) | Your game already has a socket abstraction you can route through a second socket | A send/recv loop between your sockets and `etdp::UdpSendTo/UdpRecvFrom` |
| **B. Wrapper + lifecycle** (`et_dataplane` + `easytier_net`) | You want EasyTier started, configured and monitored, but your own data path | The data path |
| **C. Full bridge** (add `online.cpp`) | The game expects real host sockets (epoll/select on their descriptors, receive timeouts, socket abort). This is what ss-delta does. | The glue at the edges: address conversion, bind/close, the address provider |

Level C is the most work and the safest behaviour: the game keeps its own
socket semantics, and the bridge is the only new part.

---

## 3. How it works

```text
Game (unchanged LAN / Ad Hoc code)
  └─ your socket layer
       └─ guest UDP sockets: 127.0.0.<player>:<port>      (real host sockets)
            └─ loopback bridge (online.cpp)
                 ├─ EasyTier data-plane UDP socket, bound to the same combined
                 │  port in the virtual network
                 ├─ EasyTier instance, no_tun = true, network = "<prefix>-<room code>"
                 └─ EasyTier rendezvous + NAT traversal / relay
```

**Why a loopback bridge instead of routing the game's sockets directly into
EasyTier?** Because the game's code depends on its sockets being real: it
selects on their descriptors, it uses receive timeouts, it aborts sockets. A
virtual socket that lives inside a library would break all three. The bridge
keeps the guest side real and moves only the datagrams.

**Frame format.** Each datagram between a guest socket and the bridge carries a
28-byte header in host byte order (both ends are on the same machine):

| Offset | Size | Field | Meaning |
| --- | --- | --- | --- |
| 0 | 4 | `magic` | `0x53444554` ("SDET") |
| 4 | 2 | `version` | 1 |
| 6 | 2 | `flags` | reserved |
| 8 | 4 | `dstIp` | destination virtual IP, host order |
| 12 | 2 | `dstPort` | destination port |
| 14 | 2 | `dstVport` | destination virtual port (the game's own port number) |
| 16 | 4 | `srcIp` | sender virtual IP |
| 20 | 2 | `srcPort` | sender port |
| 22 | 2 | `srcVport` | sender virtual port |
| 24 | 2 | `payloadLen` | bytes after the header |
| 26 | 2 | `reserved` | 0 |

**Port mapping.** The game's sockets use a *port* and a *virtual port* (the
PlayStation Vita's P2P sockets carry both). The bridge binds one overlay socket
per virtual port, on `port + vport`, and the frame carries the pair. If your
game has a single port number, pass 0 as the virtual port and the mapping
degenerates to one overlay socket per port.

**Addresses.** EasyTier's DHCP assigns every node an address from
`198.18.0.0/16` (RFC 2544 benchmark space). Every peer sees the same address
for a node, which matters when the game's protocol carries IP addresses in its
payloads.

**Broadcasts.** A datagram to `255.255.255.255` goes through EasyTier, whose
peer manager fans it out to every peer with an IPv4 route. The bridge also
sends a copy to each connected peer's virtual IP, as a fallback for stacks that
do not forward limited broadcasts.

---

## 4. Step by step

### 4.1 Build the FFI library

Desktop, from a source tree:

```sh
python setup/build-easytier-ffi.py --bin-dir build/bin
```

The script clones EasyTier at the pinned commit
(`dbd665d247bfdb50a5a31e9897c72dc0a3e44154`), runs
`cargo build -p easytier-ffi --release --features c-abi,ffi-dataplane`, and
copies the cdylib next to the game. You need Rust, a C/C++ toolchain, CMake
and `protoc`; on Android also `libclang`, for `kcp-sys`'s bindgen. The first
build takes 10–25 minutes.

Android:

```sh
python setup/build-easytier-ffi.py --android --bin-dir build/android/bin
```

See [Android](#6-android).

### 4.2 Add the sources to your build

The kit needs C++17 and, on POSIX, the dynamic loader:

```cmake
add_library(easytier STATIC
    src/et_dataplane.cpp
    src/easytier_net.cpp
    src/online.cpp          # level C only
)
target_include_directories(easytier PUBLIC src)
if(NOT WIN32)
    target_link_libraries(easytier PUBLIC ${CMAKE_DL_LIBS})
endif()
```

The sources include `<net/online/*.h>`; either keep that directory layout or
adjust the include paths. They also include `<util/log.h>` and
`<util/net_utils.h>`: point the include path at your own logging header, or copy
the stubs from `tests/stub/util/` for a first build.

### 4.3 Load the library at run time

`etdp::Load` takes an explicit path and a search folder; it tries the explicit
path, then `<searchDir>/<library>`, then the bare name. `easytier_net` passes
the executable's folder as `searchDir`, which finds the library next to the
game on Windows, Linux and macOS.

```cpp
etdp::Load(nullptr, exeDir);          // desktop
etdp::Load(nullptr, nullptr);         // Android: bare name, resolved from the APK
```

On Android the game is `lib<game>.so` inside the APK's native library folder, so
there is no folder "next to the executable". Ask for the library by its bare
name (`libeasytier_ffi.so`); the app's class-loader namespace resolves it from
the same APK. The Vita3K glue falls back to its own folder afterwards, so a
library copied by hand still loads.

### 4.4 Configuration

`easytier_net` builds the EasyTier TOML from `EasyTierSettings`:

```cpp
EasyTierSettings s;
s.instanceName = "my-game";              // the instance name, also passed to OpenSession
s.networkName  = "my-game-" + roomCode;  // upper-cased room code
s.networkSecret = roomCode;              // the code is the secret: pick an unguessable one
s.peers        = "tcp://public.easytier.cn:11010";  // rendezvous, comma separated
s.noTun        = true;                   // no TUN device, no root, no virtual card
s.dhcpCidr     = "198.18.0.0/16";        // automatic virtual IP
```

The generated config is:

```toml
instance_name = "my-game"
dhcp = "198.18.0.0/16"          # or ipv4 = "198.18.0.1/16" + dhcp = false
listeners = []                  # no listener: the rendezvous peer is the meeting point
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

Two rules that make rooms work: every player must use the same `peers` list, and
the room code must be normalised (upper case, trimmed) before it becomes the
network name, so two players who type the same code differently still meet.

### 4.5 Lifecycle

```cpp
EasyTierStartup(settings);            // returns false only for an immediate config error
EasyTierWaitReady(30000);             // blocks until the virtual IP is known
std::string vip = EasyTierGetVip();   // "198.18.0.1"
std::vector<uint32_t> peers = EasyTierGetPeerVips();
EasyTierShutdown();                   // closes the session, stops the instances, unloads
```

`EasyTierStartup` runs the whole sequence on its own thread: load the library,
parse the config, start the instance, wait for `virtual_ipv4` in the instance
info, open the data-plane session. Poll `EasyTierStatus()` for the UI; do not
restart the instance on a timeout, the wait is retryable.

### 4.6 The bridge (level C)

The reference bridge in `online.cpp` does four things:

1. **Creates one loopback socket** on `127.0.0.<n>` and tells the game the
   bridge's address. The game's sockets send their datagrams there.
2. **`bindUdp(port, vport, guestIp, guestPort)`** creates the overlay socket:
   `etdp::UdpBind(port + vport)` in the virtual network, then a thread that
   receives on it and writes a frame to the guest's socket.
3. **Send path**: a frame received from a guest socket is parsed, and its
   payload is sent with `etdp::UdpSendTo` to `(dstIp, dstPort + dstVport)`.
   Broadcasts are sent to `255.255.255.255` and, when `broadcastFanout` is on,
   once more to every connected peer's virtual IP.
4. **Peer table**: `peerPollLoop` asks the instance for its peers every second
   and keeps the fan-out list current.

The send path uses `UdpSendToAsync` in the packet loop so a dead peer cannot
stall the sender; the bytes are copied by the FFI before the call returns.

### 4.7 Telling the game its address

The game must see the virtual IP where it expects "my LAN address". In Vita3K
this is a hook in `net_utils`:

```cpp
net_utils::set_online_address_provider([](uint32_t &addr, uint32_t &broadcast) {
    if (!waitReady(15000))
        return false;
    addr = htonl(localVip());
    broadcast = htonl(0xFFFFFFFFu);
    return true;
});
```

Find the equivalent in your system: `getsockname` on the guest socket, an
interface-address query, or the system call the game uses to build its peer
table.

### 4.8 Shutdown order

Close the guest sockets first, then stop the bridge threads, then shut EasyTier
down. The game may still be polling its sockets while you tear the bridge down;
stopping EasyTier first makes those calls fail inside the FFI.

---

## 5. Behaviour you must design for

These come from the original integration and are baked into the wrapper's
comments; they are the ones that bite in play:

* **A successful connect does not mean the peer has a service.** Do an
  application-level handshake and drop the connection after 3–5 seconds without
  a reply.
* **A peer that exits is not announced.** Use heartbeats and timeouts; the
  virtual network keeps the address reserved.
* **Keep datagrams at or below 1200 bytes** to avoid fragmentation.
* **During the first seconds of an instance, operations can return
  `kInstanceStopped`.** Treat it as retryable, not as a failure.
* **`GetInstanceInfo` and `WaitInstanceReady` are synchronous RPCs.** Do not
  poll them at a high frequency; the bridge polls the peer list once a second.
* **One data-plane session per process.** A second `OpenSession` returns
  `kSessionBusy`.
* **The virtual IP is the identity.** Games that put IP addresses in their
  payloads (room lists, matching) rely on every peer seeing the same address.

---

## 6. Android

The FFI is cross-compiled with the NDK and travels inside the APK:

```sh
python setup/build-easytier-ffi.py --android --bin-dir build/android/bin
```

* **ABI**: `arm64-v8a` is the default; `--abi arm64-v8a,x86_64` adds the
  emulator's.
* **Page size**: the library is linked with `-Wl,-z,max-page-size=16384`, the
  alignment Android 15's 16 KiB pages require. Keep that flag if you build the
  crate by hand.
* **bindgen**: `kcp-sys` generates bindings at build time and hands bindgen the
  bare `aarch64-linux-android` triple, which the NDK's sysroot rejects since
  r26. The script sets `BINDGEN_EXTRA_CLANG_ARGS` with a versioned triple.
* **Packaging**: put the library in `jniLibs/<abi>/` so Gradle packs it next to
  `lib<game>.so`; on the device load it by its bare name (see 4.3).
* **NDK version**: the Vita3K C++ around the bridge needs NDK r27 or newer
  (`std::ranges::to`, `std::ranges::contains`); the FFI itself does not.

---

## 7. Testing

The kit ships a mock `easytier-ffi` that implements the data-plane ABI with an
in-process queue, and three host tests that need no network:

```sh
sh tests/build-and-run.sh
```

* `test_et_dataplane` — load, config, instance, session, UDP bind/send/receive
  against the mock.
* `test_easytier_net` — lifecycle, virtual IP and peer parsing.
* `test_online` — the bridge loop: a guest socket sends a frame, the bridge
  forwards it, the mock loops it back, the guest receives it.

For a real two-player test on one PC, start two copies of the game with
different `loopbackOctet` values (1 and 2) and the same room code; they meet
through the rendezvous node exactly as two machines would.

---

## 8. Troubleshooting

| Symptom | Cause | Fix |
| --- | --- | --- |
| `easytier_ffi not found` | The library is not in the search path | Put it next to the executable, or pass an explicit path to `etdp::Load`; on Android check `unzip -l app.apk \| grep easytier` |
| `no virtual IP: DHCP did not assign one` | The rendezvous node is unreachable, or the room code differs between players | Check `peers`, the firewall, and that every player uses the same code |
| No room appears | Broadcasts do not reach the peers | Check the room code and release on every machine; enable datagram tracing in your socket layer to see whether broadcasts leave the guest |
| High latency | EasyTier is relaying through the shared node | A direct path needs UDP hole punching; symmetric NAT on both sides falls back to the relay. A private rendezvous node closer to the players helps |
| Two players get the same virtual IP | A DHCP conflict | Pin `ipv4` on one machine to debug |
| `kInstanceStopped` at startup | The instance is still starting | Retry; treat it as transient for the first seconds |
| `kSessionBusy` | A second session was opened in the same process | Keep one session per process |

---

## 9. Porting checklist

1. Decide the integration level (A, B or C).
2. Build the FFI for your platforms; on Android check the 16 KiB alignment and
   the `jniLibs` layout.
3. Add `et_dataplane` (+ `easytier_net`) to your build; supply or stub
   `util/log.h` and `util/net_utils.h`.
4. Rename the three defaults: `EasyTierSettings::instanceName`,
   `Settings::instanceName`, and the `"ss-delta-"` network-name prefix.
5. Map your game's config to `EasyTierSettings`: room code, rendezvous peers,
   optional static IP.
6. Implement the data path: either a send/recv loop over `etdp::Udp*`, or the
   loopback bridge (level C).
7. Give the game its virtual address through whatever call it uses for "my IP".
8. Check datagram size, heartbeats and timeouts in the game's protocol.
9. Run the three host tests, then a two-instance test on one PC.
10. Keep the shutdown order: guest sockets, bridge, EasyTier.
