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

#include <net/online/online.h>
#include <net/online/easytier_net.h>
#include <net/online/et_dataplane.h>
#include <util/log.h>
#include <util/net_utils.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace net::online {

namespace {

constexpr uint16_t ADHOC_PORT = 3658;
constexpr uint32_t BROADCAST = 0xFFFFFFFFu;
constexpr size_t MAX_FRAME = sizeof(FrameHeader) + 2048;

struct GuestSocket {
    uint64_t overlay = 0;
    uint32_t guestIp = 0; // network order
    uint16_t guestPort = 0; // host order
    std::thread recvThread;
    std::atomic<bool> stopping{ false };
};

struct Bridge {
    Settings settings;
    std::atomic<bool> stopping{ false };
    std::atomic<bool> ready{ false };
    std::atomic<bool> failed{ false };
    std::atomic<uint32_t> vip{ 0 };
    std::atomic<uint16_t> bridgePort{ 0 };
    std::atomic<int> loopbackSock{ -1 };
    uint32_t loopbackIp = 0; // network order

    std::mutex readyMtx;
    std::condition_variable readyCv;

    std::mutex guestMtx;
    std::unordered_map<uint64_t, std::unique_ptr<GuestSocket>> guests;

    std::mutex peerMtx;
    std::vector<uint32_t> peers;

    std::string statusText = "starting";

    std::thread loopbackThread;
    std::thread peerThread;
    std::thread readyThread;
};

static std::mutex g_bridgeMtx;
static Bridge *g_bridge = nullptr;

static void closeHostSocket(int sock) {
    if (sock < 0)
        return;
#ifdef _WIN32
    closesocket(sock);
#else
    close(sock);
#endif
}

static bool wouldBlock() {
#ifdef _WIN32
    const int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAETIMEDOUT;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

static void setSendTimeout(int sock, int ms) {
#ifdef _WIN32
    const DWORD timeout = (DWORD)ms;
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));
#else
    timeval timeout{};
    timeout.tv_sec = ms / 1000;
    timeout.tv_usec = (ms % 1000) * 1000;
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));
#endif
}

static void setRecvTimeout(int sock, int ms) {
#ifdef _WIN32
    const DWORD timeout = (DWORD)ms;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
#else
    timeval timeout{};
    timeout.tv_sec = ms / 1000;
    timeout.tv_usec = (ms % 1000) * 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
#endif
}

static void setBuffers(int sock) {
    const int size = 1024 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (const char *)&size, sizeof(size));
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, (const char *)&size, sizeof(size));
}

static int createLoopbackSocket(uint32_t ip, uint16_t *port) {
    *port = 0;
    const int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0)
        return -1;
    setBuffers(s);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ip;
    addr.sin_port = 0;
    if (bind(s, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
        LOG_ERROR("Online: loopback bind failed: {}", wouldBlock() ? "would block" : "error");
        closeHostSocket(s);
        return -1;
    }
    socklen_t len = sizeof(addr);
    if (getsockname(s, reinterpret_cast<sockaddr *>(&addr), &len) != 0) {
        closeHostSocket(s);
        return -1;
    }
    *port = ntohs(addr.sin_port);
    setRecvTimeout(s, 100);
    setSendTimeout(s, 100);
    return s;
}

