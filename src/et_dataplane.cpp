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
// et_dataplane.cpp -- implementation (C++17/20/23, MSVC and clang/gcc)
//
// Cross-platform adaptation of the EasyTier data-plane wrapper. The FFI is
// loaded with LoadLibrary/dlopen so the Rust cdylib can be shipped next to the
// game and does not have to be linked at build time.
//

#include <net/online/et_dataplane.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace etdp {

// ---------------- Logging ----------------
static std::atomic<void (*)(const char *)> g_logCb{ nullptr };
static std::mutex g_outMtx;

static void Log(const char *fmt, ...) {
    char body[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);
    if (auto cb = g_logCb.load(std::memory_order_relaxed)) {
        cb(body);
        return;
    }
    std::lock_guard<std::mutex> lk(g_outMtx);
    fprintf(stderr, "[ETDP] %s\n", body);
    fflush(stderr);
}

void SetLogCallback(void (*cb)(const char *)) {
    g_logCb.store(cb, std::memory_order_relaxed);
}

static void sleep_ms(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

static uint64_t steady_ms() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

static std::string last_load_error() {
#ifdef _WIN32
    return "error " + std::to_string((unsigned long)GetLastError());
#else
    const char *e = dlerror();
    return e ? std::string(e) : std::string("unknown error");
#endif
}

// ---------------- FFI declarations ----------------
struct DpSockAddr {
    uint16_t family;
    uint16_t port;
    uint8_t addr[16];
};
struct DpCompletion {
    uint64_t op_id;
    uint16_t kind;
    uint16_t status;
};
struct KV {
    const char *key;
    const char *value;
};

typedef int (*PFN_parse_config)(const char *);
typedef int (*PFN_run_network_instance)(const char *);
typedef int (*PFN_retain_network_instance)(const char *const *, size_t);
typedef int (*PFN_collect_network_infos)(KV *, size_t);
typedef void (*PFN_get_error_msg)(const char **);
typedef void (*PFN_free_string)(const char *);
typedef int (*PFN_session_open)(const char *, uint64_t *);
typedef int (*PFN_session_close)(uint64_t);
typedef int (*PFN_tcp_connect_submit)(uint64_t, DpSockAddr, uint64_t, uint64_t *);
typedef int (*PFN_tcp_bind_submit)(uint64_t, uint16_t, uint64_t, uint64_t *);
typedef int (*PFN_tcp_accept_submit)(uint64_t, uint64_t, uint64_t, uint64_t *);
typedef int (*PFN_tcp_read_submit)(uint64_t, uint64_t, uint32_t, uint64_t *);
typedef int (*PFN_tcp_write_submit)(uint64_t, uint64_t, const uint8_t *, uint32_t, uint64_t *);
typedef int (*PFN_udp_bind_submit)(uint64_t, uint16_t, uint64_t, uint64_t *);
typedef int (*PFN_udp_recv_submit)(uint64_t, uint64_t, uint32_t, uint64_t *);
typedef int (*PFN_udp_send_submit)(uint64_t, uint64_t, DpSockAddr, const uint8_t *, uint32_t, uint64_t *);
typedef int (*PFN_deadline_set)(uint64_t, uint64_t, uint32_t, uint64_t);
typedef int (*PFN_op_cancel)(uint64_t, uint64_t);
typedef int (*PFN_op_free)(uint64_t, uint64_t);
typedef int (*PFN_res_close)(uint64_t, uint64_t);
typedef int (*PFN_completion_wait)(uint64_t, uint64_t);
typedef int (*PFN_completion_drain)(uint64_t, DpCompletion *, uint32_t);
typedef int (*PFN_tcp_connect_take)(uint64_t, uint64_t, uint64_t *, DpSockAddr *, DpSockAddr *);
typedef int (*PFN_tcp_bind_take)(uint64_t, uint64_t, uint64_t *, DpSockAddr *);
typedef int (*PFN_tcp_accept_take)(uint64_t, uint64_t, uint64_t *, DpSockAddr *, DpSockAddr *);
typedef int (*PFN_tcp_read_take)(uint64_t, uint64_t, uint8_t *, uint32_t, uint32_t *, bool *);
typedef int (*PFN_tcp_write_take)(uint64_t, uint64_t, uint32_t *);
typedef int (*PFN_udp_bind_take)(uint64_t, uint64_t, uint64_t *, DpSockAddr *);
typedef int (*PFN_udp_recv_take)(uint64_t, uint64_t, uint8_t *, uint32_t, uint32_t *, DpSockAddr *, bool *);
typedef int (*PFN_udp_send_take)(uint64_t, uint64_t, uint32_t *);

struct FFI {
    void *h = nullptr;
    PFN_parse_config parse_config = nullptr;
    PFN_run_network_instance run_network_instance = nullptr;
    PFN_retain_network_instance retain_network_instance = nullptr;
    PFN_collect_network_infos collect_network_infos = nullptr;
    PFN_get_error_msg get_error_msg = nullptr;
    PFN_free_string free_string = nullptr;
    PFN_session_open session_open = nullptr;
    PFN_session_close session_close = nullptr;
    PFN_tcp_connect_submit tcp_connect_submit = nullptr;
    PFN_tcp_bind_submit tcp_bind_submit = nullptr;
    PFN_tcp_accept_submit tcp_accept_submit = nullptr;
    PFN_tcp_read_submit tcp_read_submit = nullptr;
    PFN_tcp_write_submit tcp_write_submit = nullptr;
    PFN_udp_bind_submit udp_bind_submit = nullptr;
    PFN_udp_recv_submit udp_recv_submit = nullptr;
    PFN_udp_send_submit udp_send_submit = nullptr;
    PFN_deadline_set deadline_set = nullptr;
    PFN_op_cancel op_cancel = nullptr;
    PFN_op_free op_free = nullptr;
    PFN_res_close res_close = nullptr;
    PFN_completion_wait completion_wait = nullptr;
    PFN_completion_drain completion_drain = nullptr;
    PFN_tcp_connect_take tcp_connect_take = nullptr;
    PFN_tcp_bind_take tcp_bind_take = nullptr;
    PFN_tcp_accept_take tcp_accept_take = nullptr;
    PFN_tcp_read_take tcp_read_take = nullptr;
    PFN_tcp_write_take tcp_write_take = nullptr;
    PFN_udp_bind_take udp_bind_take = nullptr;
    PFN_udp_recv_take udp_recv_take = nullptr;
    PFN_udp_send_take udp_send_take = nullptr;
};

static FFI f;
static std::atomic<bool> g_loaded{ false };
static std::string g_loadedPath;

template <typename T>
static T Sym(const char *name) {
#ifdef _WIN32
    FARPROC proc = GetProcAddress((HMODULE)f.h, name);
    void *p = nullptr;
    static_assert(sizeof(proc) == sizeof(p), "function and object pointers differ in size");
    memcpy(&p, &proc, sizeof(p));
    return reinterpret_cast<T>(p);
#else
    void *p = dlsym(f.h, name);
    return reinterpret_cast<T>(p);
#endif
}

#ifdef _WIN32
static std::wstring utf8_to_wide(const std::string &s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? (size_t)n : 0, L'\0');
    if (n > 0)
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    if (!w.empty() && w.back() == L'\0')
        w.pop_back();
    return w;
}
#endif

