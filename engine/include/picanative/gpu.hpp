#pragma once

#include <webgpu/webgpu_cpp.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// The WebGPU device the engine draws with (Dawn: D3D12 or Vulkan on
// Windows, Vulkan on Android), set up as Aurora sets it up.
namespace picanative::gpu {

// What goes to the GPU, in the order it is given, handed to the driver by a thread of its own: the console's GPU worked
// while the game went on, and a game that waits for its lists would wait for the driver too (half of the engine's time).
// Everything a job needs is its own: the bytes copied, or taken whole (give). One thread in all where the device cannot
// be called from several, or with PN_SEND_HERE=1.
class Queue {
public:
  Queue();
  ~Queue();
  Queue(const Queue&) = delete;
  Queue& operator=(const Queue&) = delete;
  void start(wgpu::Queue queue, bool thread);
  void Submit(size_t count, const wgpu::CommandBuffer* commands);
  void WriteBuffer(const wgpu::Buffer& to, uint64_t offset, const void* bytes, size_t size);
  void WriteTexture(const wgpu::TexelCopyTextureInfo* to, const void* bytes, size_t size,
                    const wgpu::TexelCopyBufferLayout* layout, const wgpu::Extent3D* extent);
  // the bytes themselves, not a copy: `bytes` is left empty, with the room of an earlier one
  void give(const wgpu::Buffer& to, std::vector<uint8_t>& bytes);
  // run once all before it was handed over; it must not take the engine's lock. The job's number
  uint64_t after(std::function<void(const wgpu::Queue&)> run);
  bool done(uint64_t job) const;
  void settle(uint64_t job = UINT64_MAX); // waits until that job, or all so far, was handed over
  double busy() const; // seconds the thread worked, so far

private:
  struct Sender;
  std::unique_ptr<Sender> sender_;
  wgpu::Queue queue_;
};

struct Context {
  wgpu::Instance instance;
  wgpu::Adapter adapter;
  wgpu::Device device;
  Queue queue;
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
// This thread kept to the fast cores, where there are two or more, as the host keeps the game's
void keep_to_fast_cores();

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
