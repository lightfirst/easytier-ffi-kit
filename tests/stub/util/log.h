#pragma once
// Stub of Vita3K's util/log.h for the host unit tests.
#include <cstdio>

#define LOG_TRACE(...) ((void)0)
#define LOG_DEBUG(...) ((void)0)
#define LOG_INFO(...) do { std::fprintf(stderr, "INFO: "); } while (0)
#define LOG_WARN(...) do { std::fprintf(stderr, "WARN: "); } while (0)
#define LOG_ERROR(...) do { std::fprintf(stderr, "ERROR: "); } while (0)
#define LOG_CRITICAL(...) do { std::fprintf(stderr, "CRIT: "); } while (0)

#define LOG_INFO_ONCE(...) LOG_INFO(__VA_ARGS__)
#define LOG_WARN_ONCE(...) LOG_WARN(__VA_ARGS__)
#define LOG_ERROR_ONCE(...) LOG_ERROR(__VA_ARGS__)
