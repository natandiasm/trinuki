#include "picanative/gpu.hpp"
#include "picanative/workers.hpp"

#include <dawn/native/DawnNative.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <algorithm>
#include <mutex>
#include <pthread.h>
#include <sched.h>
#include <set>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace picanative::gpu {

// Dawn's cache of compiled shaders and pipelines, one file per key, kept
// between runs: a pipeline compiles once per machine. PICANATIVE_CACHE_DIR, or
// %LOCALAPPDATA%/picanative/cache (./picanative-cache elsewhere).
std::filesystem::path cache_dir() {
  if (const char* dir = std::getenv("PICANATIVE_CACHE_DIR")) return dir;
  if (const char* local = std::getenv("LOCALAPPDATA")) return std::filesystem::path(local) / "picanative" / "cache";
  return "picanative-cache";
}

namespace {

std::filesystem::path cache_file(const void* key, size_t size) {
  // two FNV-1a hashes of the key, for a name of 128 bits
  uint64_t a = 0xCBF29CE484222325ull, b = 0x84222325CBF29CE4ull;
  const auto* bytes = static_cast<const uint8_t*>(key);
  for (size_t i = 0; i < size; ++i) {
    a = (a ^ bytes[i]) * 0x100000001B3ull;
    b = (b ^ bytes[i]) * 0x100000001B3ull + 0x9E3779B97F4A7C15ull;
  }
  char name[40];
  std::snprintf(name, sizeof name, "%016llx%016llx", static_cast<unsigned long long>(a),
                static_cast<unsigned long long>(b));
  return cache_dir() / name;
}

size_t load_cached(const void* key, size_t key_size, void* value, size_t value_size, void*) {
  std::ifstream in(cache_file(key, key_size), std::ios::binary | std::ios::ate);
  if (!in) return 0;
  const size_t size = static_cast<size_t>(in.tellg());
  if (!value || value_size < size) return size; // Dawn asks the size first
  in.seekg(0);
  in.read(static_cast<char*>(value), static_cast<std::streamsize>(size));
  return in ? size : 0;
}

void store_cached(const void* key, size_t key_size, const void* value, size_t value_size, void*) {
  std::error_code error;
  std::filesystem::create_directories(cache_dir(), error);
  const std::filesystem::path path = cache_file(key, key_size), part = path.string() + "." + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id())) + ".part";
  {
    std::ofstream out(part, std::ios::binary);
    out.write(static_cast<const char*>(value), static_cast<std::streamsize>(value_size));
    if (!out) return;
  }
  std::filesystem::rename(part, path, error); // whole files only, even if two threads store at once
}

} // namespace

bool wait(Context& context, wgpu::Future future) { return context.queue.wait(context.instance, future, UINT64_MAX); }

