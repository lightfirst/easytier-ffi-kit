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

#include <net/online/easytier_net.h>
#include <net/online/et_dataplane.h>
#include <util/log.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace net::online {

namespace {

struct State {
    std::mutex mtx;
    std::condition_variable cv;
    std::thread thread;
    EasyTierSettings cfg;
    std::string toml;
    std::string status = "not started";
    std::string vip;
    int prefixLen = 16;
    bool started = false;
    bool ready = false;
    bool failed = false;
    bool vipReady = false;
    std::atomic<bool> stop{ false };
};

static State g;
static std::mutex g_infoMtx;

static void SetStatus(const std::string &text) {
    std::lock_guard<std::mutex> lk(g.mtx);
    g.status = text;
}

static void Fail(const std::string &text) {
    {
        std::lock_guard<std::mutex> lk(g.mtx);
        g.failed = true;
        g.status = text;
    }
    LOG_ERROR("[EasyTier] {}", text);
    g.cv.notify_all();
}

static void Ready() {
    {
        std::lock_guard<std::mutex> lk(g.mtx);
        g.ready = true;
        g.status = "ready: VIP " + g.vip + "/" + std::to_string(g.prefixLen);
    }
    LOG_INFO("[EasyTier] ready, VIP {}/{}", g.vip, g.prefixLen);
    g.cv.notify_all();
}

static std::string Trim(const std::string &s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return "";
    return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

// Keep a room code safe inside a TOML basic string and inside EasyTier's
// network name. The caller normalizes it to upper case so two players who type
// the same code in different cases still meet.
static std::string SanitizeCode(const std::string &code) {
    std::string out;
    for (const unsigned char c : code) {
        if (std::isalnum(c) || c == '-' || c == '_')
            out.push_back((char)std::toupper(c));
    }
    return out;
}

static std::string EscapeToml(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (const char c : s) {
        if (c == '\\' || c == '"')
            out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

static void AppendPeerUris(std::string &toml, const std::string &peers) {
    size_t p = 0;
    while (p <= peers.size()) {
        const size_t q = peers.find_first_of(",; ", p);
        const std::string one = Trim(peers.substr(p, q == std::string::npos ? std::string::npos : q - p));
        if (!one.empty())
            toml += "[[peer]]\nuri = \"" + EscapeToml(one) + "\"\n";
        if (q == std::string::npos)
            break;
        p = q + 1;
    }
}

static std::string BuildToml(const EasyTierSettings &s) {
    std::string t;
    t += "instance_name = \"" + EscapeToml(s.instanceName) + "\"\n";
    if (!s.ipv4.empty()) {
        std::string ip = s.ipv4;
        if (ip.find('/') == std::string::npos)
            ip += "/" + std::to_string(s.prefixLen);
        t += "ipv4 = \"" + EscapeToml(ip) + "\"\n";
        t += "dhcp = false\n";
    } else if (!s.dhcpCidr.empty()) {
        t += "dhcp = \"" + EscapeToml(s.dhcpCidr) + "\"\n";
    } else {
        t += "dhcp = true\n";
    }
    // No listener: the public peer is the rendezvous point, and a listener on
    // 11010 would collide with a player's own EasyTier.
    t += "listeners = []\n";
    t += "[network_identity]\n";
    t += "network_name = \"" + EscapeToml(s.networkName) + "\"\n";
    t += "network_secret = \"" + EscapeToml(s.networkSecret) + "\"\n";
    AppendPeerUris(t, s.peers);
    t += "[flags]\n";
    t += std::string("no_tun = ") + (s.noTun ? "true" : "false") + "\n";
    t += std::string("latency_first = ") + (s.latencyFirst ? "true" : "false") + "\n";
    t += std::string("multi_thread = ") + (s.multiThread ? "true" : "false") + "\n";
    t += "bind_device = false\n";
    t += "disable_upnp = true\n";
    t += "data_compress_algo = " + std::to_string(s.dataCompressAlgo) + "\n";
    return t;
}

static std::string RedactToml(const std::string &toml) {
    static const char key[] = "network_secret = \"";
    std::string out = toml;
    const size_t p = out.find(key);
    if (p == std::string::npos)
        return out;
    const size_t start = p + sizeof(key) - 1;
    const size_t end = out.find('"', start);
    if (end == std::string::npos)
        return out;
    out.replace(start, end - start, "***");
    return out;
}

static bool ParseVipFromJson(const std::string &json, std::string *vip, int *prefix) {
    const size_t p = json.find("\"virtual_ipv4\"");
    if (p == std::string::npos)
        return false;
    const size_t q = json.find("\"addr\":", p);
    if (q == std::string::npos)
        return false;
    const uint32_t addr = (uint32_t)strtoul(json.c_str() + q + 7, nullptr, 10);
    char b[20];
    snprintf(b, sizeof(b), "%u.%u.%u.%u", (addr >> 24) & 255, (addr >> 16) & 255, (addr >> 8) & 255, addr & 255);
    *vip = b;
    const size_t r = json.find("\"network_length\":", p);
    *prefix = (r != std::string::npos) ? atoi(json.c_str() + r + 17) : 24;
    return true;
}

static bool ResolveVip() {
    if (!g.cfg.ipv4.empty()) {
        g.vip = g.cfg.ipv4;
        const size_t slash = g.vip.find('/');
        if (slash != std::string::npos) {
            g.prefixLen = atoi(g.vip.c_str() + slash + 1);
            g.vip = g.vip.substr(0, slash);
        } else {
            g.prefixLen = g.cfg.prefixLen;
        }
        std::lock_guard<std::mutex> lk(g.mtx);
        g.vipReady = true;
        return true;
    }

    std::string json;
    if (etdp::GetInstanceInfo(g.cfg.instanceName.c_str(), &json) != etdp::kOk) {
        LOG_WARN("[EasyTier] DHCP: instance info not available yet");
        return false;
    }
    std::string vip;
    int prefix = 24;
    if (!ParseVipFromJson(json, &vip, &prefix)) {
        LOG_WARN("[EasyTier] DHCP: no assigned VIP in the instance info");
        return false;
    }
    std::lock_guard<std::mutex> lk(g.mtx);
    g.vip = vip;
    g.prefixLen = prefix;
    g.vipReady = true;
    return true;
}

static void StartSync() {
    if (!etdp::Load(g.cfg.dllPath.empty() ? nullptr : g.cfg.dllPath.c_str(),
            g.cfg.searchDir.empty() ? nullptr : g.cfg.searchDir.c_str())) {
        Fail("easytier_ffi not found; put easytier_ffi.dll (Windows), libeasytier_ffi.so (Linux) or "
             "libeasytier_ffi.dylib (macOS) next to the game, or set the multiplayer easytier_dll");
        return;
    }
    etdp::SetLogCallback([](const char *line) {
        LOG_INFO("[EasyTier/FFI] {}", line);
    });

    g.toml = BuildToml(g.cfg);
    LOG_INFO("[EasyTier] config:\n{}", RedactToml(g.toml));

    int rc = etdp::ParseConfig(g.toml.c_str());
    if (rc != 0) {
        Fail("parse_config failed: " + etdp::LastFfiError());
        return;
    }
    rc = etdp::RunNetworkInstance(g.toml.c_str());
    if (rc != 0) {
        Fail("run_network_instance failed");
        return;
    }

    const int waitRc = etdp::WaitInstanceReady(g.cfg.startupTimeoutMs, &g.stop);
    if (waitRc == etdp::kCancelled) {
        Fail("stopped while waiting for the instance");
        return;
    }
    if (waitRc != etdp::kOk)
        LOG_WARN("[EasyTier] virtual IP not ready after {} ms; continuing", g.cfg.startupTimeoutMs);

    if (!ResolveVip()) {
        Fail("no virtual IP: DHCP did not assign one (is the rendezvous peer reachable?)");
        return;
    }

    if (g.cfg.noTun) {
        rc = etdp::OpenSession(g.cfg.instanceName.c_str(), &g.stop);
        if (rc != etdp::kOk) {
            Fail("data-plane session failed: " + std::string(etdp::ErrText(rc)));
            return;
        }
    } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    if (g.stop.load()) {
        Fail("stopped");
        return;
    }
    Ready();
}

} // namespace

bool EasyTierStartup(const EasyTierSettings &settings) {
    std::lock_guard<std::mutex> lk(g.mtx);
    if (g.started)
        return true;
    if (!settings.enabled) {
        g.status = "disabled";
        return false;
    }
    if (settings.networkName.empty() || settings.networkSecret.empty()) {
        g.status = "no room code";
        g.failed = true;
        LOG_ERROR("[EasyTier] network name/secret is empty: set the multiplayer room_code");
        return false;
    }
    g.cfg = settings;
    g.cfg.networkName = SanitizeCode(settings.networkName);
    g.cfg.networkSecret = SanitizeCode(settings.networkSecret);
    if (g.cfg.networkName.empty() || g.cfg.networkSecret.empty()) {
        g.status = "room code has no usable characters";
        g.failed = true;
        LOG_ERROR("[EasyTier] the room code has no usable characters (letters, digits, - or _)");
        return false;
    }
    g.stop.store(false);
    g.ready = false;
    g.failed = false;
    g.vipReady = false;
    g.vip.clear();
    g.prefixLen = 16;
    g.status = "starting";
    g.started = true;
    g.thread = std::thread(StartSync);
    return true;
}

bool EasyTierWaitReady(int timeoutMs) {
    std::unique_lock<std::mutex> lk(g.mtx);
    if (!g.started)
        return false;
    g.cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [] { return g.ready || g.failed || g.stop.load(); });
    return g.ready;
}

void EasyTierShutdown() {
    std::thread thread;
    {
        std::lock_guard<std::mutex> lk(g.mtx);
        if (!g.started)
            return;
        g.stop.store(true);
        g.started = false;
        g.ready = false;
        thread = std::move(g.thread);
    }
    g.cv.notify_all();
    if (thread.joinable())
        thread.join();
    etdp::Shutdown();
    etdp::SetLogCallback(nullptr);
    std::lock_guard<std::mutex> lk(g.mtx);
    g.status = "stopped";
    g.vipReady = false;
    g.vip.clear();
}

bool EasyTierIsStarted() {
    std::lock_guard<std::mutex> lk(g.mtx);
    return g.started;
}

bool EasyTierIsReady() {
    std::lock_guard<std::mutex> lk(g.mtx);
    return g.ready;
}

bool EasyTierVipReady() {
    std::lock_guard<std::mutex> lk(g.mtx);
    return g.vipReady;
}

std::string EasyTierGetVip() {
    std::lock_guard<std::mutex> lk(g.mtx);
    return g.vip;
}

int EasyTierGetPrefixLen() {
    std::lock_guard<std::mutex> lk(g.mtx);
    return g.prefixLen;
}

uint32_t EasyTierGetVipHost() {
    std::string vip;
    {
        std::lock_guard<std::mutex> lk(g.mtx);
        if (!g.vipReady)
            return 0;
        vip = g.vip;
    }
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (sscanf(vip.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4)
        return 0;
    return (a << 24) | (b << 16) | (c << 8) | d;
}

std::vector<uint32_t> EasyTierGetPeerVips() {
    std::vector<uint32_t> out;
    std::string json;
    {
        std::lock_guard<std::mutex> lk(g_infoMtx);
        if (etdp::GetInstanceInfo(g.cfg.instanceName.c_str(), &json) != etdp::kOk)
            return out;
    }
    const uint32_t me = EasyTierGetVipHost();
    size_t pos = 0;
    while (out.size() < 64) {
        const size_t p = json.find("\"ipv4_addr\"", pos);
        if (p == std::string::npos)
            break;
        const size_t q = json.find("\"addr\":", p);
        if (q == std::string::npos)
            break;
        const uint32_t v = (uint32_t)strtoul(json.c_str() + q + 7, nullptr, 10);
        pos = q + 7;
        if (v == 0 || v == me || v == 0xFFFFFFFFu)
            continue;
        if (std::find(out.begin(), out.end(), v) == out.end())
            out.push_back(v);
    }
    return out;
}

std::string EasyTierStatus() {
    std::lock_guard<std::mutex> lk(g.mtx);
    return g.status;
}

std::string EasyTierLastConfig() {
    std::lock_guard<std::mutex> lk(g.mtx);
    return RedactToml(g.toml);
}

} // namespace net::online