static void *open_library(const std::string &path) {
#ifdef _WIN32
    // LoadLibraryW: the game's folder may contain non-ASCII characters.
    return (void *)LoadLibraryW(utf8_to_wide(path).c_str());
#else
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

static void close_library(void *h) {
#ifdef _WIN32
    FreeLibrary((HMODULE)h);
#else
    dlclose(h);
#endif
}

static std::string library_name() {
#ifdef _WIN32
    return "easytier_ffi.dll";
#elif defined(__APPLE__)
    return "libeasytier_ffi.dylib";
#else
    return "libeasytier_ffi.so";
#endif
}

#if defined(__ANDROID__)
// The APK keeps libeasytier_ffi.so in the app's native library folder, beside the game's own
// library. A bare name in dlopen searches that folder through the app's namespace; if a device
// or a packaging change breaks that, the folder the game itself was loaded from is the fallback.
static std::string self_library_dir() {
    Dl_info info{};
    if (!dladdr(reinterpret_cast<const void *>(&self_library_dir), &info) || !info.dli_fname)
        return {};
    const std::string path(info.dli_fname);
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
}
#endif

static bool load_symbols() {
    f.parse_config = Sym<PFN_parse_config>("parse_config");
    f.run_network_instance = Sym<PFN_run_network_instance>("run_network_instance");
    f.retain_network_instance = Sym<PFN_retain_network_instance>("retain_network_instance");
    f.collect_network_infos = Sym<PFN_collect_network_infos>("collect_network_infos");
    f.get_error_msg = Sym<PFN_get_error_msg>("get_error_msg");
    f.free_string = Sym<PFN_free_string>("free_string");
    f.session_open = Sym<PFN_session_open>("data_plane_session_open");
    f.session_close = Sym<PFN_session_close>("data_plane_session_close");
    f.tcp_connect_submit = Sym<PFN_tcp_connect_submit>("data_plane_tcp_connect_submit");
    f.tcp_bind_submit = Sym<PFN_tcp_bind_submit>("data_plane_tcp_bind_submit");
    f.tcp_accept_submit = Sym<PFN_tcp_accept_submit>("data_plane_tcp_accept_submit");
    f.tcp_read_submit = Sym<PFN_tcp_read_submit>("data_plane_tcp_read_submit");
    f.tcp_write_submit = Sym<PFN_tcp_write_submit>("data_plane_tcp_write_submit");
    f.udp_bind_submit = Sym<PFN_udp_bind_submit>("data_plane_udp_bind_submit");
    f.udp_recv_submit = Sym<PFN_udp_recv_submit>("data_plane_udp_receive_submit");
    f.udp_send_submit = Sym<PFN_udp_send_submit>("data_plane_udp_send_submit");
    f.deadline_set = Sym<PFN_deadline_set>("data_plane_resource_deadline_set");
    f.op_cancel = Sym<PFN_op_cancel>("data_plane_operation_cancel");
    f.op_free = Sym<PFN_op_free>("data_plane_operation_free");
    f.res_close = Sym<PFN_res_close>("data_plane_resource_close");
    f.completion_wait = Sym<PFN_completion_wait>("data_plane_completion_wait");
    f.completion_drain = Sym<PFN_completion_drain>("data_plane_completion_drain");
    f.tcp_connect_take = Sym<PFN_tcp_connect_take>("data_plane_tcp_connect_result_take");
    f.tcp_bind_take = Sym<PFN_tcp_bind_take>("data_plane_tcp_bind_result_take");
    f.tcp_accept_take = Sym<PFN_tcp_accept_take>("data_plane_tcp_accept_result_take");
    f.tcp_read_take = Sym<PFN_tcp_read_take>("data_plane_tcp_read_result_take");
    f.tcp_write_take = Sym<PFN_tcp_write_take>("data_plane_tcp_write_result_take");
    f.udp_bind_take = Sym<PFN_udp_bind_take>("data_plane_udp_bind_result_take");
    f.udp_recv_take = Sym<PFN_udp_recv_take>("data_plane_udp_receive_result_take");
    f.udp_send_take = Sym<PFN_udp_send_take>("data_plane_udp_send_result_take");

    const bool ctlOk = f.parse_config && f.run_network_instance && f.collect_network_infos
        && f.get_error_msg && f.free_string;
    const bool dpOk = f.session_open && f.session_close && f.tcp_connect_submit
        && f.tcp_bind_submit && f.tcp_accept_submit && f.tcp_read_submit
        && f.tcp_write_submit && f.udp_bind_submit && f.udp_recv_submit
        && f.udp_send_submit && f.deadline_set && f.op_cancel && f.op_free
        && f.res_close && f.completion_wait && f.completion_drain
        && f.tcp_connect_take && f.tcp_bind_take && f.tcp_accept_take
        && f.tcp_read_take && f.tcp_write_take && f.udp_bind_take
        && f.udp_recv_take && f.udp_send_take;
    return ctlOk && dpOk;
}

bool Load(const char *dllPath, const char *searchDir) {
    if (g_loaded.load())
        return true;

    std::vector<std::string> candidates;
    if (dllPath && *dllPath)
        candidates.push_back(dllPath);
    if (searchDir && *searchDir) {
        std::string dir(searchDir);
        if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
            dir += '/';
        candidates.push_back(dir + library_name());
    }
    candidates.push_back(library_name());
#if defined(__ANDROID__)
    if (const std::string dir = self_library_dir(); !dir.empty())
        candidates.push_back(dir + library_name());
#endif
#ifdef _WIN32
    candidates.push_back("easytier_ffi.dll");
    candidates.push_back("easytier.dll");
    candidates.push_back("easytier-ffi.dll");
#endif

    for (const auto &path : candidates) {
        void *h = open_library(path);
        if (!h) {
            Log("load %s failed: %s", path.c_str(), last_load_error().c_str());
            continue;
        }
        f = FFI();
        f.h = h;
        if (!load_symbols()) {
            Log("missing required exports in %s (rebuild easytier-ffi with --features c-abi,ffi-dataplane)", path.c_str());
            close_library(h);
            f = FFI();
            continue;
        }
        g_loadedPath = path;
        Log("loaded: %s", path.c_str());
        g_loaded.store(true);
        return true;
    }
    return false;
}

bool IsLoaded() {
    return g_loaded.load();
}

std::string LoadedPath() {
    return g_loadedPath;
}

static std::string FfiLastError() {
    if (!g_loaded.load() || !f.get_error_msg)
        return "";
    const char *p = nullptr;
    f.get_error_msg(&p);
    if (!p)
        return "";
    std::string s = p;
    if (f.free_string)
        f.free_string(p);
    return s;
}

std::string LastFfiError() {
    return FfiLastError();
}

// ---------------- Address ----------------
static DpSockAddr ToNative(const Addr &a) {
    DpSockAddr n{};
    n.family = 4;
    n.port = a.port;
    memcpy(n.addr, a.ip, 4);
    return n;
}

static Addr FromNative(const DpSockAddr &n) {
    Addr a{};
    a.port = n.port;
    if (n.family == 4)
        memcpy(a.ip, n.addr, 4);
    return a;
}

Addr AddrFromString(const char *ip, uint16_t port) {
    Addr a{};
    a.port = port;
    unsigned x[4] = { 0, 0, 0, 0 };
    if (ip && sscanf(ip, "%u.%u.%u.%u", &x[0], &x[1], &x[2], &x[3]) == 4) {
        a.ip[0] = (uint8_t)x[0];
        a.ip[1] = (uint8_t)x[1];
        a.ip[2] = (uint8_t)x[2];
        a.ip[3] = (uint8_t)x[3];
    }
    return a;
}

std::string AddrToString(const Addr &a) {
    char b[32];
    snprintf(b, sizeof(b), "%u.%u.%u.%u:%u", a.ip[0], a.ip[1], a.ip[2], a.ip[3], (unsigned)a.port);
    return std::string(b);
}

const char *ErrText(int status) {
    if (status == kLocalWaitTimeout)
        return "WaitTimeout";
    switch (status < 0 ? -status : status) {
    case kOk: return "Ok";
    case kCancelled: return "Cancelled";
    case kDeadlineExceeded: return "DeadlineExceeded";
    case kInstanceStopped: return "InstanceStopped";
    case kHandleClosed: return "HandleClosed";
    case kNoOverlayRoute: return "NoOverlayRoute";
    case kPathNotReady: return "PathNotReady";
    case kAddressFamilyUnsupported: return "AddressFamilyUnsupported";
    case kAddressInUse: return "AddressInUse";
    case kConnectionRefused: return "ConnectionRefused";
    case kNetworkChanged: return "NetworkChanged";
    case kResourceLimit: return "ResourceLimit";
    case kIo: return "Io";
    case kBufferTooSmall: return "BufferTooSmall";
    case kNotLoaded: return "NotLoaded";
    case kSessionBusy: return "SessionBusy";
    case kNotFound: return "NotFound";
    default: return "Unknown";
    }
}

// ---------------- Control plane ----------------
int ParseConfig(const char *tomlConfig) {
    if (!g_loaded.load())
        return kNotLoaded;
    if (!tomlConfig || !*tomlConfig)
        return kIo;
    return f.parse_config(tomlConfig);
}

int RunNetworkInstance(const char *tomlConfig) {
    if (!g_loaded.load())
        return kNotLoaded;
    if (!tomlConfig || !*tomlConfig)
        return kIo;
    const int rc = f.run_network_instance(tomlConfig);
    if (rc != 0) {
        const std::string e = FfiLastError();
        if (!e.empty())
            Log("run_network_instance failed(%d): %s", rc, e.c_str());
    } else {
        Log("network instance started");
    }
    return rc;
}

int WaitInstanceReady(int timeoutMs, const std::atomic<bool> *stop) {
    if (!g_loaded.load())
        return kNotLoaded;
    for (int waited = 0; waited <= timeoutMs; waited += 500) {
        if (stop && stop->load(std::memory_order_relaxed))
            return kCancelled;
        KV kv[16];
        memset(kv, 0, sizeof(kv));
        const int n = f.collect_network_infos(kv, 16);
        if (n < 0)
            return kIo;
        bool ready = false;
        if (n > 0) {
            for (int i = 0; i < n && i < 16; i++) {
                if (kv[i].value && strstr(kv[i].value, "virtual_ipv4") && strstr(kv[i].value, "\"addr\":"))
                    ready = true;
                if (f.free_string) {
                    if (kv[i].key)
                        f.free_string(kv[i].key);
                    if (kv[i].value)
                        f.free_string(kv[i].value);
                }
            }
        }
        if (ready) {
            Log("instance ready (waited %d ms)", waited);
            return kOk;
        }
        if (waited % 5000 == 0 && waited > 0)
            Log("waiting for instance init... %d ms", waited);
        sleep_ms(500);
    }
    return kDeadlineExceeded;
}

int GetInstanceInfo(const char *instName, std::string *outJson) {
    if (outJson)
        outJson->clear();
    if (!g_loaded.load())
        return kNotLoaded;
    if (!f.collect_network_infos)
        return kIo;
    KV kv[16];
    memset(kv, 0, sizeof(kv));
    const int n = f.collect_network_infos(kv, 16);
    if (n < 0)
        return kIo;
    bool found = false;
    if (n > 0) {
        for (int i = 0; i < n && i < 16; i++) {
            if (!found && instName && kv[i].key && !strcmp(kv[i].key, instName) && kv[i].value) {
                if (outJson)
                    *outJson = kv[i].value;
                found = true;
            }
            if (f.free_string) {
                if (kv[i].key)
                    f.free_string(kv[i].key);
                if (kv[i].value)
                    f.free_string(kv[i].value);
            }
        }
    }
    return found ? kOk : kNotFound;
}

int StopAllInstances() {
    if (!g_loaded.load())
        return kNotLoaded;
    if (!f.retain_network_instance)
        return kOk;
    return f.retain_network_instance(nullptr, 0);
}

// ---------------- Data-plane session ----------------
static std::atomic<uint64_t> g_sess{ 0 };
static std::atomic<bool> g_dpStop{ false };
static std::mutex g_submitMtx; // submit+register vs drain+notify
static std::mutex g_mapMtx;
static std::unordered_map<uint64_t, struct OpWait *> g_ops;
static std::mutex g_asyncMtx;
static std::unordered_set<uint64_t> g_asyncOps;
static std::thread *g_compThread = nullptr;
static std::mutex g_sessionMtx;

struct OpWait {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    int status = 0;
};

static void NotifyOp(uint64_t op, int status) {
    OpWait *w = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mapMtx);
        auto it = g_ops.find(op);
        if (it == g_ops.end())
            return;
        w = it->second;
        g_ops.erase(it);
    }
    {
        std::lock_guard<std::mutex> lk(w->m);
        w->status = status;
        w->done = true;
    }
    w->cv.notify_all();
}