bool create(Context& context, std::string& error, wgpu::BackendType backend) {
  const std::array features{wgpu::InstanceFeatureName::TimedWaitAny};
  wgpu::InstanceDescriptor instance_descriptor{};
  dawn::native::DawnInstanceDescriptor ours{};
  if (!std::getenv("PN_DAWN_POOL")) ours.platform = platform(), instance_descriptor.nextInChain = &ours; // set: Dawn's own threads, to compare
  instance_descriptor.requiredFeatureCount = features.size();
  instance_descriptor.requiredFeatures = features.data();
  context.instance = wgpu::CreateInstance(&instance_descriptor);
  if (!context.instance) {
    error = "cannot create a WebGPU instance";
    return false;
  }

  wgpu::RequestAdapterOptions options{};
  options.powerPreference = wgpu::PowerPreference::HighPerformance;
  options.backendType = backend;
#if defined(__ANDROID__)
  // left to choose, Dawn may take its Null backend, which draws nothing, over a Vulkan device it ranks low
  if (backend == wgpu::BackendType::Undefined) options.backendType = wgpu::BackendType::Vulkan;
#endif
  wait(context, context.instance.RequestAdapter(
                    &options, wgpu::CallbackMode::WaitAnyOnly,
                    [&](wgpu::RequestAdapterStatus status, wgpu::Adapter adapter, wgpu::StringView message) {
                      if (status == wgpu::RequestAdapterStatus::Success) {
                        context.adapter = std::move(adapter);
                      } else {
                        error = std::string(std::string_view(message));
                      }
                    }));
  if (!context.adapter) {
    error = "no usable GPU driver (Vulkan 1.1 is needed)" + (error.empty() ? "" : ": " + error);
    return false;
  }
  wgpu::AdapterInfo info;
  context.adapter.GetInfo(&info);
  context.adapter_name = std::string(info.device.data, info.device.length);
  context.backend = info.backendType;

  if (context.backend == wgpu::BackendType::Null && backend != wgpu::BackendType::Null) {
    error = "no usable GPU driver (Vulkan 1.1 is needed)";
    return false;
  }

  // depth and stencil the engine copies to and from the game's memory
  std::vector<wgpu::FeatureName> features_wanted;
  if (context.adapter.HasFeature(wgpu::FeatureName::Depth32FloatStencil8))
    features_wanted.push_back(wgpu::FeatureName::Depth32FloatStencil8);
  if (context.adapter.HasFeature(wgpu::FeatureName::ImplicitDeviceSynchronization)) // PN_ONE_THREAD=1: not used
    if (!std::getenv("PN_ONE_THREAD")) features_wanted.push_back(wgpu::FeatureName::ImplicitDeviceSynchronization), context.threads = true;
  if (context.adapter.HasFeature(wgpu::FeatureName::TextureCompressionETC2)) // PN_NO_ETC2=1: not used
    if (!std::getenv("PN_NO_ETC2")) features_wanted.push_back(wgpu::FeatureName::TextureCompressionETC2), context.etc2 = true;
  if (std::getenv("PN_LIGHT_CYCLE") && context.adapter.HasFeature(wgpu::FeatureName::ShaderF16)) // a test's
    features_wanted.push_back(wgpu::FeatureName::ShaderF16);
  if (std::getenv("PN_LOG_SLOW") && context.adapter.HasFeature(wgpu::FeatureName::TimestampQuery))
    features_wanted.push_back(wgpu::FeatureName::TimestampQuery);
  // as Aurora sets Dawn up: DXC rather than FXC, no bounds checks added to
  // every array access (our shaders index many arrays), and the shader cache
  wgpu::DawnCacheDeviceDescriptor cache{};
  cache.loadDataFunction = load_cached;
  cache.storeDataFunction = store_cached;
  // skip_validation: Dawn checks every call (most of the time spent encoding draws); the engine's calls are
  // checked when PN_VALIDATE is set (to look for a mistake), not in a game
  const bool validate = std::getenv("PN_VALIDATE") != nullptr;
  const std::array toggles{"use_dxc", "disable_robustness", "disable_symbol_renaming", "skip_validation"};
  wgpu::DawnTogglesDescriptor toggles_descriptor{};
  toggles_descriptor.nextInChain = &cache;
  toggles_descriptor.enabledToggleCount = validate ? toggles.size() - 1 : toggles.size();
  toggles_descriptor.enabledToggles = toggles.data();
  // The words made for the driver looked over again, for each shader: a third to a half of the work besides the driver's
  const std::array off{"enable_spirv_validation"};
  toggles_descriptor.disabledToggleCount = validate ? 0 : off.size();
  toggles_descriptor.disabledToggles = off.data();
  wgpu::DeviceDescriptor device_descriptor{};
  device_descriptor.nextInChain = &toggles_descriptor;
  device_descriptor.requiredFeatureCount = features_wanted.size();
  device_descriptor.requiredFeatures = features_wanted.data();
  device_descriptor.SetUncapturedErrorCallback(
      [](const wgpu::Device&, wgpu::ErrorType type, wgpu::StringView message) {
        std::fprintf(stderr, "WebGPU error %d: %.*s\n", static_cast<int>(type), static_cast<int>(std::string_view(message).size()),
                     message.data ? message.data : "");
      });
  device_descriptor.SetDeviceLostCallback(
      wgpu::CallbackMode::AllowSpontaneous, [](const wgpu::Device&, wgpu::DeviceLostReason reason, wgpu::StringView message) {
        if (reason != wgpu::DeviceLostReason::Destroyed)
          std::fprintf(stderr, "WebGPU device lost: %.*s\n", static_cast<int>(std::string_view(message).size()), message.data ? message.data : "");
      });
  wait(context, context.adapter.RequestDevice(
                    &device_descriptor, wgpu::CallbackMode::WaitAnyOnly,
                    [&](wgpu::RequestDeviceStatus status, wgpu::Device device, wgpu::StringView message) {
                      if (status == wgpu::RequestDeviceStatus::Success) {
                        context.device = std::move(device);
                      } else {
                        error = std::string(std::string_view(message));
                      }
                    }));
  if (!context.device) {
    if (error.empty()) error = "cannot create a GPU device";
    return false;
  }
  context.queue.start(context.device, context.threads);
  return true;
}

