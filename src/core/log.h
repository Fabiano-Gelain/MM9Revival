#pragma once

#include <cstdint>

namespace core::log {

// Opens the log at `path` (UTF-16), first renaming an existing one to <name>.prev.log so the
// session before a crash-and-restart survives. Safe to call more than once (later calls are ignored).
void init(const wchar_t* path);
void shutdown();
void write(const char* fmt, ...);
bool is_open();

// True at most once per `interval_ms` for a given call site counter (rate-limited light lines).
bool allow(uint32_t& last_tick, uint32_t interval_ms);

}  // namespace core::log

#define CORE_LOG(...) ::core::log::write(__VA_ARGS__)

// Logs at most once per interval_ms from this call site.
#define CORE_LOG_RATE(interval_ms, ...)                                            \
  do {                                                                             \
    static uint32_t core_log_last_ = 0;                                            \
    if (::core::log::allow(core_log_last_, (interval_ms))) CORE_LOG(__VA_ARGS__); \
  } while (0)