template <typename Submit>
static int SubmitLocked(Submit &&submit, uint64_t *opOut, OpWait *w) {
    std::lock_guard<std::mutex> lk(g_submitMtx);
    uint64_t op = 0;
    const int rc = submit(&op);
    if (rc != 0)
        return rc;
    *opOut = op;
    {
        std::lock_guard<std::mutex> lm(g_mapMtx);
        g_ops[op] = w;
    }
    return 0;
}

static int WaitOp(uint64_t op, OpWait *w, uint32_t waitMs) {
    bool done;
    {
        std::unique_lock<std::mutex> lk(w->m);
        if (w->cv.wait_for(lk, std::chrono::milliseconds(waitMs), [&] { return w->done; })) {
            done = true;
        } else {
            f.op_cancel(g_sess.load(), op); // a cancelled op completes with an error and notifies
            done = w->cv.wait_for(lk, std::chrono::milliseconds(5000), [&] { return w->done; });
        }
    }
    if (!done) {
        std::lock_guard<std::mutex> lm(g_mapMtx);
        g_ops.erase(op);
        return -kLocalWaitTimeout;
    }
    return w->status;
}

static bool IsAsyncOp(uint64_t op) {
    std::lock_guard<std::mutex> lk(g_asyncMtx);
    return g_asyncOps.erase(op) != 0;
}

