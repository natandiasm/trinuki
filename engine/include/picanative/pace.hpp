#pragma once

// How many pipelines to compile at once during the game. More of them is not faster past some point, which depends on
// the phone: each then takes longer for the others. So it is measured: how long one takes beside how many others, and
// the number that finishes the most in a given time is kept, the smaller of two that do about as well.
// No clock, GPU or file here.
#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

namespace picanative {

class Pace {
public:
  static constexpr int kMost = 8, kEnough = 16; // pipelines timed before a number is judged: they differ a lot

  // first: the number to begin with; most: never more, for the memory they take
  void limits(int first, int most) {
    most_ = std::clamp(most, 1, kMost);
    now_ = std::clamp(first, 1, most_);
    choose();
  }
  int at_once() const { return now_; }

  // one took so long, `beside` compiling at a time, itself included
  void took(int beside, double milliseconds) {
    if (beside < 1 || beside > kMost || milliseconds < kCached || milliseconds > kAway) return;
    Seen& s = seen_[static_cast<size_t>(beside)];
    s.count = std::min(s.count + 1, 60); // the last ones weigh more: a phone slows down as it heats
    s.mean += (milliseconds - s.mean) / s.count;
    choose();
  }

  std::string text() const {
    std::string out;
    char line[64];
    for (int n = 1; n <= kMost; ++n)
      if (const Seen& s = seen_[static_cast<size_t>(n)]; s.count)
        std::snprintf(line, sizeof line, "%d %d %.1f\n", n, s.count, s.mean), out += line;
    return out;
  }
  void read(const std::string& text) {
    for (size_t at = 0; at < text.size();) {
      const size_t end = std::min(text.find('\n', at), text.size());
      int n = 0, count = 0;
      double mean = 0;
      if (std::sscanf(text.substr(at, end - at).c_str(), "%d %d %lf", &n, &count, &mean) == 3 && n >= 1 && n <= kMost &&
          count > 0 && mean >= kCached && mean < 1e6)
        seen_[static_cast<size_t>(n)] = {std::min(count, kEnough), mean}; // known, and quick to change
      at = end + 1;
    }
    choose();
  }

private:
  static constexpr double kCached = 30; // under it, found on the disk: tells nothing
  static constexpr double kAway = 60'000; // over it, the app was in the background
  struct Seen {
    int count = 0;
    double mean = 0;
  };
  bool known(int n) const { return seen_[static_cast<size_t>(n)].count >= kEnough; }
  double rate(int n) const { return n / seen_[static_cast<size_t>(n)].mean; }

  void choose() {
    if (!known(now_)) return;
    double top = 0;
    for (int n = 1; n <= most_; ++n)
      if (known(n)) top = std::max(top, rate(n));
    int best = now_;
    for (int n = most_; n >= 1; --n)
      if (known(n) && rate(n) >= 0.92 * top) best = n;
    // its neighbours tried first
    if (best < most_ && !known(best + 1)) now_ = best + 1;
    else if (best > 1 && !known(best - 1)) now_ = best - 1;
    else now_ = best;
  }

  std::array<Seen, kMost + 1> seen_{};
  int now_ = 1, most_ = 1;
};

} // namespace picanative
