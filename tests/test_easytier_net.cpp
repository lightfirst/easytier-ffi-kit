#include <net/online/easytier_net.h>

#include <cassert>
#include <cstdint>
#include <iostream>

int main() {
    net::online::EasyTierSettings s;
    s.enabled = true;
    s.noTun = true;
    s.dllPath = "./mock_easytier_ffi.so";
    s.instanceName = "ss-delta";
    s.networkName = "ss-delta-TEST";
    s.networkSecret = "TEST";
    s.peers = "tcp://public.easytier.cn:11010";

    assert(net::online::EasyTierStartup(s));
    assert(net::online::EasyTierWaitReady(3000));
    assert(net::online::EasyTierGetVip() == "198.18.0.1");
    const auto peers = net::online::EasyTierGetPeerVips();
    assert(peers.size() == 1);
    assert(peers[0] == 0xC6120002u);
    std::cout << "vip " << net::online::EasyTierGetVip() << "/" << net::online::EasyTierGetPrefixLen()
              << ", peer " << peers[0] << ", status " << net::online::EasyTierStatus() << "\n";

    net::online::EasyTierShutdown();
    assert(!net::online::EasyTierIsStarted());
    std::cout << "easytier_net test passed\n";
    return 0;
}
