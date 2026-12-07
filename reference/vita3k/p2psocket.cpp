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

#include <net/socket.h>
#include <net/online/online.h>
#include <util/log.h>
#include <util/net_utils.h>

#include <bit>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
// mstcpip.h's SIO_UDP_CONNRESET (that header clashes with net/types.h)
constexpr DWORD SIO_UDP_CONNRESET_ = 0x9800000C; // _WSAIOW(IOC_VENDOR, 12)
#endif

static SceNetSockaddr convertP2PToPosix(const SceNetSockaddr *addr) {
    if (!addr) {
        return SceNetSockaddr{};
    }
    SceNetSockaddrIn result = *reinterpret_cast<const SceNetSockaddrIn *>(addr);
    // Convert ports from network to host order
    const uint16_t port = ntohs(result.sin_port);
    const uint16_t vport = ntohs(result.sin_vport);

    // Combine the two ports in host order, then convert back to network order
    result.sin_port = htons(port + vport);
    result.sin_vport = 0; // Clear virtual port since it's not used in Posix
    return std::bit_cast<SceNetSockaddr>(result);
}

static SceNetSockaddr convertPosixToP2P(const SceNetSockaddr *addr) {
    if (!addr) {
        return SceNetSockaddr{};
    }
    SceNetSockaddrIn result = *reinterpret_cast<const SceNetSockaddrIn *>(addr);
    // Attempt to recover original port and virtual port if port was previously combined
    const uint16_t port = ntohs(result.sin_port);
    if (port > SCE_NET_ADHOC_PORT) {
        const uint16_t vport = port - SCE_NET_ADHOC_PORT;
        result.sin_port = htons(SCE_NET_ADHOC_PORT);
        result.sin_vport = htons(vport);
    } else {
        result.sin_port = htons(port);
        result.sin_vport = 0;
    }
    return std::bit_cast<SceNetSockaddr>(result);
}

static int p2pSocketTypeToPosixSocketType(int type) {
    int hostSockType;
    switch (type) {
    case SCE_NET_SOCK_DGRAM_P2P:
        hostSockType = SOCK_DGRAM;
        break;
    case SCE_NET_SOCK_STREAM_P2P:
        hostSockType = SOCK_STREAM;
        break;
    default:
        hostSockType = -1;
    }
    return hostSockType;
}

P2PSocket::P2PSocket(int domain, int type, int protocol)
    : PosixSocket(domain, p2pSocketTypeToPosixSocketType(type), protocol) {
    sce_type = type;
#ifdef _WIN32
    // ss-delta: a datagram to a port nobody listens on (a peer that left, or a local copy that
    // is not running) makes Windows fail the socket's next receive with WSAECONNRESET; a Vita
    // ignores it
    if (type == SCE_NET_SOCK_DGRAM_P2P) {
        BOOL report = FALSE;
        DWORD returned = 0;
        WSAIoctl(sock, SIO_UDP_CONNRESET_, &report, sizeof(report), nullptr, 0, &returned, nullptr, nullptr);
    }
#endif
}

P2PSocket::~P2PSocket() {
    // The owner normally calls close(); this covers a socket that is dropped
    // without one, so the EasyTier overlay socket does not leak.
    if (online_udp)
        net::online::closeUdp(online_udp);
}

int P2PSocket::close() {
    if (online_udp) {
        net::online::closeUdp(online_udp);
        online_udp = 0;
    }
    return PosixSocket::close();
}

SocketPtr P2PSocket::accept(SceNetSockaddr *addr, unsigned int *addrlen, int &err) {
    if (net::online::enabled() && sce_type == SCE_NET_SOCK_STREAM_P2P) {
        LOG_ERROR("Online mode does not support SOCK_STREAM_P2P accept");
        err = SCE_NET_ERROR_EOPNOTSUPP;
        return nullptr;
    }
    const auto res = std::dynamic_pointer_cast<PosixSocket>(PosixSocket::accept(addr, addrlen, err));
    if (!res)
        return nullptr;

    *addr = convertPosixToP2P(addr);
    return std::make_shared<P2PSocket>(res->sock, res->sce_type);
}

