#include "picanative/gpu.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

#if defined(__linux__)
#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace picanative::gpu {

namespace {
constexpr size_t kSubmits = 24;          // on the way: two of a game's pictures or so. More, and who gives them waits
constexpr size_t kBytes = size_t{32} << 20;
constexpr size_t kSpares = 4, kSpareBytes = size_t{4} << 20;
} // namespace

struct Queue::Sender {
  struct Job {
    wgpu::Buffer buffer;
    uint64_t offset = 0;
    std::vector<uint8_t> bytes;
    wgpu::TexelCopyTextureInfo texture;
    wgpu::TexelCopyBufferLayout layout;
    wgpu::Extent3D extent;
    wgpu::CommandBuffer commands;
    std::function<void(const wgpu::Queue&)> run;
  };

  explicit Sender(wgpu::Queue to) : queue(std::move(to)), thread([this] { work(); }) {}
  ~Sender() {
    {
      const std::lock_guard held(lock);
      leaving = true;
    }
    wake.notify_one();
    thread.join();
  }

  uint64_t add(Job&& job) {
    // a write waits for the submit that needs it: one waking for them all
    const bool starts = job.commands || job.run;
    uint64_t number;
    {
      std::unique_lock held(lock);
      if (submits >= kSubmits || bytes >= kBytes) {
        if (sleeping) wake.notify_one();
        idle.wait(held, [&] { return submits < kSubmits / 2 && bytes < kBytes / 2; });
      }
      bytes += job.bytes.size(), submits += job.commands != nullptr, runs += job.run != nullptr;
      jobs.push_back(std::move(job));
      number = ++given;
      if (!sleeping || (!starts && bytes < kBytes / 4)) return number;
    }
    wake.notify_one();
    return number;
  }

  void settle(uint64_t number) {
    std::unique_lock held(lock);
    number = std::min(number, given);
    if (handed.load(std::memory_order_relaxed) >= number) return;
    pushed = true;
    if (sleeping) wake.notify_one();
    idle.wait(held, [&] { return handed.load(std::memory_order_relaxed) >= number; });
  }

  std::vector<uint8_t> spare() {
    const std::lock_guard held(lock);
    if (spares.empty()) return {};
    std::vector<uint8_t> one = std::move(spares.back());
    spares.pop_back();
    return one;
  }

  void work() {
#if defined(__linux__)
    pthread_setname_np(pthread_self(), "pn-sender");
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), -6); // refused where it may not: as the others then
    keep_to_fast_cores();
#endif
    std::unique_lock held(lock);
    for (;;) {
      if (jobs.empty() || !(started() || leaving)) {
        if (leaving && jobs.empty()) return;
        sleeping = true;
        wake.wait(held, [&] { return leaving || (!jobs.empty() && started()); });
        sleeping = false;
        continue;
      }
      Job job = std::move(jobs.front());
      jobs.pop_front();
      held.unlock();
      const auto from = std::chrono::steady_clock::now();
      if (job.commands) queue.Submit(1, &job.commands);
      else if (job.run) job.run(queue);
      else if (job.buffer) queue.WriteBuffer(job.buffer, job.offset, job.bytes.data(), job.bytes.size());
      else queue.WriteTexture(&job.texture, job.bytes.data(), job.bytes.size(), &job.layout, &job.extent);
      const bool sent = job.commands != nullptr, ran = job.run != nullptr;
      std::vector<uint8_t> used = std::move(job.bytes);
      const size_t size = used.size();
      job = {}; // the last hold of a buffer or a texture may be this one: let go outside the lock
      worked.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - from).count(), std::memory_order_relaxed);
      used.clear();
      held.lock();
      bytes -= size, submits -= sent, runs -= ran;
      if (spares.size() < kSpares && used.capacity() >= 4096 && used.capacity() <= kSpareBytes) spares.push_back(std::move(used));
      handed.store(handed.load(std::memory_order_relaxed) + 1, std::memory_order_release);
      if (handed.load(std::memory_order_relaxed) == given) pushed = false;
      idle.notify_all();
    }
  }
  // something to send, not writes alone (they wait for what needs them)
  bool started() const { return pushed || submits > 0 || runs > 0 || bytes >= kBytes / 4; }

  wgpu::Queue queue;
  std::mutex lock;
  std::condition_variable wake, idle;
  std::deque<Job> jobs;
  std::vector<std::vector<uint8_t>> spares;
  size_t bytes = 0, submits = 0, runs = 0;
  uint64_t given = 0;
  std::atomic<uint64_t> handed{0};
  std::atomic<int64_t> worked{0};
  bool sleeping = false, leaving = false, pushed = false;
  std::thread thread; // the last: it uses the others
};

Queue::Queue() = default;
Queue::~Queue() = default;

void Queue::start(wgpu::Queue queue, bool thread) {
  sender_ = nullptr;
  queue_ = std::move(queue);
  if (thread && !std::getenv("PN_SEND_HERE")) sender_ = std::make_unique<Sender>(queue_);
}

void Queue::Submit(size_t count, const wgpu::CommandBuffer* commands) {
  if (!sender_) return queue_.Submit(count, commands);
  for (size_t i = 0; i < count; ++i) {
    Sender::Job job;
    job.commands = commands[i];
    sender_->add(std::move(job));
  }
}

void Queue::WriteBuffer(const wgpu::Buffer& to, uint64_t offset, const void* bytes, size_t size) {
  if (!sender_) return queue_.WriteBuffer(to, offset, bytes, size);
  Sender::Job job;
  job.buffer = to, job.offset = offset;
  const auto* from = static_cast<const uint8_t*>(bytes);
  job.bytes.assign(from, from + size);
  sender_->add(std::move(job));
}

void Queue::give(const wgpu::Buffer& to, std::vector<uint8_t>& bytes) {
  if (!sender_) return queue_.WriteBuffer(to, 0, bytes.data(), bytes.size()), bytes.clear();
  Sender::Job job;
  job.buffer = to, job.bytes = std::exchange(bytes, sender_->spare());
  sender_->add(std::move(job));
}

void Queue::WriteTexture(const wgpu::TexelCopyTextureInfo* to, const void* bytes, size_t size,
                         const wgpu::TexelCopyBufferLayout* layout, const wgpu::Extent3D* extent) {
  if (!sender_) return queue_.WriteTexture(to, bytes, size, layout, extent);
  Sender::Job job;
  job.texture = *to, job.layout = *layout, job.extent = *extent;
  const auto* from = static_cast<const uint8_t*>(bytes);
  job.bytes.assign(from, from + size);
  sender_->add(std::move(job));
}

uint64_t Queue::after(std::function<void(const wgpu::Queue&)> run) {
  if (!sender_) return run(queue_), 1;
  Sender::Job job;
  job.run = std::move(run);
  return sender_->add(std::move(job));
}

bool Queue::done(uint64_t job) const { return !sender_ || sender_->handed.load(std::memory_order_acquire) >= job; }
void Queue::settle(uint64_t job) {
  if (sender_) sender_->settle(job);
}
double Queue::busy() const { return sender_ ? static_cast<double>(sender_->worked.load(std::memory_order_relaxed)) / 1e9 : 0; }

} // namespace picanative::gpu