Held Rooms::hold(Bytes& bytes) {
  const size_t room = bytes.size() + bytes.size() / 8;
  auto* kept = new Bytes(std::move(bytes));
  Held held(kept, [spare = spare_](Bytes* done) {
    {
      const std::lock_guard lock(spare->lock);
      if (spare->rooms.size() < 4 && done->capacity() <= 4u << 20) spare->rooms.push_back(std::move(*done));
    }
    delete done;
  });
  bytes = {};
  {
    const std::lock_guard lock(spare_->lock);
    if (!spare_->rooms.empty()) bytes = std::move(spare_->rooms.back()), spare_->rooms.pop_back();
  }
  bytes.clear();
  bytes.reserve(room);
  return held;
}

void Queue::start(const wgpu::Device& device, bool threads) {
  device_ = device, queue_ = device.GetQueue(), threads_ = threads && !std::getenv("PN_NO_SENDER");
  deferred_ = threads_ && !std::getenv("PN_ENCODE_HERE");
}

Queue::~Queue() {
  settle();
  {
    const std::lock_guard held(lock_);
    end_ = true;
  }
  asked_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void Queue::Submit(const Commands& commands) {
  if (deferred()) return void(add({.commands = commands}));
  const wgpu::CommandEncoder encoder = device_.CreateCommandEncoder();
  commands->replay(device_, encoder), commands->clear();
  later([finished = encoder.Finish(), this](const wgpu::Queue& queue) { queue.Submit(1, &finished), ++submits_; });
}

void Queue::write(const wgpu::Buffer& buffer, uint64_t offset, Held bytes) { add({.buffer = buffer, .offset = offset, .bytes = std::move(bytes)}); }

uint64_t Queue::later(std::function<void(const wgpu::Queue&)> work) { return add({.other = std::move(work)}); }

uint64_t Queue::add(Work work) {
  if (!threads_) return take(work), send(), 0;
  uint64_t number;
  {
    std::unique_lock held(lock_);
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    if (left_.load() >= most()) {
      kept_ = false, ++waiting_, asked_.notify_one();
      done_.wait(held, [&] { return left_.load() < most(); });
      --waiting_;
    }
    work_.push_back(std::move(work)), ++left_, number = ++asked_for_;
    if (kept_) return number;
  }
  asked_.notify_one();
  return number;
}

void Queue::take(Work& work) {
  if (work.commands) {
    if (!open_) open_ = device_.CreateCommandEncoder();
    work.commands->replay(device_, open_), work.commands->uses(open_uses_), work.commands->clear();
  } else if (work.buffer) {
    // what the submit being made reads there is what was there before
    if (!work.unused && open_uses_.count(work.buffer.Get())) send();
    if (!work.bytes->empty()) queue_.WriteBuffer(work.buffer, work.offset, work.bytes->data(), (work.bytes->size() + 3) & ~size_t{3});
  } else {
    send(), work.other(queue_);
  }
  work = {};
}

void Queue::send() {
  if (!open_) return;
  const wgpu::CommandBuffer commands = open_.Finish();
  open_ = nullptr, open_uses_.clear();
  queue_.Submit(1, &commands), ++submits_;
}

void Queue::when_idle(std::function<void()> work) {
  if (!threads_) return work();
  {
    const std::lock_guard held(lock_);
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    idle_.push_back(std::move(work));
  }
  asked_.notify_one();
}

wgpu::Buffer Stock::take(Context& g, const wgpu::BufferDescriptor& d) {
  if (!g.queue.threaded() || d.mappedAtCreation) return g.device.CreateBuffer(&d);
  constexpr size_t kKept = 3;                 // of a kind
  constexpr uint64_t kMostBytes = 32u << 20;  // of all
  const std::pair<uint64_t, uint64_t> key{d.size, static_cast<uint64_t>(d.usage)};
  wgpu::Buffer made;
  std::vector<wgpu::Buffer> unused; // let go of after the lock (that takes the device's)
  bool ask = false;
  {
    const std::lock_guard held(lock_);
    if (++takes_ % 1024 == 0) // those of kinds no longer asked for
      for (auto it = kinds_.begin(); it != kinds_.end();) {
        Kind& k = it->second;
        if (!k.lately && !k.asked) {
          held_bytes_ -= it->first.first * k.ready.size();
          for (wgpu::Buffer& b : k.ready) unused.push_back(std::move(b));
          it = kinds_.erase(it);
          continue;
        }
        k.lately = 0, ++it;
      }
    Kind& k = kinds_[key];
    ++k.taken, ++k.lately;
    if (!k.ready.empty()) made = std::move(k.ready.back()), k.ready.pop_back(), held_bytes_ -= d.size;
    // (made again when one or none is left: the thread woken less often)
    if (k.taken >= 2 && !k.asked && k.ready.size() <= 1 && held_bytes_ + d.size * kKept <= kMostBytes) k.asked = ask = true;
  }
  if (ask)
    g.queue.when_idle([this, &device = g.device, key] {
      wgpu::BufferDescriptor bd{};
      bd.size = key.first, bd.usage = static_cast<wgpu::BufferUsage>(key.second);
      for (;;) {
        {
          const std::lock_guard held(lock_);
          Kind& k = kinds_[key];
          if (k.ready.size() >= kKept || held_bytes_ + bd.size > kMostBytes) {
            k.asked = false;
            return;
          }
        }
        wgpu::Buffer b = device.CreateBuffer(&bd);
        const std::lock_guard held(lock_);
        kinds_[key].ready.push_back(std::move(b)), held_bytes_ += bd.size;
      }
    });
  return made ? made : g.device.CreateBuffer(&d);
}

void Queue::keep(bool on) {
  if (!threads_ || (on && deferred())) return; // (nothing of Dawn's is asked for by the one asking then)
  {
    const std::lock_guard held(lock_);
    kept_ = on;
  }
  if (!on) asked_.notify_one();
}

bool Queue::reached(uint64_t number) {
  const std::lock_guard held(lock_);
  return done_so_far_ >= number;
}

Queue::Mapping Queue::map(const wgpu::Buffer& buffer, uint64_t size) {
  Mapping m{std::make_shared<wgpu::Future>()};
  m.number = later([buffer, size, future = m.future](const wgpu::Queue&) {
    *future = buffer.MapAsync(wgpu::MapMode::Read, 0, size, wgpu::CallbackMode::WaitAnyOnly, [](wgpu::MapAsyncStatus, wgpu::StringView) {});
  });
  return m;
}

void Queue::settle() { settle(UINT64_MAX); }

void Queue::settle(uint64_t number) {
  if (left_.load(std::memory_order_acquire) == 0) return;
  const auto from = std::chrono::steady_clock::now();
  std::unique_lock held(lock_);
  number = std::min(number, asked_for_);
  if (done_so_far_ >= number) return;
  if (std::exchange(kept_, false)) asked_.notify_one();
  ++waiting_, asked_.notify_one();
  done_.wait(held, [&] { return done_so_far_ >= number; }); // (others go on asking for more)
  --waiting_;
  waited_.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - from).count(), std::memory_order_relaxed);
}

