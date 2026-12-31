// The two screens, a line at a time.
#include <algorithm>
#include <cstring>

#include "ds.hpp"

namespace ds {

namespace {

constexpr uint16_t kSolid = 0x8000;
using Line = std::array<uint16_t, 256>;  // colors of 15 bits; the highest one: there is something here

int32_t reference[2][2][2];  // [engine][background - 2][x, y]: where a turned background's line starts

template <class T>
T fetch(uint32_t at) {
  T v;
  std::memcpy(&v, memory + at, sizeof v);
  return v;
}

template <class T, size_t N>
T fetch(const std::array<int32_t, N>& view, uint32_t at, uint32_t slots) {
  const int32_t base = view[(at >> 14) & (slots - 1)];
  return base < 0 ? T(0) : fetch<T>(uint32_t(base) + (at & 0x3FFF & ~uint32_t(sizeof(T) - 1)));
}

struct Engine {
  int e;
  const uint16_t* r;  // its registers
  uint32_t control;
  explicit Engine(int which) : e(which), r(io[0] + which * 0x800), control(r[0] | uint32_t(r[1]) << 16) {}

  template <class T>
  T background(uint32_t at) const { return fetch<T>(views.background[e], at, e ? 8 : 32); }
  template <class T>
  T sprite(uint32_t at) const { return fetch<T>(views.sprites[e], at, e ? 8 : 16); }
  uint16_t color(uint32_t index) const { return fetch<uint16_t>(kPalette + uint32_t(e) * 0x400 + index * 2) | kSolid; }
  uint16_t extended(uint32_t slot, uint32_t index) const {
    const int32_t base = views.background_palettes[e][slot >> 1];
    return base < 0 ? kSolid : fetch<uint16_t>(uint32_t(base) + (slot & 1) * 0x2000 + index * 2) | kSolid;
  }

  uint32_t tiles(uint16_t c) const { return (c >> 2 & 15) * 0x4000 + (e ? 0 : (control >> 24 & 7) * 0x10000); }
  uint32_t screens(uint16_t c) const { return (c >> 8 & 31) * 0x800 + (e ? 0 : (control >> 27 & 7) * 0x10000); }

  void text(int n, int y, Line& out) const {
    const uint16_t c = r[4 + n];
    const uint32_t chars = tiles(c), map = screens(c), wide = c >> 14 & 1, tall = c >> 15 & 1;
    const uint32_t sx = r[8 + n * 2] & 511, sy = (r[9 + n * 2] + uint32_t(y)) & 511;
    const uint32_t row = map + (sy >> 3 & 31) * 64 + (tall && sy & 256 ? (wide ? 0x1000 : 0x800) : 0);
    const bool deep = c & 0x80, own = control >> 30 & 1;
    const uint32_t slot = uint32_t(n) + (n < 2 && c & 0x2000 ? 2 : 0);
    uint32_t last = ~0u;
    uint16_t entry = 0;
    for (uint32_t x = 0; x < 256; ++x) {
      const uint32_t px = sx + x, tile = px >> 3 & 63;
      if (tile != last) entry = background<uint16_t>(row + (tile & 31) * 2 + (wide && tile & 32 ? 0x800 : 0)), last = tile;
      const uint32_t tx = entry & 0x400 ? 7 - (px & 7) : px & 7, ty = entry & 0x800 ? 7 - (sy & 7) : sy & 7;
      if (deep) {
        const uint8_t i = background<uint8_t>(chars + (entry & 1023) * 64 + ty * 8 + tx);
        if (i) out[x] = own ? extended(slot, (entry >> 12) * 256u + i) : color(i);
      } else {
        const uint8_t i = background<uint8_t>(chars + (entry & 1023) * 32 + ty * 4 + tx / 2) >> (tx & 1) * 4 & 15;
        if (i) out[x] = color((entry >> 12) * 16u + i);
      }
    }
  }

