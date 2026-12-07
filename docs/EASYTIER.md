# EasyTier online play: design, configuration and operation

This document is the user-facing side of the kit: what the integration needs,
what the settings mean, how a session runs, and what to do when it does not.
The integration side — how to wire the bridge into a game — is
[PORTING.md](PORTING.md).

## Contents

1. [Requirements](#1-requirements)
2. [How a session runs](#2-how-a-session-runs)
3. [Configuration](#3-configuration)
4. [Playing](#4-playing)
5. [Troubleshooting](#5-troubleshooting)
6. [Limitations](#6-limitations)

---

## 1. Requirements

* **The same build on every player's machine.** The game's own protocol usually
  checks versions; the virtual network does not fix a mismatched game.
* **The EasyTier FFI library next to the game**
  (`easytier_ffi.dll` on Windows, `libeasytier_ffi.so` on Linux and Android,
  `libeasytier_ffi.dylib` on macOS). It is loaded at run time; the game does not
  link it. On Android it travels inside the APK.
* **A reachable rendezvous node.** The default is EasyTier's public shared node,
  `tcp://public.easytier.cn:11010`. A private node works too and is usually
  faster for a group in one region.
* **A room code shared by the players.** The host picks one and tells the
  others. It becomes the virtual network's name and secret, so it should be
  unguessable (`K7Q2-M4X9-P8L3`, not `1234`).

## 2. How a session runs

```text
start        load the library, parse the config, start the instance
             (no_tun = true, network_name = "<prefix>-<room code>")
             |
connect      the instance joins the rendezvous node, then every other node
             |
address      EasyTier's DHCP gives this node a virtual IP (198.18.0.0/16)
             |
data plane   the game's datagrams are forwarded between its own sockets and
             the overlay (one overlay UDP socket per virtual port)
             |
play         the game's LAN / Ad Hoc code runs unchanged on top
```

The first connection takes a few seconds: the rendezvous connection, then NAT
traversal to each peer. If both players sit behind symmetric NAT, EasyTier
relays through the shared node and the latency is higher, but play continues.

Logs to look for (the exact wording is the game's):

```text
Online: EasyTier starting for room ABCD-1234 (network ss-delta-ABCD-1234), bridge 127.0.0.1:54321
Online: EasyTier ready, VIP 198.18.0.1/16
Online: UDP 36991 <-> loopback 127.0.0.1:36991 (VIP 198.18.0.1:36991)
```

## 3. Configuration

The reference implementation reads four settings. Map them to your game's own
config file or settings screen.

| Setting | Meaning | Default |
| --- | --- | --- |
| `network` | `online` selects the EasyTier path; the other values are the game's LAN and local modes | platform dependent |
| `room_code` | Shared by all players; upper-cased and used as the network name suffix and the secret | none — online mode does not start without it |
| `easytier_peers` | Rendezvous nodes, separated by commas, semicolons or spaces; every player must use the same list | `tcp://public.easytier.cn:11010` |
| `easytier_ipv4` | Pins this node's virtual IP (`198.18.0.1/16`). Leave empty for DHCP | empty |

The library is found next to the executable (`searchDir`), or through an
explicit path if you pass one to `etdp::Load(dllPath, searchDir)` — expose that
as a setting only if your players need it.

An example in the ss-delta format:

```ini
[multiplayer]
network = online
room_code = K7Q2-M4X9-P8L3
easytier_peers = tcp://public.easytier.cn:11010
; easytier_ipv4 = 198.18.0.1/16   ; leave empty for automatic assignment
```

Restart the game after changing the room code or the rendezvous list: the
network is joined once, at start.

**Private rendezvous node.** Run `easytier-core --network-name <name>
--network-secret <secret>` on a host every player can reach (it does not need a
public IP of its own for the players, but it must be reachable), and put its
`tcp://host:11010` or `udp://host:11010` in `easytier_peers`.

## 4. Playing

1. Every player starts the game with the same room code and rendezvous list.
2. The host creates the room in the game's own multiplayer menu.
3. The others search for it and join.

Nothing else is required: no VPN, no virtual network card, no port forwarding.
The game's LAN / Ad Hoc code is unchanged; the overlay sits under its sockets.

## 5. Troubleshooting

**The library is not found.** Put it next to the executable (or inside the APK
on Android), or pass its full path to `etdp::Load`. On Linux, `ldd
libeasytier_ffi.so` shows a missing runtime library. On Android, `adb logcat`
shows the linker's reason when the library is in the APK but fails to load.

**No virtual IP.** The rendezvous node is not reachable, or the players use
different room codes. Check `easytier_peers`, the firewall, and the code.

**No room appears.** Check that every player uses the same room code and the
same build, that the host created the room, and that the rendezvous node is
reachable. If the game's socket layer has datagram tracing, enable it to see
whether the broadcasts leave the guest.

**High latency.** EasyTier is relaying. A direct path needs UDP hole punching;
symmetric NAT on both sides falls back to the shared node. A private rendezvous
node closer to the players helps.

**Two players get the same virtual IP.** EasyTier's DHCP normally resolves the
conflict. If it persists, pin `easytier_ipv4` on one machine while debugging.

**A player who leaves is still listed.** The virtual network does not announce
departures. The game's own timeouts remove the peer; if it does not have one,
add a heartbeat.

## 6. Limitations

* **UDP only in the reference bridge.** The FFI wrapper also has TCP
  (`TcpListen`, `TcpConnect`, `TcpRead`, `TcpWriteAll`), but the bridge forwards
  datagrams. A game that needs stream sockets needs a loopback TCP proxy over
  the same data plane.
* **One session per process.** A process opens one data-plane session; a second
  open returns `kSessionBusy`.
* **Desktop and Android.** The library is built per platform; iOS is not
  supported by the reference integration.
* **One room per code.** A code maps to one virtual network; two groups sharing
  a code are in the same network.
* **No TUN, no root.** `no_tun = true` is what makes this work without
  administrator rights and without a virtual network card; it is also why the
  game's sockets must be bridged instead of replaced.