static void CompletionLoop() {
    const uint64_t sess = g_sess.load();
    DpCompletion comps[64];
    while (!g_dpStop.load()) {
        const int rc = f.completion_wait(sess, 300);
        if (rc < 0) {
            Log("completion_wait error: %d", rc);
            sleep_ms(200);
            continue;
        }
        if (rc == 0)
            continue;
        const int n = f.completion_drain(sess, comps, 64);
        if (n <= 0)
            continue;
        std::lock_guard<std::mutex> lk(g_submitMtx);
        for (int i = 0; i < n; i++) {
            if (IsAsyncOp(comps[i].op_id)) {
                // Fire-and-forget send: the bytes were copied by submit, and the
                // operation is only waited on to be freed.
                f.op_free(sess, comps[i].op_id);
                continue;
            }
            NotifyOp(comps[i].op_id, comps[i].status);
        }
    }
}

static int Norm(int st) {
    return st < 0 ? -st : st;
}

int OpenSession(const char *instName, const std::atomic<bool> *stop) {
    if (!g_loaded.load())
        return kNotLoaded;
    if (!instName || !*instName)
        return kIo;
    std::lock_guard<std::mutex> lk(g_sessionMtx);
    if (g_sess.load() != 0)
        return kSessionBusy;
    int lastRc = 0;
    for (int i = 0; i < 60; i++) {
        if (stop && stop->load(std::memory_order_relaxed))
            return kCancelled;
        uint64_t s = 0;
        const int rc = f.session_open(instName, &s);
        if (rc == 0 && s != 0) {
            g_sess.store(s);
            g_dpStop.store(false);
            g_compThread = new std::thread(CompletionLoop);
            Log("data-plane session opened: %s", instName);
            return kOk;
        }
        lastRc = rc;
        if (i == 0)
            Log("open session failed (rc=%d), retrying...", rc);
        sleep_ms(500);
    }
    return lastRc != 0 ? Norm(lastRc) : kInstanceStopped;
}

