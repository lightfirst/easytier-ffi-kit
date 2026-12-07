# Online Ad Hoc Play with EasyTier (no VPN)

`network = online` carries Soul Sacrifice Delta's Ad Hoc Play over
[EasyTier](https://github.com/EasyTier/EasyTier), so players on different
networks can play together without installing a VPN and without creating a
virtual network card. The game's own Ad Hoc Play (Librom → Network → Ad Hoc
Play) is unchanged; the overlay sits under Vita3K's P2P sockets.

This is the first stage of [11-online](11-online.md): the P2P overlay under Ad
Hoc Play. It does not restore the game's **Play Online** menu (NP Matching2).

## Requirements

* The same ss-delta release on every player's machine, and the same game
  region/compatibility group as for LAN play.
* The EasyTier FFI library next to the game:
  * Windows: `easytier_ffi.dll`
  * Linux: `libeasytier_ffi.so`
  * macOS: `libeasytier_ffi.dylib`
  * Android: `libeasytier_ffi.so`, inside the APK beside `libss-delta.so`
    ([Android](#3-android))
* A reachable EasyTier rendezvous node. The default is EasyTier's public
  shared node, `tcp://public.easytier.cn:11010`. A private node works too.
* A room code shared by the players. The host picks one and tells the others.

The library is not shipped with ss-delta. Build it once with
`tools/build-easytier-ffi.py` (see [Building](#building)), from an unpacked
release package with its `setup/` script ([1b](#1b-build-the-ffi-library-from-a-release-package)),
or download an EasyTier release and copy the FFI library from it.

## How it works

```text
Game (eboot + adhoc_matching.suprx)
  └─ SceNet / P2PSocket + Epoll + SceNetCtl (adhoc peer table)
       └─ network = online
            ├─ guest UDP sockets: 127.0.0.<player>:<3658 + vport>   (real host sockets)
            └─ loopback bridge (vita3k/net/online/)
                 ├─ EasyTier data-plane UDP socket, bound to 3658 + vport in the overlay
                 ├─ EasyTier instance, no_tun = true, network_name = "ss-delta-<room code>"
                 └─ EasyTier rendezvous + NAT traversal / relay
```

The guest's P2P sockets stay real host UDP sockets, bound on
`127.0.0.<player>`, because `Epoll::wait` selects on their host descriptors and
the game's receive timeouts and `sceNetSocketAbort` depend on real sockets. A
loopback thread forwards each datagram between such a socket and an EasyTier
data-plane UDP socket bound to the same combined port (`3658 + vport`) in the
virtual network. A 28-byte frame header carries the destination (virtual IP,
port, vport) in one direction and the sender's address in the other. EasyTier
carries the vport in its own UDP header, so every virtual port maps to one
overlay UDP socket and NAT traversal sees one mapping per port.

EasyTier assigns each node a virtual IP from `198.18.0.0/16` (RFC 2544
benchmark space) by DHCP. Every peer sees the same address for a node, which
matters because `adhoc_matching` carries IPv4 addresses in its payloads and
`SceNetCtlAdhocGetInAddr` reports the address to the game.

A broadcast to `255.255.255.255` is sent through EasyTier, whose peer manager
fans it out to every peer with an IPv4 route. The bridge also sends a copy to
each connected peer's VIP, as the LAN path does; this covers stacks that do
not forward limited broadcasts. `SceNetCtl`'s peer table is built from those
broadcasts, so the game's room search and `adhoc_matching` work as on a LAN.

## Building

### 1. Build the FFI library

From the ss-delta repository:

```sh
python tools/build-easytier-ffi.py --bin-dir build/vita3k/bin/RelWithDebInfo
```

The script clones EasyTier at the commit the integration was written against,
runs `cargo build -p easytier-ffi --release --features c-abi,ffi-dataplane`,
and copies the cdylib next to the game. Requirements: Rust (`cargo`), a C/C++
toolchain, CMake, and on Windows the MSVC build tools used for Vita3K.

If EasyTier's default features fail to build on your machine, install the
missing system packages (commonly `libclang`/`clang` for bindgen, `perl` for
OpenSSL, `cmake`) and retry. The resulting library is self-contained apart
from the platform runtime.

### 1b. Build the FFI library from a release package

The GitHub releases (`ss-delta-v*-windows.zip`, `ss-delta-v*-linux.tar.gz`) do
not carry `tools/` or `third_party/`; their rebuild scripts live in the
`setup/` folder, which ships the release's own Python (`setup/python`) and the
compiler that builds the game's modules on the player's machine (zig, in
`setup/toolchain`). Copy the three files from this package's `setup/` folder
(`build-easytier-ffi.py`, `build-easytier-ffi.bat`, `build-easytier-ffi.sh`)
into the release's `setup/` folder and run the launcher:

```bat
setup\build-easytier-ffi.bat        :: Windows
sh setup/build-easytier-ffi.sh      :: Linux (Steam Deck: desktop mode first)
```

The script drives the build with the release's own files: the shipped zig acts
as the C compiler and linker (`zig cc`, the same way the release's toolchain.py
builds `ssd_aot_*` modules - Windows as `x86_64-pc-windows-gnu`, Linux against
the release's glibc 2.30 baseline), and the shipped Python runs the script
itself, so neither Visual Studio nor a system Python is needed. The EasyTier
sources and every git dependency of the pinned tree (kcp-sys, rust-tun,
service-manager-rs, thunk-rs, tokio-websockets, plus windivert-rust with its
WinDivert submodule on Windows) come from pinned codeload tarballs laid out as
cargo `[source]` directory replacements - no git - and a pinned protoc is
downloaded the same way (EasyTier generates its protobuf types with it, and its
own Windows build downloads it too). The cdylib lands next to
`ss-delta.exe` / `ss-delta.x86_64`.

Only two things must be installed: Rust (rustup - the EasyTier tree pins
channel 1.95, which the script installs) and libclang for kcp-sys's bindgen
(Debian/Ubuntu: `sudo apt install libclang-dev`; Windows: LLVM from
https://github.com/llvm/llvm-project/releases or `winget install LLVM.LLVM`,
then put its `bin` folder on `PATH` or set `LIBCLANG_PATH`). The first run
downloads about 40 MB of sources and then compiles for 10-25 minutes; a rebuild
reuses everything under `build/` (`--skip-fetch` for cache only). Note that the
official vita-recomps release carries no EasyTier support in its game
executable - this path makes sense for a host built with the patches in this
package, or a fork that merged them.

### 2. Build ss-delta

Build as usual (`docs/BUILDING.md`). To have CMake copy a prebuilt library,
point `EASYTIER_FFI_DIR` at the folder with `easytier_ffi.dll` /
`libeasytier_ffi.so` / `libeasytier_ffi.dylib`:

```sh
cmake -S third_party/vita3k -B build/vita3k -DEASYTIER_FFI_DIR=build/easytier ...
```

The game loads the library at run time with `LoadLibrary`/`dlopen`; there is no
link-time dependency. If the library is missing, online mode logs an error and
the game's Ad Hoc bind fails cleanly; LAN and local modes are unaffected.

### 3. Android

Android has no folder next to an executable: the game is `libss-delta.so`
inside the APK's native library folder, so the FFI has to be in the same APK.
The shortest path is the build script, which runs the steps below this list —
the FFI, the game's library and the APK — exactly as the release workflow
does:

```sh
tools/build-android-apk.sh --debug
```

It needs `cmake`, `ninja`, a JDK, Python, `protoc`, Rust, and the SDK and NDK
through `ANDROID_HOME` and `NDK_HOME`; `--help` shows the details. The NDK must
be r27 or newer — the fork's C++ uses `std::ranges::to` and
`std::ranges::contains`, which NDK r26's libc++ does not ship, so an r26 build
stops in `vita3k/util/src/string_utils.cpp`. The fork and upstream build Android
with NDK 29.0.14206865 (`sdkmanager --sdk_root="$ANDROID_HOME"
"ndk;29.0.14206865"`). The script derives the NDK's clang wrappers for the Rust
side itself (API 28, the APK's minSdk) and overrides ones left over from an
older NDK with a note; when `NDK_HOME` still names an old NDK while a newer one
sits in `$ANDROID_HOME/ndk`, it switches by itself. Without the script, the
steps are:

Cross-compile the FFI with the NDK:

```sh
python tools/build-easytier-ffi.py --android --bin-dir build/android/bin
```

`--android` builds `easytier-ffi` for `arm64-v8a` (the ss-delta APK's ABI;
`--abi arm64-v8a,x86_64` adds the emulator's) with the NDK it finds in
`ANDROID_NDK_HOME`, `ANDROID_NDK_ROOT`, `NDK_HOME` or `ANDROID_HOME/ndk/`, and
writes `build/easytier-android/<abi>/libeasytier_ffi.so`. It needs the Rust
Android targets (the script runs `rustup target add`), `libclang` (kcp-sys
generates its bindings with bindgen at build time) and `protoc`, which
EasyTier's build uses for its protobuf types. The script drives plain cargo,
not cargo-ndk: it derives the NDK's clang wrappers (API 28, the APK's minSdk)
and overrides stale ones from another NDK with a note, and it sets
`BINDGEN_EXTRA_CLANG_ARGS` with a versioned android triple — kcp-sys hands
bindgen the bare `aarch64-linux-android`, which the NDK's sysroot rejects since
r26 (`sys/cdefs.h`: "Unversioned target triples are not supported!"). The
library is linked with `-Wl,-z,max-page-size=16384`, the alignment Android 15's
16 KiB pages require.

Packaging it is the build's job: pass the output folder to CMake, and
`add_game` copies the library into `bin/` beside `libss-delta.so`, which the
APK's Gradle project takes as its jniLibs folder
([09-android](09-android.md)):

```sh
cmake -S third_party/vita3k -B build/android \
    -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake \
    -DANDROID_ABI=arm64-v8a -DVITA3K_GAMES_ONLY=ON \
    -DEASYTIER_FFI_DIR=build/easytier-android
```

A per-ABI folder (`<dir>/arm64-v8a/libeasytier_ffi.so`) is accepted, and it
wins over a library in `EASYTIER_FFI_DIR` itself. If you assemble the jniLibs
folder by hand, `--jni-libs <dir>` copies the library into `<dir>/<abi>/` in
the layout Gradle expects.

On the device the game asks for the library by its bare name, which the
app's namespace resolves to the APK's native library folder (extracted by
`useLegacyPackaging`), and then falls back to its own folder, so no path
has to be configured. On Android the settings are the same as on a PC: the
Multiplayer page of the settings menu, or `ss-delta.ini` in the app's files
folder (`Android/data/io.github.vitarecomps.ssdelta/files/`).

## Configuring

In `ss-delta.ini` (or the Multiplayer page of the settings menu):

```ini
[multiplayer]
network = online
room_code = ABCD-1234
easytier_peers = tcp://public.easytier.cn:11010
; easytier_ipv4 = 198.18.0.1/16   ; leave empty for automatic assignment
```

* `network = online` selects the EasyTier path. On Windows the default is
  `local`; on Linux, macOS and Android it is `lan`, so select `online`
  explicitly.
* `room_code` is shared by all players. Case does not matter; it is
  normalized to upper case. It becomes the EasyTier network name
  (`ss-delta-<code>`) and secret, so pick something unguessable, like
  `K7Q2-M4X9-P8L3`. The host tells the others the code. Without a code online
  mode does not start.
* `easytier_peers` is the rendezvous list, separated by commas or semicolons.
  Every player must use the same list. The default is EasyTier's public shared
  node. A private node is `easytier-core --network-name <name>
  --network-secret <secret>` (it does not need an IPv4 address); put its
  `tcp://host:11010` or `udp://host:11010` here.
* `easytier_ipv4` pins this node's virtual IP. Leave it empty (recommended) so
  EasyTier's DHCP picks a free address. Use a fixed one only to debug a DHCP
  conflict.

Restart the game after changing the room code or the rendezvous list.

## Playing

1. Every player starts ss-delta with the same room code and rendezvous list.
2. The host opens Librom → Network → Ad Hoc Play → **Create Room**.
3. The others use **Search for Room** and pick it.

The first connection can take a few seconds while EasyTier connects to the
rendezvous node and punches NAT. If both players are behind symmetric NAT,
EasyTier relays through the shared node; the game still works but latency is
higher. Check the log (`ss-delta/vita3k.log`, or `ss-delta/player<N>/` for
players 2-4) for:

```text
Online: EasyTier starting for room ABCD-1234 (network ss-delta-ABCD-1234), bridge 127.0.0.1:54321
Online: EasyTier ready, VIP 198.18.0.1/16
Online: UDP 36991 <-> loopback 127.0.0.1:36991 (VIP 198.18.0.1:36991)
Ad Hoc Play: online (EasyTier), VIP 198.18.0.1, broadcasts to 255.255.255.255
```

`VITA3K_NET_TRACE=1` adds every P2P datagram to the log, as for LAN play.

## Troubleshooting

* **`easytier_ffi not found`**: the library is not next to the executable. Build
  it with `tools/build-easytier-ffi.py` or copy it into the game's folder. On
  Linux, `ldd libeasytier_ffi.so` shows a missing runtime library.
* **`no virtual IP: DHCP did not assign one`**: the rendezvous node is not
  reachable, or the room code differs between players. Check
  `easytier_peers`, the firewall, and the code. Every player must use the same
  rendezvous list.
* **No room shows up**: check that all players use the same room code and game
  release, that the host created the room, and that the rendezvous node is
  reachable. `VITA3K_NET_TRACE=1` shows whether broadcasts leave the guest.
* **High latency**: EasyTier may be relaying. A direct P2P path needs UDP
  hole punching; symmetric NAT on both sides falls back to the shared node. A
  private rendezvous node closer to the players helps.
* **Two players get the same VIP**: EasyTier's DHCP normally resolves the
  conflict. If it persists, pin `easytier_ipv4` on one machine.
* **The game hangs when leaving Ad Hoc Play**: the online path uses the same
  socket abort and close code as LAN. `NetState::deinit` stops the bridge after
  closing the guest sockets.
* **Android: `easytier_ffi not found`, or `load libeasytier_ffi.so failed`**:
  the library is not in the APK. Build it with `--android`, pass the folder as
  `EASYTIER_FFI_DIR`, rebuild the game and the APK, then check with
  `unzip -l app.apk | grep easytier` that `lib/arm64-v8a/libeasytier_ffi.so`
  is inside. An APK that carries it but still fails has a broken dependency:
  `adb logcat` shows the linker's reason.
* **Android: the room search stays empty**: the app's network permission must
  be granted (it is in the manifest), and both players must be on networks that
  let UDP through. Mobile carriers put phones behind symmetric NAT, so EasyTier
  relays through the shared node: expect a higher ping than on Wi-Fi.

## Limitations

* **UDP only.** `SCE_NET_SOCK_DGRAM_P2P` is bridged. `SCE_NET_SOCK_STREAM_P2P`
  reports `SCE_NET_ERROR_EOPNOTSUPP`; ss-delta's 0.6.1 Ad Hoc tests used only
  datagram P2P sockets. If a future game mode needs stream P2P, add a loopback
  TCP proxy over EasyTier's TCP data plane.
* **Desktop and Android.** The FFI is built per platform; on Android it is
  cross-compiled with the NDK and travels inside the APK
  ([Android](#3-android)). iOS is not supported. A build without the library
  keeps the `online` choice, and online mode then logs an error at start.
* **One room per code.** A code maps to one EasyTier network. Players with
  different codes cannot see each other. There is no public lobby.
* **Relay latency.** EasyTier falls back to the rendezvous node when NAT
  traversal fails. The game's 100 ms RTT playability gate still applies.

## Security and privacy

The room code is the EasyTier network secret. Anyone who knows it can join the
virtual network and send Ad Hoc packets; EasyTier encrypts and authenticates
the overlay with it. Pick a random code and share it over a private channel.
The loopback frame is local to the machine and carries no authentication; a
local process could inject packets, as it could on a LAN.

## Licence

EasyTier is LGPL-3.0. ss-delta's Vita3K fork is GPL-2.0-or-later. The FFI is
loaded dynamically at run time, and the EasyTier source is built separately
from its own repository; keep EasyTier's licence and attribution notices with
any distributed binary, and provide the EasyTier source (or a written offer)
as the LGPL requires. The integration code in `vita3k/net/online/` is
GPL-2.0-or-later, like the rest of the fork.

## Host tests

The wrapper and bridge have host unit tests that run against a mock FFI, without
EasyTier or a Vita3K build:

```sh
cd third_party/vita3k
g++ -std=c++23 -fPIC -shared -I vita3k/net/include \
    vita3k/net/online/test/mock_easytier_ffi.cpp -o /tmp/mock_easytier_ffi.so -pthread
g++ -std=c++23 -I vita3k/net/include -I vita3k/net/online/test/stub \
    vita3k/net/src/online/et_dataplane.cpp vita3k/net/src/online/easytier_net.cpp \
    vita3k/net/src/online/online.cpp vita3k/net/online/test/test_online.cpp \
    -o /tmp/test_online -ldl -pthread
cd /tmp && ./test_online
```

The tests cover the FFI completion loop, VIP/peer parsing, the loopback frame,
and a guest → bridge → overlay → bridge → guest datagram. A real two-player
test needs two machines (or two copies on one PC with `--player 1` and
`--player 2`) and the same room code.