  // turned and scaled: `kind` 0 tiles of one byte, 1 tiles of two, 2 a picture of 256 colors, 3 a picture of its own colors
  void turned(int n, int kind, Line& out) const {
    const uint16_t c = r[4 + n];
    const uint16_t* m = r + 0x10 + (n - 2) * 8;
    const uint32_t size = c >> 14;
    const uint32_t wide = kind < 2 ? 128u << size : size == 0 ? 128 : size == 1 ? 256 : 512, tall = kind < 2 ? wide : size == 0 ? 128 : size == 3 ? 512 : 256;
    const uint32_t chars = tiles(c), map = kind < 2 ? screens(c) : (c >> 8 & 31) * 0x4000;
    int32_t px = reference[e][n - 2][0], py = reference[e][n - 2][1];
    for (uint32_t x = 0; x < 256; ++x, px += int16_t(m[0]), py += int16_t(m[2])) {
      uint32_t ux = uint32_t(px >> 8), uy = uint32_t(py >> 8);
      if (c & 0x2000) ux &= wide - 1, uy &= tall - 1;
      else if (ux >= wide || uy >= tall) continue;
      if (kind == 3) {
        const uint16_t v = background<uint16_t>(map + (uy * wide + ux) * 2);
        if (v & kSolid) out[x] = v;
      } else if (kind == 2) {
        if (const uint8_t i = background<uint8_t>(map + uy * wide + ux)) out[x] = color(i);
      } else if (kind == 0) {
        const uint8_t tile = background<uint8_t>(map + (uy >> 3) * (wide >> 3) + (ux >> 3));
        if (const uint8_t i = background<uint8_t>(chars + tile * 64u + (uy & 7) * 8 + (ux & 7))) out[x] = color(i);
      } else {
        const uint16_t entry = background<uint16_t>(map + ((uy >> 3) * (wide >> 3) + (ux >> 3)) * 2);
        const uint32_t tx = entry & 0x400 ? 7 - (ux & 7) : ux & 7, ty = entry & 0x800 ? 7 - (uy & 7) : uy & 7;
        if (const uint8_t i = background<uint8_t>(chars + (entry & 1023) * 64u + ty * 8 + tx))
          out[x] = control >> 30 & 1 ? extended(uint32_t(n), (entry >> 12) * 256u + i) : color(i);
      }
    }
  }

