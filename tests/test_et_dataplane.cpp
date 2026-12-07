#include <net/online/et_dataplane.h>

#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

int main() {
    assert(etdp::Load("./mock_easytier_ffi.so"));
    assert(etdp::IsLoaded());
    assert(etdp::ParseConfig("instance_name = \"ss-delta\"\n") == 0);
    assert(etdp::RunNetworkInstance("instance_name = \"ss-delta\"\n") == 0);
    assert(etdp::WaitInstanceReady(1000) == etdp::kOk);
    assert(etdp::OpenSession("ss-delta") == etdp::kOk);

    uint64_t sock = 0;
    etdp::Addr local;
    assert(etdp::UdpBind(36991, &sock, &local) == etdp::kOk);
    assert(sock != 0);
    std::cout << "bound overlay UDP, local " << etdp::AddrToString(local) << "\n";

    const etdp::Addr peer = etdp::MakeAddr(198, 18, 0, 2, 36991);
    const char msg[] = "hello online";
    assert(etdp::UdpSendTo(sock, peer, msg, (uint32_t)strlen(msg), 1000) == etdp::kOk);

    char buf[64];
    uint32_t len = 0;
    etdp::Addr from;
    assert(etdp::UdpRecvFrom(sock, buf, sizeof(buf), &len, &from, 1000) == etdp::kOk);
    assert(len == strlen(msg));
    assert(memcmp(buf, msg, len) == 0);
    std::cout << "received " << len << " bytes from " << etdp::AddrToString(from) << "\n";

    assert(etdp::UdpSendToAsync(sock, peer, "async", 5) == etdp::kOk);
    // Give the completion thread a moment to free the async operation.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    etdp::CloseResource(sock);
    etdp::Shutdown();
    std::cout << "et_dataplane test passed\n";
    return 0;
}
