// PN_SAMPLE=1 (a test build's): where the threads a picture waits for spend their time, running or waiting, on the
// phone itself. A thread of its own signals each of them 500 times a second; the signal's handler takes the stack by its
// frame pointers. Every 20 seconds the log gets, for each thread, the places seen most at the top of its stack and
// anywhere in it, as module+offset (the module's own name for the symbol, where it exports one).
#if defined(__linux__)
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace picanative {
namespace {

constexpr int kDepth = 24;
constexpr int kSlots = 4096; // samples between two gatherings, per thread at most
constexpr const char* kNames[] = {"gsp-worker", "gpu-sender", "game-thread"};
constexpr int kThreads = 3;

struct Sample {
  int depth;
  uintptr_t pc[kDepth];
};

struct Ring {
  std::atomic<int> tid{0};
  std::atomic<uint32_t> written{0};
  std::atomic<uintptr_t> sp_seen{0}, stack_end{0}; // the end of the thread's stack, from /proc/self/maps: frames read below it only
  Sample samples[kSlots];
};

Ring rings[kThreads];
std::atomic<int> asked{-1}; // the ring of the thread signalled now

void take(int, siginfo_t*, void* context) {
  const int which = asked.load(std::memory_order_acquire);
  if (which < 0 || rings[which].tid.load(std::memory_order_relaxed) != static_cast<int>(syscall(SYS_gettid))) return;
  Ring& r = rings[which];
  const uint32_t n = r.written.load(std::memory_order_relaxed);
  if (n >= kSlots) return;
  Sample& s = r.samples[n];
  s.depth = 0;
#if defined(__aarch64__)
  const auto* uc = static_cast<const ucontext_t*>(context);
  const uintptr_t sp = uc->uc_mcontext.sp;
  uintptr_t fp = uc->uc_mcontext.regs[29];
  s.pc[s.depth++] = uc->uc_mcontext.pc;
  s.pc[s.depth++] = uc->uc_mcontext.regs[30]; // the caller, for a function that has no frame of its own (yet)
  if (!r.sp_seen.load(std::memory_order_relaxed)) r.sp_seen.store(sp, std::memory_order_relaxed);
  const uintptr_t end = r.stack_end.load(std::memory_order_relaxed);
  while (s.depth < kDepth && fp >= sp && fp + 16 <= end && fp % 8 == 0) {
    const auto* frame = reinterpret_cast<const uintptr_t*>(fp);
    const uintptr_t next = frame[0], ret = frame[1];
    if (!ret) break;
    s.pc[s.depth++] = ret;
    if (next <= fp) break;
    fp = next;
  }
#else
  (void)context;
#endif
  r.written.store(n + 1, std::memory_order_release);
}

std::string place(uintptr_t pc) {
  Dl_info info{};
  if (!pc || !dladdr(reinterpret_cast<void*>(pc), &info) || !info.dli_fname) return "?";
  const char* slash = std::strrchr(info.dli_fname, '/');
  char text[256];
  if (info.dli_sname && info.dli_saddr)
    std::snprintf(text, sizeof text, "%s+0x%lx (%s+0x%lx)", slash ? slash + 1 : info.dli_fname, static_cast<unsigned long>(pc - reinterpret_cast<uintptr_t>(info.dli_fbase)),
                  info.dli_sname, static_cast<unsigned long>(pc - reinterpret_cast<uintptr_t>(info.dli_saddr)));
  else
    std::snprintf(text, sizeof text, "%s+0x%lx", slash ? slash + 1 : info.dli_fname, static_cast<unsigned long>(pc - reinterpret_cast<uintptr_t>(info.dli_fbase)));
  return text;
}

void find_threads() {
  DIR* dir = opendir("/proc/self/task");
  if (!dir) return;
  while (const dirent* e = readdir(dir)) {
    const int tid = std::atoi(e->d_name);
    if (tid <= 0) continue;
    char path[64], name[32] = {};
    std::snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
    if (std::FILE* f = std::fopen(path, "re")) {
      if (std::fgets(name, sizeof name, f)) name[std::strcspn(name, "\n")] = 0;
      std::fclose(f);
    }
    for (int k = 0; k < kThreads; ++k)
      if (!rings[k].tid.load() && std::strcmp(name, kNames[k]) == 0) rings[k].tid = tid;
  }
  closedir(dir);
}

// the end of the mapping a stack pointer is in
uintptr_t mapping_end(uintptr_t sp) {
  uintptr_t found = 0;
  if (std::FILE* f = std::fopen("/proc/self/maps", "re")) {
    char line[512];
    while (std::fgets(line, sizeof line, f)) {
      unsigned long from = 0, to = 0;
      if (std::sscanf(line, "%lx-%lx", &from, &to) == 2 && sp >= from && sp < to) {
        found = to;
        break;
      }
    }
    std::fclose(f);
  }
  return found;
}

void run() {
  struct sigaction action{};
  action.sa_sigaction = take;
  action.sa_flags = SA_SIGINFO | SA_RESTART;
  sigemptyset(&action.sa_mask);
  sigaction(SIGPROF, &action, nullptr);
  std::unordered_map<uintptr_t, uint32_t> top[kThreads], anywhere[kThreads];
  uint32_t total[kThreads] = {};
  auto since = std::chrono::steady_clock::now();
  for (int turn = 0;; ++turn) {
    std::this_thread::sleep_for(std::chrono::microseconds(2000 / kThreads));
    if (turn % 2000 == 0) {
      find_threads();
      for (auto& r : rings)
        if (r.tid.load() && !r.stack_end.load())
          if (const uintptr_t sp = r.sp_seen.load()) r.stack_end = mapping_end(sp);
    }
    const int k = turn % kThreads;
    const int tid = rings[k].tid.load();
    if (tid) {
      asked.store(k, std::memory_order_release);
      if (syscall(SYS_tgkill, getpid(), tid, SIGPROF) != 0) rings[k].tid = 0, rings[k].sp_seen = 0, rings[k].stack_end = 0; // gone
    }
    // gathered from the rings every so often, the handlers not writing meanwhile
    if (turn % 300 == 0) {
      asked.store(-1, std::memory_order_release);
      std::this_thread::sleep_for(std::chrono::microseconds(200));
      for (int t = 0; t < kThreads; ++t) {
        const uint32_t n = rings[t].written.load(std::memory_order_acquire);
        for (uint32_t i = 0; i < n; ++i) {
          const Sample& s = rings[t].samples[i];
          if (!s.depth) continue;
          ++total[t], ++top[t][s.pc[0]];
          uintptr_t seen[kDepth];
          int m = 0;
          for (int d = 0; d < s.depth; ++d)
            if (std::find(seen, seen + m, s.pc[d]) == seen + m) seen[m++] = s.pc[d], ++anywhere[t][s.pc[d]];
        }
        rings[t].written.store(0, std::memory_order_release);
      }
    }
    if (std::chrono::steady_clock::now() - since < std::chrono::seconds(20)) continue;
    since = std::chrono::steady_clock::now();
    for (int t = 0; t < kThreads; ++t) {
      if (!total[t]) continue;
      for (int part = 0; part < 2; ++part) {
        std::vector<std::pair<uint32_t, uintptr_t>> most;
        for (const auto& [pc, n] : part ? anywhere[t] : top[t]) most.push_back({n, pc});
        std::sort(most.rbegin(), most.rend());
        if (most.size() > (part ? 70u : 45u)) most.resize(part ? 70 : 45);
        std::fprintf(stderr, "[sample] %s, %u samples, %s:\n", kNames[t], total[t], part ? "anywhere in the stack" : "at the top");
        for (const auto& [n, pc] : most) std::fprintf(stderr, "[sample]   %5.1f %%  %s\n", 100.0 * n / total[t], place(pc).c_str());
      }
      top[t].clear(), anywhere[t].clear(), total[t] = 0;
    }
  }
}

} // namespace

void start_sampler() {
  static std::atomic<bool> started{false};
  if (!std::getenv("PN_SAMPLE") || started.exchange(true)) return;
  std::thread(run).detach();
}

} // namespace picanative
#else
namespace picanative {
void start_sampler() {}
} // namespace picanative
#endif
