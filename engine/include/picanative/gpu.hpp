#pragma once

#include "picanative/commands.hpp"

#include <webgpu/webgpu_cpp.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// The WebGPU device the engine draws with (Dawn: D3D12 or Vulkan on
// Windows, Vulkan on Android), set up as Aurora sets it up.
namespace picanative::gpu {

// Bytes given away, read by whoever holds them (the queue's thread, the pictures in between) for as long as they do. Their
// room then comes back for the next: half a megabyte a picture asked of the system each time, it had to be cleared first.
// Bytes that are not cleared as they are added: what goes there is written over at once (an arena, a block of uniforms),
// and clearing it first was a twentieth of what a draw cost the processor
template <typename T> struct Unset : std::allocator<T> {
  template <typename U> struct rebind { using other = Unset<U>; };
  Unset() = default;
  template <typename U> Unset(const Unset<U>&) noexcept {}
  template <typename U> void construct(U* at) noexcept { ::new (static_cast<void*>(at)) U; }
  template <typename U, typename... A> void construct(U* at, A&&... a) { ::new (static_cast<void*>(at)) U(std::forward<A>(a)...); }
};
using Bytes = std::vector<uint8_t, Unset<uint8_t>>;
using Held = std::shared_ptr<const Bytes>;
class Rooms {
public:
  Held hold(Bytes& bytes); // `bytes` is left empty, with as much room again
private:
  struct Spare {
    std::mutex lock;
    std::vector<Bytes> rooms;
  };
  std::shared_ptr<Spare> spare_ = std::make_shared<Spare>();
};

// The device's queue, its work handed over by a thread of its own where the device takes several: a driver's part in a
// picture's draws and the copies of what they read are half of what a picture costs the engine, and the game waits for the
// engine. Everything goes in the order it was asked for; settle() waits until all asked for so far is with the driver,
// which a map or a large write into something in use asks for first. PN_NO_SENDER=1: all of it at once, as before.
//
// That thread gives Dawn the commands as well (commands.hpp), several lists as one submit where nothing written between
// them is read by those before. PN_ENCODE_HERE=1: the one that wrote them down does, each list a submit.
class Queue {
public:
  Queue() = default;
  Queue(Queue&&) = delete;
  ~Queue();
  void start(const wgpu::Device& device, bool threads);