void CloseSession() {
    std::lock_guard<std::mutex> lk(g_sessionMtx);
    if (!g_loaded.load())
        return;
    g_dpStop.store(true);
    if (g_compThread) {
        if (g_compThread->joinable())
            g_compThread->join();
        delete g_compThread;
        g_compThread = nullptr;
    }
    const uint64_t S = g_sess.exchange(0);
    if (S)
        f.session_close(S);
    Log("data-plane session closed");
}

bool SessionOpen() {
    return g_sess.load() != 0;
}

void Shutdown() {
    CloseSession();
    if (g_loaded.load()) {
        if (f.retain_network_instance) {
            const int rc = f.retain_network_instance(nullptr, 0);
            Log("retain_network_instance() = %d", rc);
        }
        void *h = f.h;
        f = FFI();
        g_loaded.store(false);
        g_loadedPath.clear();
        if (h)
            close_library(h);
        Log("unloaded");
    }
}

// ---------------- Internal operation wrappers ----------------
static int OpTcpListen(uint64_t S, uint16_t port, uint64_t *outListener, DpSockAddr *outLocal) {
    *outListener = 0;
    OpWait w;
    uint64_t op = 0;
    int rc = SubmitLocked([&](uint64_t *o) { return f.tcp_bind_submit(S, port, 10000, o); }, &op, &w);
    if (rc != 0)
        return Norm(rc);
    const int st = WaitOp(op, &w, 30000);
    if (st != 0) {
        f.op_free(S, op);
        return Norm(st);
    }
    uint64_t lst = 0;
    DpSockAddr la;
    rc = f.tcp_bind_take(S, op, &lst, &la);
    if (rc != 0) {
        f.op_free(S, op);
        return Norm(rc);
    }
    *outListener = lst;
    if (outLocal)
        *outLocal = la;
    return kOk;
}

