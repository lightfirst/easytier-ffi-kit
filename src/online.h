// Vita3K emulator project
// Copyright (C) 2026 Vita3K team
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.

//
// Online Ad Hoc Play over EasyTier (no TUN).
//
// The guest's P2P sockets stay real host UDP sockets, bound on 127.0.0.<player>,
// because Epoll::wait selects on their host descriptors and the game's receive
// timeouts and socket aborts depend on real sockets. A loopback bridge forwards
// each datagram between such a socket and an EasyTier data-plane UDP socket bound
// to the same port in the virtual network. The frame header carries the guest's
// destination (VIP + port + vport) in one direction and the sender's address in
// the other. EasyTier carries the vport in its own UDP header, so one WAN socket
// per virtual port is enough for NAT traversal.
//

#pragma once

#include <cstdint>
#include <string>

namespace net::online {

struct Settings {
    bool enabled = false;

    // A code shared by the players, e.g. "ABCD-1234". It becomes the EasyTier
    // network name and secret. The host picks it and tells the others.
    std::string roomCode;

    // EasyTier rendezvous peers. Default: EasyTier's public shared node.
    std::string peers = "tcp://public.easytier.cn:11010";

    // Optional static virtual IP, e.g. "198.18.0.1/16". Empty = automatic.
    std::string ipv4;

    std::string searchDir; // the executable's folder: finds easytier_ffi next to it
    std::string dllPath; // optional explicit path to easytier_ffi
    std::string instanceName = "ss-delta";

    // The loopback address the guest sockets bind to: 127.0.0.<loopbackOctet>.
    // One copy per player on one PC gets a different octet, as in local mode.
    int loopbackOctet = 1;

    // Also send a broadcast to each connected peer. EasyTier itself forwards
    // 255.255.255.255 to every peer; this is a fallback for stacks that do not.
    bool broadcastFanout = true;

    int startupTimeoutMs = 30000;
};

// Loopback frame between a guest P2P socket and the bridge. Host byte order on
// both sides (same machine). 28 bytes, followed by payload_len bytes.
struct FrameHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t flags;
    uint32_t dstIp;
    uint16_t dstPort;
    uint16_t dstVport;
    uint32_t srcIp;
    uint16_t srcPort;
    uint16_t srcVport;
    uint16_t payloadLen;
    uint16_t reserved;
};
static_assert(sizeof(FrameHeader) == 28, "FrameHeader must be 28 bytes");

constexpr uint32_t FRAME_MAGIC = 0x53444554; // "SDET"
constexpr uint16_t FRAME_VERSION = 1;

// Starts the bridge and EasyTier on background threads. Returns false for an
// immediate configuration error (empty room code). enabled() is true as soon as
// start() succeeds, even while EasyTier is still connecting.
bool start(const Settings &settings);
void stop();

bool enabled();
bool ready();
bool failed();
std::string status();

// Host order. broadcastAddr() is 255.255.255.255. loopbackAddr() is 127.0.0.N
// in network byte order (for sockaddr_in).
uint32_t localVip();
uint32_t broadcastAddr();
uint32_t loopbackAddr();
bool bridgeEndpoint(uint32_t *ip /* network order */, uint16_t *port /* host order */);

// Creates the EasyTier UDP socket for a guest socket bound to
// 127.0.0.N:guestPort, listening on (port + vport) in the virtual network.
// Returns the overlay socket handle, or 0 on failure. Waits for EasyTier to be
// ready (up to 15 s).
uint64_t bindUdp(uint16_t port, uint16_t vport, uint32_t guestIp, uint16_t guestPort);
void closeUdp(uint64_t handle);

// Builds a frame for a datagram the guest sends to (dstIp, dstPort, dstVport).
// Returns the frame length, or 0 when it does not fit.
uint32_t buildFrame(void *out, uint32_t cap, uint32_t dstIp, uint16_t dstPort, uint16_t dstVport,
    const void *payload, uint32_t payloadLen);

// Parses a frame received on the loopback bridge and copies its payload to buf.
// Returns the number of payload bytes copied (0 for an empty datagram), or -1 for an invalid frame.
int recvToGuest(const void *frame, uint32_t frameLen, void *buf, uint32_t cap,
    uint32_t *srcIp, uint16_t *srcPort, uint16_t *srcVport);

} // namespace net::online