  void sprites(int y, Line& out, std::array<uint8_t, 256>& order) const {
    static constexpr uint8_t kSizes[3][4][2] = {{{8, 8}, {16, 16}, {32, 32}, {64, 64}}, {{16, 8}, {32, 8}, {32, 16}, {64, 32}}, {{8, 16}, {8, 32}, {16, 32}, {32, 64}}};
    const uint32_t list = kOam + uint32_t(e) * 0x400;
    for (uint32_t n = 0; n < 128; ++n) {
      const uint16_t a = fetch<uint16_t>(list + n * 8), b = fetch<uint16_t>(list + n * 8 + 2), c = fetch<uint16_t>(list + n * 8 + 4);
      const bool turns = a & 0x100;
      if ((!turns && a & 0x200) || a >> 14 == 3) continue;
      const int w = kSizes[a >> 14][b >> 14][0], h = kSizes[a >> 14][b >> 14][1], twice = turns && a & 0x200 ? 2 : 1;
      const int row = (y - (a & 255)) & 255;
      if (row >= h * twice) continue;
      const int mode = a >> 10 & 3;
      if (mode == 2) {
        say_once("sprites that cut a window are not drawn yet", 0);
        continue;
      }
      const int left = (b & 511) - (b & 256 ? 512 : 0);
      const bool deep = a & 0x2000;
      const uint8_t priority = c >> 10 & 3;
      int16_t m[4] = {256, 0, 0, 256};
      if (turns)
        for (uint32_t i = 0; i < 4; ++i) m[i] = fetch<int16_t>(list + (b >> 9 & 31) * 32u + 6 + i * 8);
      for (int i = std::max(0, -left); i < w * twice && left + i < 256; ++i) {
        const size_t x = size_t(left + i);
        if (out[x] && order[x] <= priority) continue;
        int tx = i, ty = row;
        if (turns) {
          const int dx = i - w * twice / 2, dy = row - h * twice / 2;
          tx = ((m[0] * dx + m[1] * dy) >> 8) + w / 2, ty = ((m[2] * dx + m[3] * dy) >> 8) + h / 2;
          if (tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
        } else {
          if (b & 0x1000) tx = w - 1 - tx;
          if (b & 0x2000) ty = h - 1 - ty;
        }
        const uint32_t ux = uint32_t(tx), uy = uint32_t(ty), tile = c & 1023;
        uint16_t v = 0;
        if (mode == 3) {
          uint32_t at;
          if (control & 0x40) at = tile * (control >> 22 & 1 ? 256 : 128) + (uy * uint32_t(w) + ux) * 2;
          else {
            const uint32_t mask = control & 0x20 ? 31 : 15;
            at = (tile & mask) * 16 + (tile & ~mask) * 128 + uy * (control & 0x20 ? 512 : 256) + ux * 2;
          }
          v = sprite<uint16_t>(at);
          if (!(v & kSolid)) v = 0;
        } else {
          const uint32_t size = deep ? 64 : 32;
          const uint32_t at = control & 0x10 ? tile * (32u << (control >> 20 & 3)) + ((uy >> 3) * uint32_t(w >> 3) + (ux >> 3)) * size
                                             : tile * 32 + (uy >> 3) * 1024 + (ux >> 3) * size;
          if (deep) {
            const uint8_t index = sprite<uint8_t>(at + (uy & 7) * 8 + (ux & 7));
            if (index && control >> 31) {
              const int32_t base = views.sprite_palettes[e];
              v = (base < 0 ? 0 : fetch<uint16_t>(uint32_t(base) + ((c >> 12) * 256u + index) * 2)) | kSolid;
            } else if (index) v = color(256 + index);
          } else if (const uint8_t index = sprite<uint8_t>(at + (uy & 7) * 4 + (ux & 7) / 2) >> (ux & 1) * 4 & 15) v = color(256 + (c >> 12) * 16u + index);
        }
        if (v) out[x] = v, order[x] = priority;
      }
    }
  }

  void layers(int y, Line& out) const {
    out.fill(color(0));
    if (control & 0x80) return out.fill(0xFFFF);
    // the kind of the third and the fourth background, by mode: 1 text, 2 turned, 3 extended
    static constexpr uint8_t kThird[8] = {1, 1, 2, 1, 2, 3, 0, 0}, kFourth[8] = {1, 2, 2, 3, 3, 3, 0, 0};
    const uint32_t mode = control & 7;
    if (mode >= 6) say_once("the background mode %u is not drawn yet", mode);
    if (control & 0xE000) say_once("windows are not drawn yet", 0);
    if (r[0x28] >> 6 & 3) say_once("blending is not drawn yet", 0);
    Line drawn[4], figures{};
    std::array<uint8_t, 256> order{};
    for (int n = 0; n < 4; ++n) {
      if (!(control >> (8 + n) & 1)) continue;
      drawn[n].fill(0);
      if (n == 0 && !e && control & 8) {
        say_once("3D is not drawn yet (%08X)", 0x04000400);
        continue;
      }
      const uint8_t kind = n < 2 ? 1 : n == 2 ? kThird[mode] : kFourth[mode];
      if (kind == 1) text(n, y, drawn[n]);
      if (kind == 2) turned(n, 0, drawn[n]);
      if (kind == 3) turned(n, !(r[4 + n] & 0x80) ? 1 : r[4 + n] & 4 ? 3 : 2, drawn[n]);
    }
    if (control & 0x1000) sprites(y, figures, order);
    for (int priority = 3; priority >= 0; --priority) {
      for (int n = 3; n >= 0; --n)
        if (control >> (8 + n) & 1 && (r[4 + n] & 3) == priority)
          for (size_t x = 0; x < 256; ++x)
            if (drawn[n][x]) out[x] = drawn[n][x];
      if (control & 0x1000)
        for (size_t x = 0; x < 256; ++x)
          if (figures[x] && order[x] == priority) out[x] = figures[x];
    }
  }

  void line(int y, uint32_t* pixels) const {
    Line out;
    const bool lit = power & 1 && power & (e ? 0x200 : 2);
    switch (control >> 16 & (e ? 1 : 3)) {
      case 1: layers(y, out); break;
      case 2:
        for (uint32_t x = 0; x < 256; ++x) out[x] = fetch<uint16_t>(kVram + (control >> 18 & 3) * 0x20000 + (uint32_t(y) * 256 + x) * 2);
        break;
      case 3: say_once("pictures sent to the screen from main memory are not drawn yet", 0); [[fallthrough]];
      default: out.fill(0xFFFF);
    }
    const uint32_t bright = r[0x36] >> 14, by = std::min(16, r[0x36] & 31);
    for (size_t x = 0; x < 256; ++x) {
      uint32_t rgba = 0xFF000000;
      for (int i = 0; i < 3 && lit; ++i) {
        uint32_t v = out[x] >> (5 * i) & 31;
        v = v << 3 | v >> 2;
        if (bright == 1) v += (255 - v) * by / 16;
        if (bright == 2) v -= v * by / 16;
        rgba |= v << (8 * i);
      }
      pixels[x] = rgba;
    }
  }
};

void take_reference(int e, int n, int axis) {
  const uint16_t* r = io[0] + e * 0x800 + 0x14 + n * 8 + axis * 2;
  reference[e][n][axis] = int32_t((r[0] | uint32_t(r[1]) << 16) << 4) >> 4;
}

}  // namespace

void video_reset() { std::memset(reference, 0, sizeof reference); }

void video_register_written(int engine, uint32_t offset) {
  if (offset >= 0x28 && offset < 0x40 && offset & 8) take_reference(engine, offset >= 0x38, offset >> 2 & 1);
}

void draw_line(int y, Picture& picture) {
  const bool above = power & 0x8000;
  for (int e = 0; e < 2; ++e) {
    if (y == 0)
      for (int n = 0; n < 2; ++n) take_reference(e, n, 0), take_reference(e, n, 1);
    Engine(e).line(y, ((e == 0) == above ? picture.top : picture.bottom).data() + y * 256);
    for (int n = 0; n < 2; ++n)
      for (int axis = 0; axis < 2; ++axis) reference[e][n][axis] += int16_t(io[0][e * 0x800 + 0x10 + n * 8 + 1 + axis * 2]);
  }
}

}  // namespace ds
