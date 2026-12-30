#pragma once

// What a pn_engine is, shared by the C interface and the window.
#include "picanative/api.h"
#include "picanative/gpu.hpp"
#include "picanative/renderer.hpp"

#include <memory>
#include <atomic>
#include <string>
#include <utility>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>

namespace picanative {

class HostMemory final : public Memory {
public:
  HostMemory(pn_map_fn map, void* user) : map_(map), user_(user) {}
  uint8_t* map(uint32_t address, uint32_t size) override { return map_(user_, address, size); }

private:
  pn_map_fn map_;
  void* user_;
};

} // namespace picanative

namespace picanative {
// What was drawn or written since the window was last asked whether there is anything new (pn_window_changed), read
// without the engine: a request is at work with it for milliseconds
struct Written {
  void add(uint32_t from, uint64_t size) {
    const std::lock_guard held(lock);
    if (ranges.size() >= 64) all = true, ranges.clear();
    if (!all) ranges.emplace_back(from, from + size);
  }
  // whether that has any of these addresses; forgotten then
  bool take(const uint32_t (&at)[4]) {
    const std::lock_guard held(lock);
    bool any = std::exchange(all, false);
    for (const auto& [from, to] : ranges)
      for (uint32_t a : at) any |= a && a >= from && a < to;
    ranges.clear();
    return any;
  }
  std::mutex lock;
  std::vector<std::pair<uint32_t, uint64_t>> ranges;
  bool all = false;
};
}

struct pn_engine {
  picanative::HostMemory memory;
  picanative::gpu::Context gpu;
  std::unique_ptr<picanative::Renderer> renderer;
  // Taken by every call: the host's GPU thread, its main loop and the thread that presents all come here. Recursive: a
  // native operation or the pending hook may call back from inside a command list.
  std::recursive_mutex lock;
  pn_engine(pn_map_fn map, void* user) : memory(map, user) {}
  picanative::Written written;
};

// a register program (pn_run_program's words) kept by the engine
struct pn_operation {
  std::vector<uint32_t> words;
};

namespace picanative {

// The engine held for a call. How long the others waited for the thread that shows the pictures is counted: the game
// stands still meanwhile (told every ten seconds with PN_LOG_SLOW)
struct Hold {
  static inline std::atomic<int64_t> waited{0}, longest{0}; // nanoseconds
  static inline thread_local bool showing = false;
  explicit Hold(std::recursive_mutex& m) : lock(m, std::try_to_lock) {
    if (lock.owns_lock()) return;
    const auto from = std::chrono::steady_clock::now();
    lock.lock();
    if (showing) return;
    const int64_t took = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - from).count();
    waited.fetch_add(took, std::memory_order_relaxed);
    if (took > longest.load(std::memory_order_relaxed)) longest.store(took, std::memory_order_relaxed);
  }
  std::unique_lock<std::recursive_mutex> lock;
};
}