int P2PSocket::connect(const SceNetSockaddr *addr, unsigned int addrlen) {
    if (net::online::enabled() && !net::online::failed()) {
        // Only datagram P2P is bridged. Ad Hoc Play's sockets were all type 6
        // (SCE_NET_SOCK_DGRAM_P2P) in ss-delta's 0.6.1 tests; stream P2P keeps
        // the host behaviour and reports unsupported here.
        if (sce_type != SCE_NET_SOCK_DGRAM_P2P)
            return SCE_NET_ERROR_EOPNOTSUPP;
        if (!addr || addrlen < sizeof(SceNetSockaddrIn))
            return SCE_NET_ERROR_EINVAL;
        const auto &in = *reinterpret_cast<const SceNetSockaddrIn *>(addr);
        online_peer_ip = ntohl(in.sin_addr.s_addr);
        online_peer_port = ntohs(in.sin_port);
        online_peer_vport = ntohs(in.sin_vport);
        online_connected = true;
        return 0;
    }
    const auto p2p_addr = convertP2PToPosix(addr);
    return PosixSocket::connect(&p2p_addr, addrlen);
}

// VITA3K_NET_TRACE=1: every P2P datagram sent or received, and every failed send (Ad Hoc Play
// debugging across machines, where a packet capture needs root); also socket aborts, closes and
// epoll waits (posixsocket.cpp, epoll.cpp)
bool net_trace_enabled() {
    static const bool on = [] {
        const char *env = std::getenv("VITA3K_NET_TRACE");
        return env && env[0] == '1';
    }();
    return on;
}

static std::string addr_str(const SceNetSockaddr &addr) {
    const auto &in = reinterpret_cast<const SceNetSockaddrIn &>(addr);
    const auto a = reinterpret_cast<const uint8_t *>(&in.sin_addr.s_addr);
    return fmt::format("{}.{}.{}.{}:{}", a[0], a[1], a[2], a[3], ntohs(in.sin_port));
}

int P2PSocket::recv_packet(void *buf, unsigned int len, int flags, SceNetSockaddr *from, unsigned int *fromlen) {
    if (online_udp) {
        if (sce_type != SCE_NET_SOCK_DGRAM_P2P)
            return SCE_NET_ERROR_EOPNOTSUPP;
        thread_local std::vector<uint8_t> frame(sizeof(net::online::FrameHeader) + 2048);
        SceNetSockaddrIn fromIn{};
        unsigned int fromLen = sizeof(fromIn);
        const int res = PosixSocket::recv_packet(frame.data(), (unsigned int)frame.size(), flags,
            reinterpret_cast<SceNetSockaddr *>(&fromIn), &fromLen);
        if (res <= 0)
            return res;
        uint32_t srcIp = 0;
        uint16_t srcPort = 0;
        uint16_t srcVport = 0;
        const int payload = net::online::recvToGuest(frame.data(), (uint32_t)res, buf, len,
            &srcIp, &srcPort, &srcVport);
        if (payload < 0)
            return SCE_NET_ERROR_EINVAL;
        if (from) {
            auto *out = reinterpret_cast<SceNetSockaddrIn *>(from);
            std::memset(out, 0, sizeof(*out));
            out->sin_len = sizeof(*out);
            out->sin_family = AF_INET;
            out->sin_addr.s_addr = htonl(srcIp);
            out->sin_port = htons(srcPort);
            out->sin_vport = htons(srcVport);
            if (fromlen)
                *fromlen = sizeof(*out);
        }
        if (net_trace_enabled())
            LOG_INFO("P2P recv socket {}: {} bytes from {}.{}.{}.{}:{} vport {} (online)",
                static_cast<int64_t>(sock), payload, (srcIp >> 24) & 255, (srcIp >> 16) & 255,
                (srcIp >> 8) & 255, srcIp & 255, srcPort, srcVport);
        return payload;
    }
    const auto res = PosixSocket::recv_packet(buf, len, flags, from, fromlen);
    if (net_trace_enabled() && res > 0 && from)
        LOG_INFO("P2P recv socket {}: {} bytes from {} (host port)", static_cast<int64_t>(sock), res, addr_str(*from));
    // ss-delta, lan mode: whoever sent this also gets this copy's broadcasts from now on (net_utils::lan_peers)
    if (res > 0 && from)
        net_utils::note_lan_peer(reinterpret_cast<const SceNetSockaddrIn *>(from)->sin_addr.s_addr);
    if ((res > 0) && from)
        *from = convertPosixToP2P(from);

    return res;
}

