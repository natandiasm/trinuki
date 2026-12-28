#pragma once

// What a pn_engine is, shared by the C interface and the window.
#include "picanative/api.h"
#include "picanative/gpu.hpp"
#include "picanative/renderer.hpp"

#include <memory>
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

struct pn_engine {
  picanative::HostMemory memory;
  picanative::gpu::Context gpu;
  std::unique_ptr<picanative::Renderer> renderer;
  // Taken by every call: the host's GPU thread, its main loop and the thread that presents all come here. Recursive: a
  // native operation or the pending hook may call back from inside a command list.
  std::recursive_mutex lock;
  pn_engine(pn_map_fn map, void* user) : memory(map, user) {}
};

// a register program (pn_run_program's words) kept by the engine
struct pn_operation {
  std::vector<uint32_t> words;
};

namespace picanative {
using Hold = std::lock_guard<std::recursive_mutex>;
}
