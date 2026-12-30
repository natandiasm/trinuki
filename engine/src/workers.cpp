// The threads Dawn compiles pipelines on. Its own (AsyncWorkerThreadPool, in the build used) never counted those it had:
// it started one for each pipeline and kept them all, each waking ten times a second to look for work. A game had 540 of
// them after some minutes, a fifth of a core and much memory for nothing. Dawn has mended it since; here, no more threads
// than pipelines compiled at once, asleep when there is nothing to do.
#include "picanative/workers.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "picanative/gpu.hpp"

// From Dawn's include/dawn/platform/DawnPlatform.h (BSD 3-Clause, LICENSE-dawn), which its builds come without. The order of
// the virtual functions is the library's: with another version of it, look at its header again
namespace dawn::platform {

enum class TraceCategory;
enum class Features;
class CachingInterface;

class WaitableEvent {
public:
  WaitableEvent() = default;
  virtual ~WaitableEvent() = default;
  virtual void Wait() = 0;
  virtual bool IsComplete() = 0;
};

enum class JobStatus { Continue, Cancelled, Completed };

class JobHandle {
public:
  JobHandle() = default;
  virtual ~JobHandle() = default;
  virtual void Cancel() = 0;
  virtual void Join() = 0;
};

using PostWorkerTaskCallback = void (*)(void* userdata);
using PostWorkerJobCallback = JobStatus (*)(void* userdata);

class WorkerTaskPool {
public:
  WorkerTaskPool() = default;
  virtual ~WorkerTaskPool() = default;
  virtual std::unique_ptr<WaitableEvent> PostWorkerTask(PostWorkerTaskCallback, void* userdata) = 0;
  virtual std::unique_ptr<JobHandle> PostWorkerJob(PostWorkerJobCallback, void* userdata);
};

class Platform {
public:
  Platform();
  virtual ~Platform();
  virtual const unsigned char* GetTraceCategoryEnabledFlag(TraceCategory);
  virtual double MonotonicallyIncreasingTime();
  virtual uint64_t AddTraceEvent(char, const unsigned char*, const char*, uint64_t, double, int, const char**, const unsigned char*,
                                 const uint64_t*, unsigned char);
  virtual void HistogramCustomCounts(const char*, int, int, int, int);
  virtual void HistogramCustomCountsHPC(const char*, int, int, int, int);
  virtual void HistogramEnumeration(const char*, int, int);
  virtual void HistogramSparse(const char*, int);
  virtual void HistogramBoolean(const char*, bool);
  virtual CachingInterface* GetCachingInterface();
  virtual std::unique_ptr<WorkerTaskPool> CreateWorkerTaskPool();
  virtual bool IsFeatureEnabled(Features);
};

} // namespace dawn::platform

namespace picanative::gpu {
namespace {

using namespace dawn::platform;

struct Done {
  std::mutex lock;
  std::condition_variable told;
  bool is = false;
  void tell() {
    {
      const std::lock_guard held(lock);
      is = true;
    }
    told.notify_all();
  }
};

struct Event final : WaitableEvent {
  explicit Event(std::shared_ptr<Done> d) : done(std::move(d)) {}
  void Wait() override {
    std::unique_lock held(done->lock);
    done->told.wait(held, [&] { return done->is; });
  }
  bool IsComplete() override {
    const std::lock_guard held(done->lock);
    return done->is;
  }
  std::shared_ptr<Done> done;
};

// work called again until it says it is over
struct Job final : JobHandle {
  Job(PostWorkerJobCallback work, void* with) {
    const LowPriorityThreads low;
    thread = std::thread([work, with, end = end] {
      while (!*end && work(with) == JobStatus::Continue) {}
    });
  }
  ~Job() override { Cancel(), Join(); }
  void Cancel() override { *end = true; }
  void Join() override {
    if (thread.joinable()) thread.join();
  }
  std::shared_ptr<std::atomic<bool>> end = std::make_shared<std::atomic<bool>>(false);
  std::thread thread;
};

class Pool final : public WorkerTaskPool {
public:
  ~Pool() override {
    {
      const std::lock_guard held(lock_);
      end_ = true;
    }
    asked_.notify_all();
    for (std::thread& t : threads_) t.join(); // what was asked for is done first
  }

  std::unique_ptr<WaitableEvent> PostWorkerTask(PostWorkerTaskCallback work, void* with) override {
    // the renderer asks for six at once at most, sixteen with PN_DAWN_THREADS
    constexpr size_t kMost = 16;
    auto done = std::make_shared<Done>();
    {
      const std::lock_guard held(lock_);
      work_.push_back({work, with, done});
      if (work_.size() > idle_ && threads_.size() < kMost) {
        const LowPriorityThreads low;
        threads_.emplace_back([this] { run(); });
      }
    }
    asked_.notify_one();
    return std::make_unique<Event>(std::move(done));
  }

  std::unique_ptr<JobHandle> PostWorkerJob(PostWorkerJobCallback work, void* with) override { return std::make_unique<Job>(work, with); }

private:
  struct Task {
    PostWorkerTaskCallback work;
    void* with;
    std::shared_ptr<Done> done;
  };

  void run() {
    std::unique_lock held(lock_);
    for (;;) {
      ++idle_;
      asked_.wait(held, [&] { return end_ || !work_.empty(); });
      --idle_;
      if (work_.empty()) return;
      const Task task = std::move(work_.front());
      work_.pop_front();
      held.unlock();
      task.work(task.with);
      task.done->tell();
      held.lock();
    }
  }

  std::mutex lock_;
  std::condition_variable asked_;
  std::deque<Task> work_;
  std::vector<std::thread> threads_;
  size_t idle_ = 0;
  bool end_ = false;
};

struct Ours final : Platform {
  std::unique_ptr<WorkerTaskPool> CreateWorkerTaskPool() override { return std::make_unique<Pool>(); }
};

} // namespace

dawn::platform::Platform* platform() {
  static auto* ours = new Ours; // Dawn may outlive the library's own end
  return ours;
}

} // namespace picanative::gpu
