#pragma once
// Stub of util/net_utils.h for the host unit tests.
#include <cstdint>
#include <functional>

namespace net_utils {
using OnlineAddressProvider = std::function<bool(uint32_t &, uint32_t &)>;
inline void set_online_address_provider(OnlineAddressProvider) {}
} // namespace net_utils
