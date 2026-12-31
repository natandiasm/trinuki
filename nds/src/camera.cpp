// What a DSi's cameras see: a picture from outside, at the size and in the colors that the game asked its camera for.
// The formats and the sums for the colors are from GBATEK.
#include <algorithm>
#include <cstring>

#include "dsi.hpp"

namespace ds {
namespace {

constexpr int kWide = kSeenWide, kHigh = kSeenHigh;
std::vector<uint8_t> seen;    // two bytes a point: how bright, then blue and red by turns
bool fresh;
std::vector<uint32_t> ready;  // as the game takes it: two points in each
size_t at;
CameraShape shape;

uint32_t point(int y, int blue, int red) {  // 15 bits
  const auto five = [](int v) { return uint32_t(std::clamp(v, 0, 255)) >> 3; };
  blue -= 128, red -= 128;
  return five(y + red * 1436 / 1024) | five(y - red * 731 / 1024 - blue * 352 / 1024) << 5 | five(y + blue * 1815 / 1024) << 10 | 0x8000;
}

void make_ready() {
  const auto [wide, high, first_x, first_y, some_wide, some_high, mirrored, points] = shape;
  ready.resize(size_t(some_wide / 2) * size_t(some_high));
  size_t to = 0;
  // the middle of what is seen, with the shape that is asked for
  const int part_wide = std::min(kWide, kHigh * wide / high), part_high = std::min(kHigh, kWide * high / wide);
  const int left = (kWide - part_wide) / 2, top = (kHigh - part_high) / 2;
  const auto from = [](int i, int n, int all, int start) { return start + i * all / n; };
  for (int y = first_y; y < first_y + some_high; ++y) {
    const int y0 = from(y, high, part_high, top), y1 = std::max(y0 + 1, from(y + 1, high, part_high, top));
    for (int x = first_x; x < first_x + some_wide; x += 2) {
      int bright[2], color[2] = {}, colors = 0;
      for (int side = 0; side < 2; ++side) {
        const int px = mirrored ? wide - 1 - x - side : x + side;
        const int x0 = from(px, wide, part_wide, left), x1 = std::max(x0 + 1, from(px + 1, wide, part_wide, left));
        int sum = 0;
        for (int v = y0; v < y1; ++v)
          for (int u = x0; u < x1; ++u) {
            const uint8_t* p = &seen[size_t(v * kWide + u) * 2];
            const uint8_t* pair = &seen[size_t(v * kWide + (u & ~1)) * 2];
            sum += p[0], color[0] += pair[1], color[1] += pair[3], ++colors;
          }
        bright[side] = sum / ((y1 - y0) * (x1 - x0));
      }
      const int blue = color[0] / colors, red = color[1] / colors;
      ready[to++] =
          points ? point(bright[0], blue, red) | point(bright[1], blue, red) << 16
                 : uint32_t(bright[0]) | uint32_t(blue) << 8 | uint32_t(bright[1]) << 16 | uint32_t(red) << 24;
    }
  }
}

}  // namespace

void see(std::vector<uint8_t>& picture) {
  if (picture.size() != size_t(kWide * kHigh * 2)) return;
  seen.swap(picture), fresh = true;
}

void camera_reset() { seen.clear(), ready.clear(), shape = {}, fresh = false, at = 0; }

void camera_begin(const CameraShape& now) {
  at = 0;
  if (seen.empty()) return;
  if (!fresh && now == shape) return;
  shape = now, fresh = false;
  make_ready();
}

void camera_flush() { at = 0; }

// the next two points; grey, when there is nothing to see
uint32_t camera_next(bool points) {
  if (ready.empty()) return points ? 0xC210C210 : 0x80808080;
  if (at >= ready.size()) at = 0;
  return ready[at++];
}

}  // namespace ds
