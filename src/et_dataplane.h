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
// EasyTier FFI (data-plane ABI v3) C++ wrapper, single-session synchronous version.
//
// This is a cross-platform adaptation of the wrapper contributed with ss-delta's
// EasyTier integration. The FFI is loaded at run time so the emulator does not
// need a link-time dependency on the Rust cdylib.
//
// Usage:
//   etdp::Load(nullptr, exe_dir);            // finds easytier_ffi.dll next to the executable
//   etdp::ParseConfig(toml);
//   etdp::RunNetworkInstance(toml);
//   etdp::WaitInstanceReady(30000);
//   etdp::OpenSession("ss-delta");
//   uint64_t sock = 0; etdp::UdpBind(3658, &sock);
//   etdp::UdpSendTo(sock, addr, data, len);
//   ...
//   etdp::Shutdown();
//
// Practical notes (measured by the original integration):
//   - connect success does not mean the peer has a service; do an application-level
//     handshake and drop the connection after 3-5 s without a reply;
//   - a peer that exits is not notified: use heartbeats and timeouts;
//   - keep datagrams <= 1200 bytes to avoid fragmentation;
//   - during the first seconds of an instance operations may return
//     kInstanceStopped: treat it as retryable;
//   - GetInstanceInfo/WaitInstanceReady are synchronous RPCs: do not poll them at
//     a high frequency.
//
// The data-plane ABI is documented in EasyTier's
// easytier-contrib/easytier-ffi/DATA_PLANE_ABI.md.
//

#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace etdp {

// ---------------- Address ----------------
// ip is in dotted order (ip[0] is the first octet), port is host order.
struct Addr {
    uint8_t ip[4];
    uint16_t port;
};

inline Addr MakeAddr(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port) {
    Addr r{};
    r.ip[0] = a;
    r.ip[1] = b;
    r.ip[2] = c;
    r.ip[3] = d;
    r.port = port;
    return r;
}

Addr AddrFromString(const char *ip, uint16_t port); // all zero when it does not parse
std::string AddrToString(const Addr &a);

// ---------------- Error codes ----------------
// >0 matches Rust's DataPlaneErrorKind; 9000+ are local to this wrapper.
enum Err {
    kOk = 0,
    kCancelled = 1,
    kDeadlineExceeded = 2, ///< timeout ("no data this time" for accept/read/recv)
    kInstanceStopped = 3, ///< instance is starting/stopped (retryable at startup)
    kHandleClosed = 4,
    kNoOverlayRoute = 5, ///< no route (peer offline)
    kPathNotReady = 6,
    kAddressFamilyUnsupported = 7,
    kAddressInUse = 8,
    kConnectionRefused = 9, ///< peer has no listener
    kNetworkChanged = 10,
    kResourceLimit = 11,
    kIo = 12,
    kBufferTooSmall = 13,
    // ---- local to this wrapper ----
    kNotLoaded = 9001, ///< Load has not succeeded
    kSessionBusy = 9002, ///< a session is already open
    kNotFound = 9003, ///< instance not found
    kLocalWaitTimeout = 9999, ///< local wait fallback (operation was cancelled)
};

const char *ErrText(int status); // also accepts the negative submit form

// ---------------- Lifecycle ----------------
// dllPath: an explicit path, or nullptr. searchDir: the executable's folder, or
// nullptr. The loader tries dllPath, <searchDir>/<library>, then the bare name.
bool Load(const char *dllPath, const char *searchDir = nullptr);
bool IsLoaded();
void SetLogCallback(void (*cb)(const char *line)); // nullptr restores the log
std::string LastFfiError(); // text of the last control-plane error
std::string LoadedPath(); // path of the loaded library, for diagnostics
void Shutdown(); // close the session, stop all instances, unload

// ---------------- Control plane ----------------
int ParseConfig(const char *tomlConfig); // validation only, 0 = ok
int RunNetworkInstance(const char *tomlConfig); // start an instance, 0 = ok
// Wait until the instance info contains virtual_ipv4. stop, when not null, lets
// the caller abort the wait (returns kCancelled).
int WaitInstanceReady(int timeoutMs, const std::atomic<bool> *stop = nullptr);
int GetInstanceInfo(const char *instName, std::string *outJson);
int StopAllInstances(); // retain(nullptr, 0)

// ---------------- Data-plane session (one per process) ----------------
int OpenSession(const char *instName, const std::atomic<bool> *stop = nullptr); // 0 = ok (retries for up to 30 s)
void CloseSession(); // idempotent
bool SessionOpen();

// ---------------- TCP ----------------
int TcpListen(uint16_t port, uint64_t *outListener, Addr *outLocal = nullptr);
int TcpAccept(uint64_t listener, uint32_t timeoutMs, uint64_t *outStream, Addr *outPeer = nullptr);
int TcpConnect(const Addr &peer, uint32_t timeoutMs, uint64_t *outStream, Addr *outLocal = nullptr);
int TcpRead(uint64_t stream, void *buf, uint32_t cap, uint32_t *outLen, bool *outEof, uint32_t timeoutMs);
int TcpWriteAll(uint64_t stream, const void *data, uint32_t len, uint32_t timeoutMs = 15000);

// ---------------- UDP ----------------
int UdpBind(uint16_t port /* 0 = ephemeral */, uint64_t *outSocket, Addr *outLocal = nullptr);
int UdpRecvFrom(uint64_t sock, void *buf, uint32_t cap, uint32_t *outLen, Addr *outFrom, uint32_t timeoutMs);
// 0 = datagram received; kDeadlineExceeded = timeout.
int UdpSendTo(uint64_t sock, const Addr &to, const void *data, uint32_t len, uint32_t timeoutMs = 10000);
// Fire-and-forget: the bytes are copied by the FFI before submit returns. The
// operation is freed by the completion thread. Use this from a packet loop so a
// dead peer cannot stall the sender.
int UdpSendToAsync(uint64_t sock, const Addr &to, const void *data, uint32_t len);

// ---------------- Resources ----------------
void CloseResource(uint64_t handle); // listener/stream/socket, idempotent

} // namespace etdp
