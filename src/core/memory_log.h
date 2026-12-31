#pragma once

#include <cstdint>

namespace core::memory_log {

struct Sample {
  uint32_t private_mb;       // committed private bytes
  uint32_t virtual_used_mb;  // user address space in use (reserved + committed)
  uint32_t largest_free_mb;  // largest free block: what a big allocation can still get
};

Sample sample();

// Logs a sample every interval_ms from its own thread, and the session peak at stop().
void start(uint32_t interval_ms);
void stop();

}  // namespace core::memory_log