void Queue::run() {
#if defined(__linux__)
  // ahead of the compilers and level with nobody the game waits for; on any core, not only those of the thread that
  // started it (the host keeps that one to the fast ones)
  setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), -7);
  prctl(PR_SET_NAME, "gpu-sender");
  cpu_set_t every;
  CPU_ZERO(&every);
  for (long i = 0, n = std::min<long>(sysconf(_SC_NPROCESSORS_CONF), CPU_SETSIZE); i < n; ++i) CPU_SET(i, &every);
  sched_setaffinity(0, sizeof every, &every);
#endif
  size_t taken = 0; // in the submit being made: not done yet
  const auto work_at = [&](std::unique_lock<std::mutex>& held, auto&& what) {
    held.unlock();
    const auto from = std::chrono::steady_clock::now();
    {
      const std::lock_guard working(running_);
      what();
    }
    aside_.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - from).count(), std::memory_order_relaxed);
    held.lock();
    if (open_) return;
    left_ -= taken, done_so_far_ += taken, taken = 0;
    done_.notify_all();
  };
  std::unique_lock held(lock_);
  for (;;) {
    if (taken) { // a submit not sent yet waits a little for more, unless someone waits for it
      const auto more = [&] { return end_ || waiting_ || (!kept_ && !work_.empty()); };
      if (!asked_.wait_for(held, std::chrono::microseconds(1500), more) || work_.empty() || kept_) {
        work_at(held, [&] { send(); });
        continue;
      }
    }
    asked_.wait(held, [&] { return end_ || (!kept_ && (!work_.empty() || !idle_.empty())); });
    if (work_.empty() && (end_ || kept_)) return;
    if (work_.empty()) { // (none of it waited for)
      auto work = std::move(idle_.front());
      idle_.pop_front();
      held.unlock();
      work(), work = nullptr;
      held.lock();
      continue;
    }
    Work work = std::move(work_.front());
    work_.pop_front(), ++taken;
    work_at(held, [&] {
      take(work);
      if (!deferred()) send();
    });
  }
}