static int OpTcpAccept(uint64_t S, uint64_t listener, uint32_t timeoutMs, uint64_t *outStream, DpSockAddr *outPeer) {
    *outStream = 0;
    OpWait w;
    uint64_t op = 0;
    int rc = SubmitLocked([&](uint64_t *o) { return f.tcp_accept_submit(S, listener, (uint64_t)timeoutMs, o); }, &op, &w);
    if (rc != 0)
        return Norm(rc);
    const int st = WaitOp(op, &w, timeoutMs + 20000);
    if (st != 0) {
        f.op_free(S, op);
        return Norm(st);
    }
    uint64_t s = 0;
    DpSockAddr la, pa;
    rc = f.tcp_accept_take(S, op, &s, &la, &pa);
    if (rc != 0) {
        f.op_free(S, op);
        return Norm(rc);
    }
    *outStream = s;
    if (outPeer)
        *outPeer = pa;
    return kOk;
}

static int OpTcpConnect(uint64_t S, const DpSockAddr &peer, uint32_t timeoutMs,
    uint64_t *outStream, DpSockAddr *outLocal, DpSockAddr *outPeer) {
    *outStream = 0;
    OpWait w;
    uint64_t op = 0;
    int rc = SubmitLocked([&](uint64_t *o) { return f.tcp_connect_submit(S, peer, (uint64_t)timeoutMs, o); }, &op, &w);
    if (rc != 0)
        return Norm(rc);
    const int st = WaitOp(op, &w, timeoutMs + 20000);
    if (st != 0) {
        f.op_free(S, op);
        return Norm(st);
    }
    uint64_t s = 0;
    DpSockAddr la, pa;
    rc = f.tcp_connect_take(S, op, &s, &la, &pa);
    if (rc != 0) {
        f.op_free(S, op);
        return Norm(rc);
    }
    *outStream = s;
    if (outLocal)
        *outLocal = la;
    if (outPeer)
        *outPeer = pa;
    return kOk;
}

static int OpTcpRead(uint64_t S, uint64_t stream, void *buf, uint32_t cap,
    uint32_t *outLen, bool *outEof, uint32_t timeoutMs) {
    *outLen = 0;
    *outEof = false;
    f.deadline_set(S, stream, 1 /* read */, timeoutMs);
    OpWait w;
    uint64_t op = 0;
    int rc = SubmitLocked([&](uint64_t *o) { return f.tcp_read_submit(S, stream, cap, o); }, &op, &w);
    if (rc != 0)
        return Norm(rc);
    const int st = WaitOp(op, &w, timeoutMs + 20000);
    if (st != 0) {
        f.op_free(S, op);
        return Norm(st);
    }
    uint32_t len = 0;
    bool eof = false;
    rc = f.tcp_read_take(S, op, (uint8_t *)buf, cap, &len, &eof);
    if (rc != 0) {
        f.op_free(S, op);
        return Norm(rc);
    }
    *outLen = len;
    *outEof = eof;
    return kOk;
}

