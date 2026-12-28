// The display's refreshes as Android's Choreographer tells them, for a host that hands its pictures over at one place
// of a refresh. Elsewhere: not known.
#define PICANATIVE_BUILDING
#include "picanative/api.h"

#if defined(__ANDROID__)
#include <android/choreographer.h>
#include <android/looper.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <thread>

namespace {

// written by the Choreographer's thread; the pair read together
struct Refresh {
  std::mutex lock;
  int64_t at = 0, period = 0; // the last one, how long one lasts: the steady clock's nanoseconds
  int64_t window_at = 0;      // the rate, measured over a second
  uint64_t count = 0, window_count = 0;
  double hz = 0;
} refresh;

void frame(int64_t at, void*) {
  AChoreographer_postFrameCallback64(AChoreographer_getInstance(), frame, nullptr);
  std::lock_guard<std::mutex> hold(refresh.lock);
  const int64_t since = at - refresh.at;
  if (refresh.at && since > 0) {
    // callbacks may be missed: `since` is a whole number of refreshes, the period known tells how many. A shorter one
    // seen twice is a new rate; a longer one is found by the second's count below
    const int64_t known = refresh.period;
    const int64_t times = known ? std::max<int64_t>(1, std::llround(double(since) / double(known))) : 1;
    const int64_t one = since / times;
    if (!known) refresh.period = one;
    else if (std::llabs(one - known) < known / 10) refresh.period = known + (one - known) / 16;
    else refresh.period = one; // the display changed its rate
    refresh.count += static_cast<uint64_t>(times);
  }
  refresh.at = at;
  if (!refresh.window_at) refresh.window_at = at, refresh.window_count = refresh.count;
  else if (at - refresh.window_at >= 1'000'000'000) {
    refresh.hz = double(refresh.count - refresh.window_count) * 1e9 / double(at - refresh.window_at);
    refresh.window_at = at, refresh.window_count = refresh.count;
  }
}

void start() {
  static std::once_flag once;
  std::call_once(once, [] {
    std::thread([] {
      ALooper_prepare(0);
      AChoreographer_postFrameCallback64(AChoreographer_getInstance(), frame, nullptr);
      for (;;) ALooper_pollOnce(-1, nullptr, nullptr, nullptr);
    }).detach();
  });
}

} // namespace

extern "C" int pn_display_refresh(int64_t* at, int64_t* period) {
  start();
  std::lock_guard<std::mutex> hold(refresh.lock);
  if (!refresh.period) return 0;
  *at = refresh.at, *period = refresh.period;
  return 1;
}

extern "C" double pn_display_refresh_hz(void) {
  start();
  std::lock_guard<std::mutex> hold(refresh.lock);
  return refresh.hz;
}
#else
extern "C" int pn_display_refresh(int64_t*, int64_t*) { return 0; }
extern "C" double pn_display_refresh_hz(void) { return 0; }
#endif