bool Queue::wait(const wgpu::Instance& instance, const wgpu::Future& future, uint64_t most) {
  if (!threads_) return instance.WaitAny(future, most) == wgpu::WaitStatus::Success;
  const auto from = std::chrono::steady_clock::now();
  for (int turn = 0;; ++turn) {
    if (alone([&] { return instance.WaitAny(future, 0) == wgpu::WaitStatus::Success; })) return true;
    if (most != UINT64_MAX && std::chrono::steady_clock::now() - from >= std::chrono::nanoseconds(most)) return false;
    if (turn < 20) std::this_thread::yield();
    else std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
}

std::vector<uint8_t> read_back(Context& context, const wgpu::Buffer& buffer, uint64_t size) {
  wgpu::BufferDescriptor descriptor{};
  descriptor.size = (size + 3) & ~uint64_t{3};
  descriptor.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead;
  const wgpu::Buffer staging = context.device.CreateBuffer(&descriptor);
  const Encoder encoder;
  encoder.CopyBufferToBuffer(buffer, 0, staging, 0, descriptor.size);
  context.queue.Submit(encoder.Finish()), context.queue.settle();
  std::vector<uint8_t> out(size);
  bool mapped = false;
  wait(context, context.queue.alone([&] {
         return staging.MapAsync(wgpu::MapMode::Read, 0, descriptor.size, wgpu::CallbackMode::WaitAnyOnly,
                                 [&](wgpu::MapAsyncStatus status, wgpu::StringView) { mapped = status == wgpu::MapAsyncStatus::Success; });
       }));
  if (mapped) {
    std::memcpy(out.data(), staging.GetConstMappedRange(0, descriptor.size), size);
    staging.Unmap();
  }
  return out;
}

#ifndef PN_CPU_FOLDER
#define PN_CPU_FOLDER "/sys/devices/system/cpu" // another for a test
#endif

namespace {
thread_local bool low_priority = false;

#if defined(__linux__)
struct Compilers {
  std::mutex lock;
  std::set<pid_t> threads;
  bool aside = false;
  cpu_set_t every, slow;
  bool both = false; // the processor has slow cores enough
  uint64_t ran = 0, waited = 0; // nanoseconds, of the threads that are gone
  // what a thread ran, and what it was ready to and had no core for
  static std::pair<uint64_t, uint64_t> spent(pid_t thread) {
    std::ifstream in("/proc/self/task/" + std::to_string(thread) + "/schedstat");
    std::pair<uint64_t, uint64_t> of{};
    in >> of.first >> of.second;
    return of;
  }

  Compilers() {
    std::vector<long> speeds;
    for (int core = 0; core < CPU_SETSIZE; ++core) {
      std::ifstream in(PN_CPU_FOLDER "/cpu" + std::to_string(core) + "/cpufreq/cpuinfo_max_freq");
      long speed = 0;
      if (!(in >> speed)) break;
      speeds.push_back(speed);
    }
    CPU_ZERO(&every);
    CPU_ZERO(&slow);
    if (speeds.empty()) return;
    const auto [low, high] = std::minmax_element(speeds.begin(), speeds.end());
    for (size_t core = 0; core < speeds.size(); ++core) {
      CPU_SET(core, &every);
      if (speeds[core] <= *low + (*high - *low) / 4) CPU_SET(core, &slow); // the host keeps the game to the others
    }
    both = CPU_COUNT(&slow) >= 3 && CPU_COUNT(&slow) < CPU_COUNT(&every);
  }
  void place(pid_t thread) const { sched_setaffinity(thread, sizeof every, aside ? &slow : &every); }
};
Compilers& compilers() {
  static auto* all = new Compilers; // the threads may outlive the library's own end
  return *all;
}
#endif
} // namespace

void compilers_aside(bool aside) {
#if defined(__linux__)
  Compilers& c = compilers();
  const std::lock_guard held(c.lock);
  if (!c.both || c.aside == aside) return;
  c.aside = aside;
  for (const pid_t thread : c.threads) c.place(thread);
#endif
}

CompilersTime compilers_time() {
  CompilersTime all;
#if defined(__linux__)
  Compilers& c = compilers();
  const std::lock_guard held(c.lock);
  uint64_t ran = c.ran, waited = c.waited;
  for (const pid_t thread : c.threads) {
    const auto [r, w] = c.spent(thread);
    ran += r, waited += w;
  }
  all = {static_cast<double>(ran) * 1e-9, static_cast<double>(waited) * 1e-9, c.threads.size()};
#endif
  return all;
}

LowPriorityThreads::LowPriorityThreads() { low_priority = true; }
LowPriorityThreads::~LowPriorityThreads() { low_priority = false; }

} // namespace picanative::gpu