int P2PSocket::send_packet(const void *msg, unsigned int len, int flags, const SceNetSockaddr *to, unsigned int tolen) {
    if (online_udp) {
        if (sce_type != SCE_NET_SOCK_DGRAM_P2P)
            return SCE_NET_ERROR_EOPNOTSUPP;
        uint32_t dstIp = 0;
        uint16_t dstPort = 0;
        uint16_t dstVport = 0;
        if (to) {
            const auto &in = *reinterpret_cast<const SceNetSockaddrIn *>(to);
            dstIp = ntohl(in.sin_addr.s_addr);
            dstPort = ntohs(in.sin_port);
            dstVport = ntohs(in.sin_vport);
        } else if (online_connected) {
            dstIp = online_peer_ip;
            dstPort = online_peer_port;
            dstVport = online_peer_vport;
        } else {
            return SCE_NET_ERROR_EDESTADDRREQ;
        }
        uint32_t bridgeIp = 0;
        uint16_t bridgePort = 0;
        if (!net::online::bridgeEndpoint(&bridgeIp, &bridgePort))
            return SCE_NET_ERROR_EINVAL;
        uint8_t frame[sizeof(net::online::FrameHeader) + 2048];
        const uint32_t n = net::online::buildFrame(frame, sizeof(frame), dstIp, dstPort, dstVport, msg, len);
        if (!n)
            return SCE_NET_ERROR_EMSGSIZE;
        SceNetSockaddrIn toBridge{};
        toBridge.sin_len = sizeof(toBridge);
        toBridge.sin_family = AF_INET;
        toBridge.sin_addr.s_addr = bridgeIp;
        toBridge.sin_port = htons(bridgePort);
        const int res = PosixSocket::send_packet(frame, n, flags,
            reinterpret_cast<SceNetSockaddr *>(&toBridge), sizeof(toBridge));
        if (net_trace_enabled())
            LOG_INFO("P2P send socket {}: {} bytes to {}.{}.{}.{}:{} vport {} (online): {}",
                static_cast<int64_t>(sock), len, (dstIp >> 24) & 255, (dstIp >> 16) & 255,
                (dstIp >> 8) & 255, dstIp & 255, dstPort, dstVport,
                res >= 0 ? fmt::format("sent {}", res) : log_hex(res));
        return res >= 0 ? static_cast<int>(len) : res;
    }
    auto p2p_to = convertP2PToPosix(to);
    auto &to_in = reinterpret_cast<SceNetSockaddrIn &>(p2p_to);
    if (to && net_utils::is_local_adhoc_broadcast(to_in.sin_addr.s_addr)) {
        // ss-delta, copies on one PC: a broadcast is a datagram to each other copy
        int res = static_cast<int>(len);
        for (int player = 1; player <= net_utils::LOCAL_ADHOC_MAX; player++) {
            if (player == net_utils::local_adhoc_player())
                continue;
            to_in.sin_addr.s_addr = net_utils::local_adhoc_addr(player);
            const int sent = PosixSocket::send_packet(msg, len, flags, &p2p_to, tolen);
            if (sent < 0)
                res = sent;
        }
        return res;
    }
    if (to && net_utils::is_lan_broadcast(to_in.sin_addr.s_addr)) {
        // ss-delta, lan mode: the broadcast, and a datagram to each peer (Tailscale, routed subnets: no broadcast reaches them)
        static const bool no_broadcast = [] {
            const char *env = std::getenv("VITA3K_ADHOC_NO_BROADCAST"); // testing: only the peers
            return env && env[0] == '1';
        }();
        int res = -1;
        bool sent_any = false;
        if (!no_broadcast && net_utils::lan_broadcast_useful()) {
            res = PosixSocket::send_packet(msg, len, flags, &p2p_to, tolen);
            sent_any = res >= 0;
            if (net_trace_enabled())
                LOG_INFO("P2P send socket {}: {} bytes to {} (broadcast): {}", static_cast<int64_t>(sock), len, addr_str(p2p_to),
                    res >= 0 ? fmt::format("sent {}", res) : log_hex(res));
        }
        for (const uint32_t peer : net_utils::lan_peers()) {
            SceNetSockaddr peer_to = p2p_to;
            reinterpret_cast<SceNetSockaddrIn &>(peer_to).sin_addr.s_addr = peer;
            const int sent = PosixSocket::send_packet(msg, len, flags, &peer_to, tolen);
            if (net_trace_enabled())
                LOG_INFO("P2P send socket {}: {} bytes to {} (peer): {}", static_cast<int64_t>(sock), len, addr_str(peer_to),
                    sent >= 0 ? fmt::format("sent {}", sent) : log_hex(sent));
            if (sent >= 0 && !sent_any) {
                res = sent;
                sent_any = true;
            } else if (!sent_any)
                res = sent;
        }
        // nobody to send to (no peers, no useful broadcast): as if sent
        return sent_any || res == -1 ? static_cast<int>(len) : res;
    }
    const int res = PosixSocket::send_packet(msg, len, flags, &p2p_to, tolen);
    if (net_trace_enabled())
        LOG_INFO("P2P send socket {}: {} bytes to {} (host port): {}", static_cast<int64_t>(sock), len,
            to ? addr_str(p2p_to) : std::string("(connected)"), res >= 0 ? fmt::format("sent {}", res) : log_hex(res));
    return res;
}