  // its number, for reached() and settle()
  uint64_t later(std::function<void(const wgpu::Queue&)> work);
  bool reached(uint64_t number); // done, and all asked for before it
  void settle(uint64_t number);  // until it is: what was asked for since goes on by itself
  // a buffer mapped to be read once what was asked for so far is done, without waiting for any of it
  struct Mapping {
    std::shared_ptr<wgpu::Future> future; // the thread's until `number` is reached
    uint64_t number = 0;
  };
  Mapping map(const wgpu::Buffer& buffer, uint64_t size);
  // done by the thread when it has nothing else to do: not waited for by settle(), nor ever by the one asking
  void when_idle(std::function<void()> work);
  bool threaded() const { return threads_; }
  void settle();
  // while one lives, what is asked for is kept: the thread, at work on the first of it, would have the device to itself
  // each time the one asking needs it for the rest. (Anything that waits for the queue lets it go before.)
  struct Together {
    Queue& queue;
    explicit Together(Queue& q) : queue(q) { queue.keep(true); }
    ~Together() { queue.keep(false); }
  };
  void Submit(const Commands& commands);
  // bytes given away, into a buffer
  void write(const wgpu::Buffer& buffer, uint64_t offset, Held bytes);
  void WriteBuffer(const wgpu::Buffer& buffer, uint64_t offset, const void* data, size_t size) {
    if (aside(size)) return void(add({.buffer = buffer, .offset = offset, .bytes = copy(data, size)}));
    settle(), queue_.WriteBuffer(buffer, offset, data, size);
  }
  void WriteTexture(const wgpu::TexelCopyTextureInfo* to, const void* data, size_t size, const wgpu::TexelCopyBufferLayout* layout, const wgpu::Extent3D* extent) {
    if (aside(size))
      return void(later([to = *to, layout = *layout, extent = *extent, held = copy(data, size)](const wgpu::Queue& queue) { queue.WriteTexture(&to, held->data(), held->size(), &layout, &extent); }));
    settle(), queue_.WriteTexture(to, data, size, layout, extent);
  }
  template <typename Mode, typename F> wgpu::Future OnSubmittedWorkDone(Mode mode, F&& done) {
    settle();
    return alone([&] { return queue_.OnSubmittedWorkDone(mode, std::forward<F>(done)); });
  }
  // what makes or looks at one of Dawn's events of the queue (a buffer's MapAsync, a wait), done while the thread does
  // nothing with the device: such an event, its work come to an end on the thread as another asked after it, was let go
  // twice (the crashes of v0.1.122 and v0.1.141)
  template <typename F> auto alone(F&& ask) {
    if (!threads_) return ask();
    const std::lock_guard held(running_);
    return ask();
  }
  // a future waited for so, between the thread's works: `most` nanoseconds at most
  bool wait(const wgpu::Instance& instance, const wgpu::Future& future, uint64_t most);
  // `ask` (true or false) while the thread does nothing with the device; false at once if it is at work. Dawn's events of the
  // queue, asked after on one thread while the other's work came to them, were let go twice (a crash, v0.1.122)
  template <typename F> bool between(F&& ask) {
    if (!threads_) return ask();
    const std::unique_lock alone(running_, std::try_to_lock);
    return alone.owns_lock() && ask();
  }
  // for what nothing handed over before can be using: new buffers, or parts of one never written yet
  void write_unused(const wgpu::Buffer& buffer, uint64_t offset, const void* data, size_t size) {
    if (deferred() && size <= kCopied) return void(add({.buffer = buffer, .offset = offset, .bytes = copy(data, size), .unused = true}));
    queue_.WriteBuffer(buffer, offset, data, size);
  }
  // commands given to Dawn by the thread
  bool deferred() const { return deferred_; }
  uint64_t submits() const { return submits_.load(std::memory_order_relaxed); } // so far
  double aside() const { return aside_.load(std::memory_order_relaxed) * 1e-9; } // seconds of work done there
  double waited() const { return waited_.load(std::memory_order_relaxed) * 1e-9; } // and waited for by others

private:
  struct Work {
    std::function<void(const wgpu::Queue&)> other; // or:
    Commands commands;                             // or:
    wgpu::Buffer buffer;
    uint64_t offset = 0;
    Held bytes;
    bool unused = false; // nothing asked for before reads there
  };
  static constexpr size_t kMost = 6, kMostDeferred = 48; // on the way
  static constexpr size_t kCopied = 4u << 20;            // a larger write is waited with
  size_t most() const { return deferred() ? kMostDeferred : kMost; }
  // a write of this size taken along rather than waited with
  bool aside(size_t size) const { return deferred() ? size <= kCopied : size <= 256u << 10 && left_.load(std::memory_order_acquire) != 0; }
  static Held copy(const void* data, size_t size) { return std::make_shared<const Bytes>(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size); }
  uint64_t add(Work work);
  void take(Work& work); // the thread's: done, or put in the submit it is making
  void send();           // that submit, if any
  void run();
  void keep(bool on);
  wgpu::Queue queue_;
  bool threads_ = false, end_ = false, kept_ = false;
  std::thread thread_;
  std::mutex lock_, running_; // running_: held while it works
  std::condition_variable asked_, done_;
  std::deque<Work> work_;
  int waiting_ = 0; // for the thread, now
  wgpu::Device device_;
  // the submit being made, the thread's alone: its commands, and the buffers they use
  wgpu::CommandEncoder open_;
  std::unordered_set<void*> open_uses_;
  bool deferred_ = false;
  std::atomic<uint64_t> submits_{0};
  std::deque<std::function<void()>> idle_;
  std::atomic<size_t> left_{0}; // asked for and not done
  uint64_t asked_for_ = 0, done_so_far_ = 0;
  std::atomic<int64_t> aside_{0}, waited_{0};
};

struct Context;

// Buffers made ahead by the queue's thread, between its work: making one takes the device's lock, which that thread
// holds for much of the time while it sends work to the GPU, and the thread that records the game's lists otherwise
// waited for it at each buffer (a fifth of its time, Luigi's Mansion 2 on a Snapdragon 695). Only of the kinds asked for
// again and again; a new buffer, as if made then
class Stock {
public:
  wgpu::Buffer take(Context& g, const wgpu::BufferDescriptor& d);

private:
  struct Kind {
    std::vector<wgpu::Buffer> ready;
    uint32_t taken = 0, lately = 0; // lately: since the last look over them all
    bool asked = false;
  };
  std::mutex lock_;
  std::map<std::pair<uint64_t, uint64_t>, Kind> kinds_;
  uint64_t held_bytes_ = 0;
  uint32_t takes_ = 0;
};

struct Context {
  wgpu::Instance instance;
  wgpu::Adapter adapter;
  wgpu::Device device;
  Stock stock; // (before the queue: its thread, which fills it, ends first)
  Queue queue;
  std::string adapter_name;
  wgpu::BackendType backend = wgpu::BackendType::Undefined;
  bool etc2 = false; // it reads ETC2 textures
  bool threads = false; // it may be called from several at once
  // a pipeline's first group's layout, asked of Dawn once (that takes the device's lock)
  template <typename P> const wgpu::BindGroupLayout& layout(const P& pipeline) {
    auto& [kept, of] = layouts_[pipeline.Get()];
    if (!of) kept = std::shared_ptr<const void>(std::make_shared<P>(pipeline)), of = pipeline.GetBindGroupLayout(0);
    return of;
  }

private:
  std::unordered_map<const void*, std::pair<std::shared_ptr<const void>, wgpu::BindGroupLayout>> layouts_;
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
// so far, of the threads that compile: running, and ready to run with no core for them
struct CompilersTime {
  double ran = 0, waited = 0; // seconds
  size_t threads = 0;
};
CompilersTime compilers_time();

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
