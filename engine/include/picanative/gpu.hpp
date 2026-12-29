#pragma once

#include <webgpu/webgpu_cpp.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// The WebGPU device the engine draws with (Dawn: D3D12 or Vulkan on
// Windows, Vulkan on Android), set up as Aurora sets it up.
namespace picanative::gpu {

struct Context {
  wgpu::Instance instance;
  wgpu::Adapter adapter;
  wgpu::Device device;
  wgpu::Queue queue;
  std::string adapter_name;
  wgpu::BackendType backend = wgpu::BackendType::Undefined;
  bool etc2 = false; // it reads ETC2 textures
  bool threads = false; // it may be called from several at once
};

// A device without a window, for tools and tests. backend Undefined lets
// Dawn choose.
bool create(Context& context, std::string& error, wgpu::BackendType backend = wgpu::BackendType::Undefined);

// Where the compiled shaders are kept between runs.
std::filesystem::path cache_dir();

// While one lives, the threads this thread starts give way to the game's: phones have two to four fast cores.
// The threads started so (the shader compilers) keep to the processor's slow cores while a game runs, where it has both
// kinds: on the fast ones they slowed the game, which is not kept waiting for a shader. Everywhere before it starts
void compilers_aside(bool aside);

struct LowPriorityThreads {
  LowPriorityThreads();
  ~LowPriorityThreads();
};

// Waits for a future of the instance (map, request, work done).
bool wait(Context& context, wgpu::Future future);

// Copies a GPU buffer back to the CPU and waits for it.
std::vector<uint8_t> read_back(Context& context, const wgpu::Buffer& buffer, uint64_t size);

// Runs `scope` with an error scope around it, returning the validation
// error message, or an empty string.
template <typename F>
std::string checked(Context& context, F&& scope) {
  context.device.PushErrorScope(wgpu::ErrorFilter::Validation);
  scope();
  std::string message;
  wait(context, context.device.PopErrorScope(wgpu::CallbackMode::WaitAnyOnly,
                                             [&](wgpu::PopErrorScopeStatus, wgpu::ErrorType type, wgpu::StringView text) {
                                               if (type != wgpu::ErrorType::NoError)
                                                 message = std::string(text.data, text.length);
                                             }));
  return message;
}

} // namespace picanative::gpu