static int OpTcpWrite(uint64_t S, uint64_t stream, const void *data, uint32_t len,
    uint32_t *outWrote, uint32_t timeoutMs) {
    *outWrote = 0;
    f.deadline_set(S, stream, 2 /* write */, timeoutMs);
    OpWait w;
    uint64_t op = 0;
    int rc = SubmitLocked([&](uint64_t *o) { return f.tcp_write_submit(S, stream, (const uint8_t *)data, len, o); }, &op, &w);
    if (rc != 0)
        return Norm(rc);
    const int st = WaitOp(op, &w, timeoutMs + 20000);
    if (st != 0) {
        f.op_free(S, op);
        return Norm(st);
    }
    uint32_t wrote = 0;
    rc = f.tcp_write_take(S, op, &wrote);
    if (rc != 0) {
        f.op_free(S, op);
        return Norm(rc);
    }
    *outWrote = wrote;
    return kOk;
}

static int OpUdpBind(uint64_t S, uint16_t port, uint64_t *outSocket, DpSockAddr *outLocal) {
    *outSocket = 0;
    OpWait w;
    uint64_t op = 0;
    int rc = SubmitLocked([&](uint64_t *o) { return f.udp_bind_submit(S, port, 10000, o); }, &op, &w);
    if (rc != 0)
        return Norm(rc);
    const int st = WaitOp(op, &w, 30000);
    if (st != 0) {
        f.op_free(S, op);
        return Norm(st);
    }
    uint64_t sock = 0;
    DpSockAddr la;
    rc = f.udp_bind_take(S, op, &sock, &la);
    if (rc != 0) {
        f.op_free(S, op);
        return Norm(rc);
    }
    *outSocket = sock;
    if (outLocal)
        *outLocal = la;
    return kOk;
}

static int OpUdpRecv(uint64_t S, uint64_t sock, void *buf, uint32_t cap,
    uint32_t *outLen, DpSockAddr *outFrom, uint32_t timeoutMs) {
    *outLen = 0;
    f.deadline_set(S, sock, 1 /* read */, timeoutMs);
    OpWait w;
    uint64_t op = 0;
    const uint64_t t0 = steady_ms();
    int rc = SubmitLocked([&](uint64_t *o) { return f.udp_recv_submit(S, sock, cap, o); }, &op, &w);
    if (rc != 0)
        return Norm(rc);
    const int st = WaitOp(op, &w, timeoutMs + 20000);
    if (st != 0) {
        f.op_free(S, op);
        const uint64_t el = steady_ms() - t0;
        if (el < timeoutMs / 2) {
            static std::atomic<int> quick{ 0 };
            const int qn = quick.fetch_add(1) + 1;
            if (qn <= 3 || qn % 20 == 0)
                Log("UDP receive fast-fail (%llu ms < timeout %u ms) status=%d (error, not timeout)",
                    (unsigned long long)el, (unsigned)timeoutMs, st);
        }
        return Norm(st);
    }
    uint32_t len = 0;
    DpSockAddr from;
    bool trunc = false;
    rc = f.udp_recv_take(S, op, (uint8_t *)buf, cap, &len, &from, &trunc);
    if (rc != 0) {
        f.op_free(S, op);
        return Norm(rc);
    }
    *outLen = len;
    if (outFrom)
        *outFrom = from;
    return kOk;
}

static int OpUdpSend(uint64_t S, uint64_t sock, const DpSockAddr &to, const void *data,
    uint32_t len, uint32_t timeoutMs) {
    f.deadline_set(S, sock, 2 /* write */, timeoutMs);
    OpWait w;
    uint64_t op = 0;
    int rc = SubmitLocked([&](uint64_t *o) { return f.udp_send_submit(S, sock, to, (const uint8_t *)data, len, o); }, &op, &w);
    if (rc != 0)
        return Norm(rc);
    const int st = WaitOp(op, &w, timeoutMs + 20000);
    if (st != 0) {
        f.op_free(S, op);
        return Norm(st);
    }
    uint32_t sent = 0;
    rc = f.udp_send_take(S, op, &sent);
    if (rc != 0) {
        f.op_free(S, op);
        return Norm(rc);
    }
    if (sent != len) {
        Log("UDP send wrote %u/%u bytes", (unsigned)sent, (unsigned)len);
        return kIo;
    }
    return kOk;
}

// ---------------- Public API ----------------
int TcpListen(uint16_t port, uint64_t *outListener, Addr *outLocal) {
    if (outListener)
        *outListener = 0;
    if (!g_loaded.load())
        return kNotLoaded;
    const uint64_t S = g_sess.load();
    if (!S)
        return kHandleClosed;
    DpSockAddr la;
    const int st = OpTcpListen(S, port, outListener, &la);
    if (st == kOk && outLocal)
        *outLocal = FromNative(la);
    return st;
}