int P2PSocket::bind(const SceNetSockaddr *addr, unsigned int addrlen) {
    if (net::online::enabled() && !net::online::failed()) {
        if (sce_type != SCE_NET_SOCK_DGRAM_P2P)
            return SCE_NET_ERROR_EOPNOTSUPP;
        if (!addr || addrlen < sizeof(SceNetSockaddrIn))
            return SCE_NET_ERROR_EINVAL;
        const auto &in = *reinterpret_cast<const SceNetSockaddrIn *>(addr);
        const uint16_t port = ntohs(in.sin_port);
        const uint16_t vport = ntohs(in.sin_vport);
        const uint16_t combined = (uint16_t)(port + vport);

        // The guest socket stays a real host UDP socket, bound on 127.0.0.<player>,
        // so epoll, SO_RCVTIMEO and sceNetSocketAbort keep working. The bridge
        // forwards between it and EasyTier's data-plane UDP socket.
        SceNetSockaddrIn local{};
        local.sin_len = sizeof(local);
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = net::online::loopbackAddr();
        local.sin_port = htons(combined);
        local.sin_vport = 0;
        const int res = PosixSocket::bind(reinterpret_cast<SceNetSockaddr *>(&local), sizeof(local));
        if (res < 0)
            return res;
        online_udp = net::online::bindUdp(port, vport, local.sin_addr.s_addr, combined);
        if (!online_udp)
            return SCE_NET_ERROR_EINVAL;
        online_port = port;
        online_vport = vport;
        return 0;
    }
    auto p2p_addr = convertP2PToPosix(addr);
    // ss-delta, copies on one PC: each binds its own address, so their ports do not collide
    auto &addr_in = reinterpret_cast<SceNetSockaddrIn &>(p2p_addr);
    if (net_utils::local_adhoc_player() && addr_in.sin_addr.s_addr == htonl(INADDR_ANY))
        addr_in.sin_addr.s_addr = net_utils::local_adhoc_addr(net_utils::local_adhoc_player());
    return PosixSocket::bind(&p2p_addr, addrlen);
}

int P2PSocket::get_peer_address(SceNetSockaddr *addr, unsigned int *addrlen) {
    if (net::online::enabled() && online_connected) {
        if (!addr || !addrlen)
            return SCE_NET_ERROR_EINVAL;
        auto *out = reinterpret_cast<SceNetSockaddrIn *>(addr);
        std::memset(out, 0, sizeof(*out));
        out->sin_len = sizeof(*out);
        out->sin_family = AF_INET;
        out->sin_addr.s_addr = htonl(online_peer_ip);
        out->sin_port = htons(online_peer_port);
        out->sin_vport = htons(online_peer_vport);
        *addrlen = sizeof(*out);
        return 0;
    }
    const auto res = PosixSocket::get_peer_address(addr, addrlen);
    if (res == 0)
        *addr = convertPosixToP2P(addr);

    return res;
}

int P2PSocket::get_socket_address(SceNetSockaddr *addr, unsigned int *addrlen) {
    if (net::online::enabled() && online_udp) {
        if (!addr || !addrlen)
            return SCE_NET_ERROR_EINVAL;
        auto *out = reinterpret_cast<SceNetSockaddrIn *>(addr);
        std::memset(out, 0, sizeof(*out));
        out->sin_len = sizeof(*out);
        out->sin_family = AF_INET;
        out->sin_addr.s_addr = htonl(net::online::localVip());
        out->sin_port = htons(online_port);
        out->sin_vport = htons(online_vport);
        *addrlen = sizeof(*out);
        return 0;
    }
    const auto res = PosixSocket::get_socket_address(addr, addrlen);
    if (res == 0)
        *addr = convertPosixToP2P(addr);

    return res;
}