static etdp::Addr makeAddr(uint32_t ip, uint16_t port) {
    return etdp::MakeAddr((uint8_t)(ip >> 24), (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip, port);
}

static std::vector<uint32_t> peerVips() {
    Bridge *b = g_bridge;
    if (!b)
        return {};
    std::lock_guard<std::mutex> lk(b->peerMtx);
    return b->peers;
}

static void setStatus(Bridge *b, const std::string &text) {
    // statusText is only read by status(), which takes g_bridgeMtx.
    std::lock_guard<std::mutex> lk(g_bridgeMtx);
    b->statusText = text;
}

static void sendOverlay(Bridge *b, uint64_t overlay, const etdp::Addr &to, const uint8_t *payload, uint32_t len) {
    (void)b;
    const int rc = etdp::UdpSendToAsync(overlay, to, payload, len);
    if (rc != etdp::kOk && rc != etdp::kNoOverlayRoute)
        LOG_WARN("Online: UDP send to {} failed: {}", etdp::AddrToString(to), etdp::ErrText(rc));
}

static void loopbackRecvLoop(Bridge *b) {
    const int sock = b->loopbackSock.load();
    std::vector<uint8_t> buf(MAX_FRAME);
    while (!b->stopping.load()) {
        sockaddr_in from{};
        socklen_t fromLen = sizeof(from);
        const int n = recvfrom(sock, reinterpret_cast<char *>(buf.data()), (int)buf.size(), 0,
            reinterpret_cast<sockaddr *>(&from), &fromLen);
        if (n < 0) {
            if (wouldBlock())
                continue;
            if (b->stopping.load())
                break;
            LOG_WARN("Online: loopback recv failed");
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        if (n < (int)sizeof(FrameHeader))
            continue;

        FrameHeader h{};
        std::memcpy(&h, buf.data(), sizeof(h));
        if (h.magic != FRAME_MAGIC || h.version != FRAME_VERSION)
            continue;
        if (h.payloadLen > (uint32_t)(n - sizeof(FrameHeader)))
            continue;

        const uint32_t srcIp = from.sin_addr.s_addr; // network order, as GuestSocket stores it
        const uint16_t srcPort = ntohs(from.sin_port);
        uint64_t overlay = 0;
        {
            std::lock_guard<std::mutex> lk(b->guestMtx);
            for (const auto &[handle, gs] : b->guests) {
                if (gs->guestIp == srcIp && gs->guestPort == srcPort) {
                    overlay = handle;
                    break;
                }
            }
        }
        if (!overlay)
            continue;

        const uint16_t dstPort = (uint16_t)(h.dstPort + h.dstVport);
        const etdp::Addr to = makeAddr(h.dstIp, dstPort);
        const uint8_t *payload = buf.data() + sizeof(FrameHeader);

        if (h.dstIp == BROADCAST && b->settings.broadcastFanout) {
            sendOverlay(b, overlay, makeAddr(BROADCAST, dstPort), payload, h.payloadLen);
            const uint32_t me = b->vip.load();
            for (const uint32_t peer : peerVips()) {
                if (peer == me)
                    continue;
                sendOverlay(b, overlay, makeAddr(peer, dstPort), payload, h.payloadLen);
            }
        } else {
            sendOverlay(b, overlay, to, payload, h.payloadLen);
        }
    }
}

static void overlayRecvLoop(GuestSocket *gs) {
    Bridge *b = g_bridge;
    if (!b)
        return;
    const int loopback = b->loopbackSock.load();
    std::vector<uint8_t> buf(2048);
    std::vector<uint8_t> frame(sizeof(FrameHeader) + 2048);
    while (!gs->stopping.load() && !b->stopping.load()) {
        uint32_t len = 0;
        etdp::Addr from;
        const int rc = etdp::UdpRecvFrom(gs->overlay, buf.data(), (uint32_t)buf.size(), &len, &from, 100);
        if (rc == etdp::kDeadlineExceeded || rc == etdp::kCancelled)
            continue;
        if (rc == etdp::kHandleClosed || rc == etdp::kInstanceStopped)
            break;
        if (rc != etdp::kOk) {
            if (!b->stopping.load())
                LOG_WARN("Online: UDP recv failed: {}", etdp::ErrText(rc));
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        if (len == 0)
            continue;

        FrameHeader h{};
        h.magic = FRAME_MAGIC;
        h.version = FRAME_VERSION;
        h.srcIp = ((uint32_t)from.ip[0] << 24) | ((uint32_t)from.ip[1] << 16)
            | ((uint32_t)from.ip[2] << 8) | from.ip[3];
        uint16_t srcPort = from.port;
        uint16_t srcVport = 0;
        if (srcPort > ADHOC_PORT) {
            srcVport = (uint16_t)(srcPort - ADHOC_PORT);
            srcPort = ADHOC_PORT;
        }
        h.srcPort = srcPort;
        h.srcVport = srcVport;
        h.payloadLen = (uint16_t)std::min<uint32_t>(len, 0xFFFF);

        frame.resize(sizeof(FrameHeader) + len);
        std::memcpy(frame.data(), &h, sizeof(h));
        std::memcpy(frame.data() + sizeof(h), buf.data(), len);

        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = gs->guestIp;
        to.sin_port = htons(gs->guestPort);
        const int sent = sendto(loopback, reinterpret_cast<const char *>(frame.data()), (int)frame.size(), 0,
            reinterpret_cast<const sockaddr *>(&to), sizeof(to));
        if (sent < 0 && !b->stopping.load())
            LOG_WARN("Online: loopback send to the guest failed");
    }
}

static void peerPollLoop(Bridge *b) {
    while (!b->stopping.load()) {
        std::vector<uint32_t> peers = EasyTierGetPeerVips();
        {
            std::lock_guard<std::mutex> lk(b->peerMtx);
            b->peers = std::move(peers);
        }
        for (int i = 0; i < 20 && !b->stopping.load(); i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

static void readyLoop(Bridge *b) {
    if (!EasyTierWaitReady(b->settings.startupTimeoutMs)) {
        {
            std::lock_guard<std::mutex> lk(b->readyMtx);
            b->failed.store(true);
        }
        setStatus(b, "EasyTier failed: " + EasyTierStatus());
        LOG_ERROR("Online: EasyTier did not become ready: {}", EasyTierStatus());
        b->readyCv.notify_all();
        return;
    }
    const uint32_t vip = EasyTierGetVipHost();
    if (!vip) {
        {
            std::lock_guard<std::mutex> lk(b->readyMtx);
            b->failed.store(true);
        }
        setStatus(b, "EasyTier assigned no virtual IP");
        LOG_ERROR("Online: EasyTier assigned no virtual IP");
        b->readyCv.notify_all();
        return;
    }
    b->vip.store(vip);
    {
        std::lock_guard<std::mutex> lk(b->readyMtx);
        b->ready.store(true);
    }
    setStatus(b, "EasyTier ready: VIP " + EasyTierGetVip() + "/" + std::to_string(EasyTierGetPrefixLen()));
    LOG_INFO("Online: EasyTier ready, VIP {}/{}", EasyTierGetVip(), EasyTierGetPrefixLen());
    b->readyCv.notify_all();
}

static bool waitReady(int timeoutMs) {
    Bridge *b = g_bridge;
    if (!b)
        return false;
    std::unique_lock<std::mutex> lk(b->readyMtx);
    if (!b->readyCv.wait_for(lk, std::chrono::milliseconds(timeoutMs),
            [&] { return b->ready.load() || b->failed.load() || b->stopping.load(); }))
        return false;
    return b->ready.load();
}

static void closeGuest(Bridge *b, uint64_t handle) {
    std::unique_ptr<GuestSocket> gs;
    {
        std::lock_guard<std::mutex> lk(b->guestMtx);
        const auto it = b->guests.find(handle);
        if (it == b->guests.end())
            return;
        gs = std::move(it->second);
        b->guests.erase(it);
    }
    gs->stopping.store(true);
    if (gs->recvThread.joinable())
        gs->recvThread.join();
    etdp::CloseResource(handle);
}

} // namespace

bool start(const Settings &settings) {
    std::lock_guard<std::mutex> lk(g_bridgeMtx);
    if (g_bridge)
        return true;

    std::string code = settings.roomCode;
    for (char &c : code)
        c = (char)std::toupper((unsigned char)c);
    if (code.empty()) {
        LOG_ERROR("Online: no room code; set the multiplayer room_code to the code the host shares");
        return false;
    }

    auto bridge = std::make_unique<Bridge>();
    bridge->settings = settings;
    bridge->loopbackIp = htonl(0x7F000000u | (uint32_t)(settings.loopbackOctet & 0xFF));
    uint16_t port = 0;
    const int sock = createLoopbackSocket(bridge->loopbackIp, &port);
    if (sock < 0) {
        LOG_ERROR("Online: cannot create the loopback bridge socket");
        return false;
    }
    bridge->loopbackSock.store(sock);
    bridge->bridgePort.store(port);

    g_bridge = bridge.release();
    Bridge *b = g_bridge;

    net_utils::set_online_address_provider([](uint32_t &addr, uint32_t &broadcast) {
        if (!waitReady(15000))
            return false;
        addr = htonl(localVip());
        broadcast = htonl(0xFFFFFFFFu);
        return true;
    });

    EasyTierSettings et;
    et.enabled = true;
    et.noTun = true;
    et.dllPath = settings.dllPath;
    et.searchDir = settings.searchDir;
    et.instanceName = settings.instanceName;
    et.ipv4 = settings.ipv4;
    et.dhcpCidr = "198.18.0.0/16";
    et.networkName = "ss-delta-" + code;
    et.networkSecret = code;
    et.peers = settings.peers.empty() ? "tcp://public.easytier.cn:11010" : settings.peers;
    et.startupTimeoutMs = settings.startupTimeoutMs;
    // Start EasyTier before the ready thread: EasyTierWaitReady returns false
    // immediately while the instance is not started, and the thread must not
    // mistake that for a failure.
    if (!EasyTierStartup(et)) {
        LOG_ERROR("Online: EasyTier did not start: {}", EasyTierStatus());
        // Keep the bridge: readyLoop reports the failure and stop() cleans up.
        // Returning true lets the caller treat the mode as enabled and fail the
        // game's Ad Hoc bind cleanly instead of silently falling back to LAN.
    }

    b->loopbackThread = std::thread([b] { loopbackRecvLoop(b); });
    b->peerThread = std::thread([b] { peerPollLoop(b); });
    b->readyThread = std::thread([b] { readyLoop(b); });
    LOG_INFO("Online: EasyTier starting for room {} (network {}), bridge 127.0.0.{}:{}",
        code, et.networkName, settings.loopbackOctet, port);
    return true;
}

void stop() {
    Bridge *b = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_bridgeMtx);
        b = g_bridge;
        // Detach it first: a concurrent bindUdp/closeUdp then fails fast
        // instead of using a Bridge that stop() is about to delete.
        g_bridge = nullptr;
    }
    if (!b) {
        net_utils::set_online_address_provider(nullptr);
        return;
    }

    b->stopping.store(true);
    {
        std::lock_guard<std::mutex> lk(b->readyMtx);
    }
    b->readyCv.notify_all();

    // Stop the threads that call into the FFI first: the loopback receiver
    // (sends) and the peer poller (instance info). Their loops check the flag
    // and their sockets/timeouts wake them within ~100 ms.
    if (b->loopbackThread.joinable())
        b->loopbackThread.join();
    if (b->peerThread.joinable())
        b->peerThread.join();

    // Close the guest sockets while the FFI is still loaded: their receive
    // threads are blocked in UdpRecvFrom for at most 100 ms and then see the
    // stopping flag. Unloading the library first would pull the code out from
    // under them.
    std::vector<uint64_t> handles;
    {
        std::lock_guard<std::mutex> lk(b->guestMtx);
        handles.reserve(b->guests.size());
        for (const auto &[handle, gs] : b->guests)
            handles.push_back(handle);
    }
    for (const uint64_t handle : handles)
        closeGuest(b, handle);

    // Stop EasyTier: its startup thread checks the stop flag between retries,
    // so the ready thread and the data-plane session can end.
    EasyTierShutdown();

    if (b->readyThread.joinable())
        b->readyThread.join();

    const int sock = b->loopbackSock.exchange(-1);
    closeHostSocket(sock);

    net_utils::set_online_address_provider(nullptr);

    delete b;
    LOG_INFO("Online: stopped");
}

bool enabled() {
    std::lock_guard<std::mutex> lk(g_bridgeMtx);
    return g_bridge != nullptr;
}

bool ready() {
    Bridge *b = g_bridge;
    return b && b->ready.load();
}

bool failed() {
    Bridge *b = g_bridge;
    return b && b->failed.load();
}

std::string status() {
    std::lock_guard<std::mutex> lk(g_bridgeMtx);
    return g_bridge ? g_bridge->statusText : "not running";
}

uint32_t localVip() {
    Bridge *b = g_bridge;
    return b ? b->vip.load() : 0;
}

uint32_t broadcastAddr() {
    return 0xFFFFFFFFu;
}

uint32_t loopbackAddr() {
    Bridge *b = g_bridge;
    return b ? b->loopbackIp : htonl(0x7F000001u);
}

bool bridgeEndpoint(uint32_t *ip, uint16_t *port) {
    Bridge *b = g_bridge;
    if (!b || !b->bridgePort.load())
        return false;
    if (ip)
        *ip = b->loopbackIp;
    if (port)
        *port = b->bridgePort.load();
    return true;
}

uint64_t bindUdp(uint16_t port, uint16_t vport, uint32_t guestIp, uint16_t guestPort) {
    Bridge *b = g_bridge;
    if (!b)
        return 0;
    if (!waitReady(15000)) {
        LOG_ERROR("Online: EasyTier is not ready; cannot bind UDP port {}", (unsigned)(port + vport));
        return 0;
    }

    const uint16_t overlayPort = (uint16_t)(port + vport);
    uint64_t overlay = 0;
    etdp::Addr local;
    const int rc = etdp::UdpBind(overlayPort, &overlay, &local);
    if (rc != etdp::kOk) {
        LOG_ERROR("Online: EasyTier UDP bind {} failed: {}", (unsigned)overlayPort, etdp::ErrText(rc));
        return 0;
    }

    auto gs = std::make_unique<GuestSocket>();
    gs->overlay = overlay;
    gs->guestIp = guestIp;
    gs->guestPort = guestPort;
    GuestSocket *raw = gs.get();
    raw->recvThread = std::thread([raw] { overlayRecvLoop(raw); });
    {
        std::lock_guard<std::mutex> lk(b->guestMtx);
        b->guests[overlay] = std::move(gs);
    }
    LOG_INFO("Online: UDP {} <-> loopback 127.0.0.{}:{} (VIP {})", (unsigned)overlayPort,
        (unsigned)(ntohl(guestIp) & 255), (unsigned)guestPort, etdp::AddrToString(local).c_str());
    return overlay;
}

void closeUdp(uint64_t handle) {
    Bridge *b = g_bridge;
    if (!handle || !b)
        return;
    closeGuest(b, handle);
}

uint32_t buildFrame(void *out, uint32_t cap, uint32_t dstIp, uint16_t dstPort, uint16_t dstVport,
    const void *payload, uint32_t payloadLen) {
    if (!out || payloadLen > 0xFFFF || cap < sizeof(FrameHeader) + payloadLen)
        return 0;
    FrameHeader h{};
    h.magic = FRAME_MAGIC;
    h.version = FRAME_VERSION;
    h.dstIp = dstIp;
    h.dstPort = dstPort;
    h.dstVport = dstVport;
    h.payloadLen = (uint16_t)payloadLen;
    std::memcpy(out, &h, sizeof(h));
    if (payloadLen)
        std::memcpy(static_cast<uint8_t *>(out) + sizeof(h), payload, payloadLen);
    return (uint32_t)sizeof(FrameHeader) + payloadLen;
}

int recvToGuest(const void *frame, uint32_t frameLen, void *buf, uint32_t cap,
    uint32_t *srcIp, uint16_t *srcPort, uint16_t *srcVport) {
    if (!frame || frameLen < sizeof(FrameHeader))
        return -1;
    FrameHeader h{};
    std::memcpy(&h, frame, sizeof(h));
    if (h.magic != FRAME_MAGIC || h.version != FRAME_VERSION)
        return -1;
    if (h.payloadLen > frameLen - sizeof(FrameHeader))
        return -1;
    const uint32_t n = std::min<uint32_t>(h.payloadLen, cap);
    if (n && buf)
        std::memcpy(buf, static_cast<const uint8_t *>(frame) + sizeof(h), n);
    if (srcIp)
        *srcIp = h.srcIp;
    if (srcPort)
        *srcPort = h.srcPort;
    if (srcVport)
        *srcVport = h.srcVport;
    return (int)n;
}

} // namespace net::online