int TcpAccept(uint64_t listener, uint32_t timeoutMs, uint64_t *outStream, Addr *outPeer) {
    if (outStream)
        *outStream = 0;
    if (!g_loaded.load())
        return kNotLoaded;
    const uint64_t S = g_sess.load();
    if (!S)
        return kHandleClosed;
    DpSockAddr pa;
    const int st = OpTcpAccept(S, listener, timeoutMs, outStream, &pa);
    if (st == kOk && outPeer)
        *outPeer = FromNative(pa);
    return st;
}

int TcpConnect(const Addr &peer, uint32_t timeoutMs, uint64_t *outStream, Addr *outLocal) {
    if (outStream)
        *outStream = 0;
    if (!g_loaded.load())
        return kNotLoaded;
    const uint64_t S = g_sess.load();
    if (!S)
        return kHandleClosed;
    DpSockAddr la, pa;
    const int st = OpTcpConnect(S, ToNative(peer), timeoutMs, outStream, &la, &pa);
    if (st == kOk && outLocal)
        *outLocal = FromNative(la);
    return st;
}

int TcpRead(uint64_t stream, void *buf, uint32_t cap, uint32_t *outLen, bool *outEof, uint32_t timeoutMs) {
    if (outLen)
        *outLen = 0;
    if (outEof)
        *outEof = false;
    if (!g_loaded.load())
        return kNotLoaded;
    const uint64_t S = g_sess.load();
    if (!S)
        return kHandleClosed;
    return OpTcpRead(S, stream, buf, cap, outLen, outEof, timeoutMs);
}

int TcpWriteAll(uint64_t stream, const void *data, uint32_t len, uint32_t timeoutMs) {
    if (!g_loaded.load())
        return kNotLoaded;
    const uint64_t S = g_sess.load();
    if (!S)
        return kHandleClosed;
    const uint8_t *b = (const uint8_t *)data;
    while (len > 0) {
        uint32_t wrote = 0;
        const int st = OpTcpWrite(S, stream, b, len, &wrote, timeoutMs);
        if (st != kOk)
            return st;
        if (wrote == 0)
            return kIo;
        b += wrote;
        len -= wrote;
    }
    return kOk;
}

int UdpBind(uint16_t port, uint64_t *outSocket, Addr *outLocal) {
    if (outSocket)
        *outSocket = 0;
    if (!g_loaded.load())
        return kNotLoaded;
    const uint64_t S = g_sess.load();
    if (!S)
        return kHandleClosed;
    DpSockAddr la;
    const int st = OpUdpBind(S, port, outSocket, &la);
    if (st == kOk && outLocal)
        *outLocal = FromNative(la);
    return st;
}

int UdpRecvFrom(uint64_t sock, void *buf, uint32_t cap, uint32_t *outLen, Addr *outFrom, uint32_t timeoutMs) {
    if (outLen)
        *outLen = 0;
    if (!g_loaded.load())
        return kNotLoaded;
    const uint64_t S = g_sess.load();
    if (!S)
        return kHandleClosed;
    DpSockAddr from;
    const int st = OpUdpRecv(S, sock, buf, cap, outLen, &from, timeoutMs);
    if (st == kOk && outFrom)
        *outFrom = FromNative(from);
    return st;
}

int UdpSendTo(uint64_t sock, const Addr &to, const void *data, uint32_t len, uint32_t timeoutMs) {
    if (!g_loaded.load())
        return kNotLoaded;
    const uint64_t S = g_sess.load();
    if (!S)
        return kHandleClosed;
    return OpUdpSend(S, sock, ToNative(to), data, len, timeoutMs);
}

int UdpSendToAsync(uint64_t sock, const Addr &to, const void *data, uint32_t len) {
    if (!g_loaded.load())
        return kNotLoaded;
    const uint64_t S = g_sess.load();
    if (!S)
        return kHandleClosed;
    // A write deadline is persistent on the resource; 5 s is enough for a
    // game datagram and keeps a dead route from pinning the queue forever.
    f.deadline_set(S, sock, 2 /* write */, 5000);
    std::lock_guard<std::mutex> lk(g_submitMtx);
    uint64_t op = 0;
    const int rc = f.udp_send_submit(S, sock, ToNative(to), (const uint8_t *)data, len, &op);
    if (rc != 0)
        return Norm(rc);
    {
        std::lock_guard<std::mutex> la(g_asyncMtx);
        g_asyncOps.insert(op);
    }
    return kOk;
}

void CloseResource(uint64_t handle) {
    if (!handle || !g_loaded.load())
        return;
    const uint64_t S = g_sess.load();
    if (S)
        f.res_close(S, handle);
}

} // namespace etdp
