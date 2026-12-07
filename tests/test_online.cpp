#include <net/online/online.h>
#include <net/online/et_dataplane.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

static bool wait_ready(int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (net::online::ready())
            return true;
        if (net::online::failed())
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return net::online::ready();
}

int main() {
    net::online::Settings s;
    s.enabled = true;
    s.roomCode = "test-1234";
    s.peers = "tcp://public.easytier.cn:11010";
    s.dllPath = "./mock_easytier_ffi.so";
    s.searchDir = ".";
    s.loopbackOctet = 2;
    s.broadcastFanout = true;

    assert(net::online::start(s));
    assert(wait_ready(3000));
    std::cerr << "status: " << net::online::status() << "\n";
    assert(net::online::localVip() == 0xC6120001u);

    uint32_t bridgeIp = 0;
    uint16_t bridgePort = 0;
    assert(net::online::bridgeEndpoint(&bridgeIp, &bridgePort));
    assert(bridgeIp == htonl(0x7F000002u));
    assert(bridgePort != 0);

    // The guest's host socket, bound to 127.0.0.2:36991, as P2PSocket does.
    const int guest = socket(AF_INET, SOCK_DGRAM, 0);
    assert(guest >= 0);
    sockaddr_in ga{};
    ga.sin_family = AF_INET;
    ga.sin_addr.s_addr = htonl(0x7F000002u);
    ga.sin_port = htons(36991);
    assert(bind(guest, reinterpret_cast<const sockaddr *>(&ga), sizeof(ga)) == 0);

    const uint64_t overlay = net::online::bindUdp(3658, 0x8235, ga.sin_addr.s_addr, 36991);
    assert(overlay != 0);

    // Guest -> bridge: a broadcast datagram.
    uint8_t frame[sizeof(net::online::FrameHeader) + 16];
    const char payload[] = "ping";
    const uint32_t n = net::online::buildFrame(frame, sizeof(frame), 0xFFFFFFFFu, 3658, 0x8235, payload, 4);
    assert(n == sizeof(net::online::FrameHeader) + 4);
    sockaddr_in bridge{};
    bridge.sin_family = AF_INET;
    bridge.sin_addr.s_addr = bridgeIp;
    bridge.sin_port = htons(bridgePort);
    assert(sendto(guest, frame, n, 0, reinterpret_cast<const sockaddr *>(&bridge), sizeof(bridge)) == (int)n);

    // The bridge's loopback thread sends it through the overlay. The mock FFI
    // loops the last packet back, so the bridge's overlay receive thread turns
    // it into a frame for the guest.
    uint8_t received[256];
    sockaddr_in from{};
    socklen_t fromLen = sizeof(from);
    timeval timeout{ 3, 0 };
    setsockopt(guest, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    const int got = recvfrom(guest, received, sizeof(received), 0, reinterpret_cast<sockaddr *>(&from), &fromLen);
    assert(got > 0);
    char out[16];
    uint32_t srcIp = 0;
    uint16_t srcPort = 0;
    uint16_t srcVport = 0;
    const int payloadLen = net::online::recvToGuest(received, (uint32_t)got, out, sizeof(out), &srcIp, &srcPort, &srcVport);
    assert(payloadLen == 4);
    assert(memcmp(out, payload, 4) == 0);
    assert(srcIp == 0xFFFFFFFFu || srcIp == 0xC6120002u); // broadcast or the fanout copy
    assert(srcPort == 3658);
    assert(srcVport == 0x8235);
    std::cerr << "bridge loop: " << payloadLen << " bytes, vport " << srcVport << "\n";

    close(guest);
    net::online::closeUdp(overlay);
    net::online::stop();
    std::cerr << "online bridge test passed\n";
    return 0;
}
