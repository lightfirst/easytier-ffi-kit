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
// EasyTier lifecycle for ss-delta: build the TOML, run the network instance in
// no-tun mode, resolve the virtual IP and expose the peer list.
//

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace net::online {

struct EasyTierSettings {
    bool enabled = false;
    bool noTun = true;

    std::string dllPath; // optional explicit path to easytier_ffi
    std::string searchDir; // the executable's folder (finds easytier_ffi next to it)
    std::string instanceName = "ss-delta";

    // Empty ipv4 = automatic assignment from dhcpCidr. A non-empty value is a
    // static CIDR such as "198.18.0.1/16".
    std::string ipv4;
    std::string dhcpCidr = "198.18.0.0/16";

    std::string networkName;
    std::string networkSecret;

    // EasyTier rendezvous peers, separated by commas, semicolons or spaces.
    std::string peers;

    bool latencyFirst = true;
    bool multiThread = true;
    int dataCompressAlgo = 2;

    int startupTimeoutMs = 30000;
    int prefixLen = 16; // used with a static ipv4 without a /prefix
};

// Starts the EasyTier instance on a background thread. Returns false only for
// an immediate configuration error (empty network name/secret). The instance's
// progress is reported by EasyTierWaitReady / EasyTierStatus.
bool EasyTierStartup(const EasyTierSettings &settings);
bool EasyTierWaitReady(int timeoutMs);
void EasyTierShutdown();

bool EasyTierIsStarted();
bool EasyTierIsReady();
bool EasyTierVipReady();
std::string EasyTierGetVip(); // dotted string
int EasyTierGetPrefixLen();
uint32_t EasyTierGetVipHost(); // host order, 0 when unknown
std::vector<uint32_t> EasyTierGetPeerVips(); // host order
std::string EasyTierStatus();
std::string EasyTierLastConfig(); // network secret redacted

} // namespace net::online