#if defined(__linux__)
// Every thread started inside this library passes here (-Wl,--wrap=pthread_create): Dawn makes the ones that compile
// pipelines itself, with the priority of the thread that asked, and has no setting for it.
extern "C" int __real_pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
extern "C" int __wrap_pthread_create(pthread_t* thread, const pthread_attr_t* attributes, void* (*run)(void*), void* user) {
  if (!picanative::gpu::low_priority) return __real_pthread_create(thread, attributes, run, user);
  struct Start {
    void* (*run)(void*);
    void* user;
  };
  auto* start = new Start{run, user};
  const int result = __real_pthread_create(thread, attributes, [](void* given) -> void* {
    const Start s = *static_cast<Start*>(given);
    delete static_cast<Start*>(given);
    const auto self = static_cast<pid_t>(syscall(SYS_gettid));
    setpriority(PRIO_PROCESS, static_cast<id_t>(self), 19);
    auto& c = picanative::gpu::compilers();
    {
      const std::lock_guard held(c.lock);
      c.threads.insert(self);
      if (c.both) c.place(self);
    }
    void* result = s.run(s.user);
    {
      const auto [ran, waited] = c.spent(self);
      const std::lock_guard held(c.lock);
      c.threads.erase(self), c.ran += ran, c.waited += waited;
    }
    return result;
  }, start);
  if (result != 0) delete start;
  return result;
}
#endif
