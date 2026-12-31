// The two screens, a line at a time.
#include <algorithm>
#include <cstring>
#include <vector>

#include "ds.hpp"
#include "gpu.hpp"

namespace ds {

std::array<FinePicture, kMostPictures> fine_pictures;
std::array<Repeated, 4> gpu_repeated;
std::shared_ptr<const Planned> gpu_planned;
int64_t solid_drawn;
std::array<int64_t, 2> copied_at;

namespace {

constexpr uint16_t kSolid = 0x8000;
using Line = std::array<uint16_t, 256>;  // colors of 15 bits; the highest one: there is something here

bool sides_shown, sides_now;  // the wider view: in this picture, and in the next one
int in_front, deep;           // (counted for that)
std::shared_ptr<Layers> mixing;  // this picture's, for the graphics chip
bool has_solid_here;             // in this line

// The last two pictures a game kept of its 3D (a capture of the whole screen), and what they were made of
struct Kept {
  std::array<uint16_t, 256 * 192> points;
  Repeated of;
  std::shared_ptr<const Planned> planned;  // how it moves, if it does
  bool fills = false;                      // about all of the screen: of less, only its last shape is known
};
Kept kept[2];
Kept* keeping;                   // the one under way, if it can be used
int kept_last;
bool only_solid;                 // it is of the 3D part alone
std::shared_ptr<Layers> hidden;  // around a 3D part that is kept and not shown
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

// 8 bits of each part, from 5
constexpr uint32_t larger(uint32_t v) { return v * 1053 >> 7; }
static_assert([] {
  for (uint32_t v = 0; v < 32; ++v)
    if (larger(v) != v * 255 / 31) return false;
  return true;
}());
uint32_t whole(uint16_t c) { return larger(c & 31) | larger(c >> 5 & 31) << 8 | larger(c >> 10 & 31) << 16; }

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

  // larger points: how many one takes, across and down
  uint32_t coarse(int which) const { return (r[0x26] >> (4 * which) & 15) + 1u; }
  static void spread(Line& out, uint32_t by) {
    for (uint32_t x = 0; x < 256; ++x) out[x] = out[x - x % by];
  }

  void text(int n, int y, Line& out) const {
    const uint16_t c = r[4 + n];
    if (c & 0x40) y -= y % int(coarse(1));
    const uint32_t chars = tiles(c), map = screens(c), wide = c >> 14 & 1, tall = c >> 15 & 1;
    const uint32_t sx = r[8 + n * 2] & 511, sy = (r[9 + n * 2] + uint32_t(y)) & 511;
    const uint32_t row = map + (sy >> 3 & 31) * 64 + (tall && sy & 256 ? (wide ? 0x1000 : 0x800) : 0);
    const bool deep = c & 0x80, own = control >> 30 & 1;
    const uint32_t slot = uint32_t(n) + (n < 2 && c & 0x2000 ? 2 : 0);
    const uint32_t ty = sy & 7;
    // a tile at a time: its eight points lie side by side
    for (uint32_t x = 0u - (sx & 7), tile = sx >> 3; int32_t(x) < 256; x += 8, ++tile) {
      const uint16_t entry = background<uint16_t>(row + (tile & 31) * 2 + (wide && tile & 32 ? 0x800 : 0));
      const uint32_t down = entry & 0x800 ? 7 - ty : ty, turn = entry & 0x400 ? 7 : 0;
      if (deep) {
        const uint64_t points = background<uint64_t>(chars + (entry & 1023) * 64 + down * 8);
        if (!points) continue;
        for (uint32_t i = 0; i < 8; ++i)
          if (const uint8_t v = uint8_t(points >> (i ^ turn) * 8); v && x + i < 256) out[x + i] = own ? extended(slot, (entry >> 12) * 256u + v) : color(v);
      } else {
        const uint32_t points = background<uint32_t>(chars + (entry & 1023) * 32 + down * 4);
        if (!points) continue;
        for (uint32_t i = 0; i < 8; ++i)
          if (const uint32_t v = points >> (i ^ turn) * 4 & 15; v && x + i < 256) out[x + i] = color((entry >> 12) * 16u + v);
      }
    }
  }

  // turned and scaled: `kind` 0 tiles of one byte, 1 tiles of two, 2 a picture of 256 colors, 3 a picture of its own colors
  void turned(int n, int kind, int y, Line& out) const {
    const uint16_t c = r[4 + n];
    const uint16_t* m = r + 0x10 + (n - 2) * 8;
    const uint32_t size = c >> 14;
    const uint32_t wide = kind == 4 ? 512u << (size & 1) : kind < 2 ? 128u << size : size == 0 ? 128 : size == 1 ? 256 : 512, tall = kind == 4 ? 1024u >> (size & 1) : kind < 2 ? wide : size == 0 ? 128 : size == 3 ? 512 : 256;
    const uint32_t chars = tiles(c), map = kind < 2 ? screens(c) : (c >> 8 & 31) * 0x4000;
    int32_t px = reference[e][n - 2][0], py = reference[e][n - 2][1];
    if (const int past = c & 0x40 ? y % int(coarse(1)) : 0) px -= past * int16_t(m[1]), py -= past * int16_t(m[3]);
    for (uint32_t x = 0; x < 256; ++x, px += int16_t(m[0]), py += int16_t(m[2])) {
      uint32_t ux = uint32_t(px >> 8), uy = uint32_t(py >> 8);
      if (c & 0x2000) ux &= wide - 1, uy &= tall - 1;
      else if (ux >= wide || uy >= tall) continue;
      if (kind == 4) {  // the whole of the four large banks
        if (const uint8_t i = fetch<uint8_t>(kVram + uy * wide + ux)) out[x] = color(i);
      } else if (kind == 3) {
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

  // `sheer`: 1 mixes with what is behind, more than 1 by that less one
  void sprites(int y, Line& out, std::array<uint8_t, 256>& order, std::array<uint8_t, 256>& sheer, std::array<bool, 256>& cut, bool& any_sheer) const {
    static constexpr uint8_t kSizes[3][4][2] = {{{8, 8}, {16, 16}, {32, 32}, {64, 64}}, {{16, 8}, {32, 8}, {32, 16}, {64, 32}}, {{8, 16}, {8, 32}, {16, 32}, {32, 64}}};
    const uint32_t list = kOam + uint32_t(e) * 0x400;
    for (uint32_t n = 0; n < 128; ++n) {
      const uint16_t a = fetch<uint16_t>(list + n * 8), b = fetch<uint16_t>(list + n * 8 + 2), c = fetch<uint16_t>(list + n * 8 + 4);
      const bool turns = a & 0x100;
      if ((!turns && a & 0x200) || a >> 14 == 3) continue;
      const int w = kSizes[a >> 14][b >> 14][0], h = kSizes[a >> 14][b >> 14][1], twice = turns && a & 0x200 ? 2 : 1;
      int row = (y - (a & 255)) & 255;
      if (row >= h * twice) continue;
      const bool large = a & 0x1000 && r[0x26] >> 8;
      if (large) row = std::max(0, row - y % int(coarse(3)));
      const int mode = a >> 10 & 3;
      const int left = (b & 511) - (b & 256 ? 512 : 0);
      const bool deep = a & 0x2000;
      const uint8_t priority = c >> 10 & 3;
      int16_t m[4] = {256, 0, 0, 256};
      if (turns)
        for (uint32_t i = 0; i < 4; ++i) m[i] = fetch<int16_t>(list + (b >> 9 & 31) * 32u + 6 + i * 8);
      if (!turns && mode != 3 && !large) {  // most of them: a tile at a time
        const uint32_t uy = uint32_t(b & 0x2000 ? h - 1 - row : row), turn = b & 0x1000 ? 7 : 0, tile = c & 1023, size = deep ? 64 : 32;
        const uint32_t first = (control & 0x10 ? tile * (32u << (control >> 20 & 3)) + (uy >> 3) * uint32_t(w >> 3) * size : tile * 32 + (uy >> 3) * 1024) + (uy & 7) * (size / 8);
        for (int t = 0; t < w >> 3; ++t) {
          const int to = left + t * 8;
          if (to <= -8 || to >= 256) continue;
          const uint32_t at = first + uint32_t(turn ? (w >> 3) - 1 - t : t) * size;
          const uint64_t points = deep ? sprite<uint64_t>(at) : sprite<uint32_t>(at);
          if (!points) continue;
          for (uint32_t i = 0; i < 8; ++i) {
            const size_t x = size_t(to + int(i));
            const uint32_t index = deep ? uint32_t(points >> (i ^ turn) * 8 & 255) : uint32_t(points >> (i ^ turn) * 4 & 15);
            if (!index || x >= 256) continue;
            if (mode == 2) {
              cut[x] = true;
              continue;
            }
            if (out[x] && order[x] <= priority) continue;
            if (!deep) out[x] = color(256 + (c >> 12) * 16u + index);
            else if (control >> 31) {
              const int32_t base = views.sprite_palettes[e];
              out[x] = (base < 0 ? 0 : fetch<uint16_t>(uint32_t(base) + ((c >> 12) * 256u + index) * 2)) | kSolid;
            } else out[x] = color(256 + index);
            order[x] = priority, sheer[x] = mode == 1, any_sheer |= mode == 1;
          }
        }
        continue;
      }
      any_sheer |= mode & 1;
      for (int i = std::max(0, -left); i < w * twice && left + i < 256; ++i) {
        const size_t x = size_t(left + i);
        if (mode != 2 && out[x] && order[x] <= priority) continue;
        const int column = large ? std::max(0, i - int(x % coarse(2))) : i;
        int tx = column, ty = row;
        if (turns) {
          const int dx = column - w * twice / 2, dy = row - h * twice / 2;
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
        if (!v) continue;
        if (mode == 2) cut[x] = true;
        else out[x] = v, order[x] = priority, sheer[x] = uint8_t(mode == 1 ? 1 : mode == 3 ? (c >> 12) + 2 : 0);
      }
    }
  }

  // by point, what may show there: the four backgrounds, the sprites, and whether colors may be mixed
  void windows(int y, const std::array<bool, 256>& cut, std::array<uint8_t, 256>& allowed) const {
    if (!(control & 0xE000)) return allowed.fill(63);
    allowed.fill(r[0x25] & 63);
    if (control & 0x8000)
      for (size_t x = 0; x < 256; ++x)
        if (cut[x]) allowed[x] = r[0x25] >> 8 & 63;
    for (int n = 1; n >= 0; --n) {
      if (!(control >> (13 + n) & 1)) continue;
      const int left = r[0x20 + n] >> 8, right = r[0x20 + n] & 255, top = r[0x22 + n] >> 8, bottom = r[0x22 + n] & 255;
      if (top <= bottom ? y < top || y >= bottom : y < top && y >= bottom) continue;
      for (int x = left; x < (right < left ? 256 : right); ++x) allowed[size_t(x)] = r[0x24] >> (8 * n) & 63;
    }
  }

  static uint16_t mix(uint16_t a, uint32_t of_a, uint16_t b, uint32_t of_b, int shift) {
    // the three parts side by side, with room between them
    const uint32_t v = (apart(a) * of_a + apart(b) * of_b) >> shift, over = shift == 5 ? 0 : v & 0x04008020;  // (by 32nds they always add up to 32)
    const uint32_t most = ((v & 0x03E07C1F) | (over - (over >> 5)));  // no more than 31 each
    return uint16_t(most | most >> 16) | kSolid;
  }
  static uint32_t apart(uint16_t c) { return (c | uint32_t(c) << 16) & 0x03E07C1F; }

  // `from` over what was the uppermost, where it has something and is allowed
  static void lay(const Line& from, const Line& where, uint16_t layer, Line& top, Line& its, Line& under, Line& of) {
    for (size_t x = 0; x < 256; ++x) {
      const uint16_t yes = where[x], no = uint16_t(~yes);
      under[x] = (under[x] & no) | (top[x] & yes), of[x] = (of[x] & no) | (its[x] & yes);
      top[x] = (top[x] & no) | (from[x] & yes), its[x] = (its[x] & no) | (layer & yes);
    }
  }

  // fine: the same line with the finer 3D part, if it has one
  void layers(int y, Line& out, std::array<std::vector<uint16_t>, kMostPictures>* finer = nullptr) const {
    if (control & 0x80) return out.fill(0xFFFF);
    // the kind of the third and the fourth background, by mode: 1 text, 2 turned, 3 extended
    static constexpr uint8_t kThird[8] = {1, 1, 2, 1, 2, 3, 4, 0}, kFourth[8] = {1, 2, 2, 3, 3, 3, 0, 0};
    const uint32_t mode = control & 7;
    if (mode == 7) say_once("the background mode %u is not drawn yet", mode);
    Line drawn[4], figures{};
    std::array<uint8_t, 256> order{}, sheer{}, opacity{}, allowed;
    std::array<bool, 256> cut{};
    bool any_sheer = false, sees_through = false;  // (the second: the 3D part, somewhere)
    const bool has_solid = !e && control & 8 && control & 0x100;
    for (int n = 0; n < 4; ++n) {
      if (!(control >> (8 + n) & 1)) continue;
      drawn[n].fill(0);
      if (n == 0 && has_solid) {
        const uint32_t from = r[8] & 511;
        for (uint32_t x = 0; x < 256; ++x) {
          const uint32_t sx = (x + from) & 511;
          const uint32_t v = sx < 256 ? solid[size_t(y) * 256 + sx] : 0;
          if (v >> 16) drawn[0][x] = uint16_t(v) | kSolid, opacity[x] = uint8_t(v >> 16), sees_through |= v >> 16 < 31;
        }
        continue;
      }
      const uint8_t kind = n < 2 ? (mode == 6 ? 0 : 1) : n == 2 ? kThird[mode] : kFourth[mode];
      if (kind == 1) text(n, y, drawn[n]);
      if (kind == 2) turned(n, 0, y, drawn[n]);
      if (kind == 4) turned(n, 4, y, drawn[n]);
      if (kind == 3) turned(n, !(r[4 + n] & 0x80) ? 1 : r[4 + n] & 4 ? 3 : 2, y, drawn[n]);
      if (r[4 + n] & 0x40 && coarse(0) > 1) spread(drawn[n], coarse(0));
    }
    if (control & 0x1000) sprites(y, figures, order, sheer, cut, any_sheer);
    windows(y, cut, allowed);

    // the two uppermost of each point
    Line under, who, whose, where[5];
    for (int n = 0; n < 5; ++n) {
      if (!(control >> (8 + n) & 1)) continue;
      const Line& from = n < 4 ? drawn[n] : figures;
      for (size_t x = 0; x < 256; ++x) where[n][x] = uint16_t(-int(from[x] != 0 && allowed[x] >> n & 1));
    }
    const auto figures_of = [&](int priority, Line& those) {
      for (size_t x = 0; x < 256; ++x) those[x] = where[4][x] & uint16_t(-int(order[x] == priority));
    };
    uint32_t priorities = 0;  // those the sprites of this line have
    if (control & 0x1000)
      for (size_t x = 0; x < 256; ++x) priorities |= (where[4][x] & 1u) << order[x];
    out.fill(color(0)), under.fill(kSolid), who.fill(5), whose.fill(6);
    Line those;
    for (int priority = 3; priority >= 0; --priority) {
      for (int n = 3; n >= 0; --n)
        if (control >> (8 + n) & 1 && (r[4 + n] & 3) == priority) lay(drawn[n], where[n], uint16_t(n), out, who, under, whose);
      if (priorities >> priority & 1) figures_of(priority, those), lay(figures, those, 4, out, who, under, whose);
    }

    const uint32_t how = r[0x28], effect = how >> 6 & 3;
    const uint32_t first = std::min(16, r[0x29] & 31), second = std::min(16, r[0x29] >> 8 & 31), by = std::min(16, r[0x2A] & 31);
    const bool mixes = any_sheer || (effect && how & 63);  // or every point stays as it is, but for the 3D part's
    const auto mixed = [&](uint16_t over, uint16_t its, uint16_t below, uint16_t of, size_t x, uint8_t opaque) -> uint16_t {
      if (!mixes && (opaque >= 31 || its != 0 || !has_solid)) return over;
      const bool can_mix = how >> (8 + of) & 1 && of < 6;
      if (its == 4 && sheer[x] && can_mix) {
        if (sheer[x] == 1) return mix(over, first, below, second, 4);
        return mix(over, sheer[x] - 1u, below, 17u - sheer[x], 4);
      }
      if (its == 0 && has_solid && can_mix && opaque < 31) return mix(over, opaque + 1u, below, 31u - opaque, 5);
      if (allowed[x] & 32 && how >> its & 1) {
        // (the 3D part mixes by its own opacity alone, as above)
        if (effect == 1 && can_mix && !(its == 0 && has_solid)) return mix(over, first, below, second, 4);
        if (effect == 2) return mix(over, 16 - by, 0x7FFF, by, 4);
        if (effect == 3) return mix(over, 16 - by, 0, 0, 4);
      }
      return over;
    };
    // a whole line of it, the 3D part as if nothing showed through
    const auto all_mixed = [&](const Line& over, const Line& its, const Line& below, const Line& of, Line& to) {
      to = over;
      if (effect && how & 63) {
        const uint32_t firsts = effect == 1 && has_solid ? how & 62 : how & 63, seconds = effect == 1 ? how >> 8 & 63 : 127;
        const uint32_t of_over = effect == 1 ? first : 16 - by, of_below = effect == 1 ? second : by;
        const uint32_t instead = effect == 2 ? 0x7FFF : 0, keeps = effect == 1 ? 0xFFFF : 0;
        for (size_t x = 0; x < 256; ++x) {
          const uint32_t yes = 0u - (uint32_t(allowed[x]) >> 5 & firsts >> its[x] & seconds >> of[x] & 1);
          to[x] = uint16_t((to[x] & ~yes) | (mix(over[x], of_over, uint16_t((below[x] & keeps) | instead), of_below, 4) & yes));
        }
      }
      if (any_sheer)
        for (size_t x = 0; x < 256; ++x)
          if (sheer[x] && its[x] == 4) to[x] = mixed(over[x], 4, below[x], of[x], x, 31);
    };
    if (finer && has_solid) {
      has_solid_here = true;
      if (y == 0) sides_shown = sides_now, sides_now = false, in_front = deep = 0;
      // the two uppermost without the 3D part, and how many are over it
      Line over, below, its, of, above;
      over.fill(color(0)), below.fill(kSolid), its.fill(5), of.fill(6), above.fill(2);
      const auto another = [&](const Line& from, const Line& there, uint16_t layer) {
        lay(from, there, layer, over, its, below, of);
        for (size_t x = 0; x < 256; ++x) above[x] = uint16_t(above[x] + (there[x] & 1));
      };
      for (int priority = 3; priority >= 0; --priority) {
        for (int n = 3; n >= 0; --n)
          if (control >> (8 + n) & 1 && (r[4 + n] & 3) == priority) {
            if (n) another(drawn[n], where[n], uint16_t(n));
            else
              for (size_t x = 0; x < 256; ++x) above[x] = allowed[x] & 1 ? 0 : above[x];
          }
        if (priorities >> priority & 1) figures_of(priority, those), another(figures, those, 4);
      }
      const size_t k = size_t(fineness);
      const size_t across = size_t(256 + 2 * side);
      const uint32_t from = r[8] & 511;
      if (to_gpu) {
        const size_t row = size_t(y) * Layers::kWide;
        const auto part = [](uint16_t a, uint32_t of_a, uint16_t b = 0, uint32_t of_b = 0) {  // 16ths of two colors, 8 bits each
          uint32_t v = 0;
          for (int i = 0; i < 3; ++i) v |= std::min(255u, ((a >> (5 * i) & 31) * of_a + (b >> (5 * i) & 31) * of_b) * 255 / (31 * 16)) << (8 * i);
          return v;
        };
        // what a point takes of a 3D part over all other layers
        const auto uppermost = [&](size_t to, size_t x, uint16_t next, uint16_t of) {
          const bool can_mix = how >> (8 + of) & 1 && of < 6, changes = allowed[x] & 32 && how & 1;
          uint32_t more = 0, stays = 16;
          if (changes && effect == 2) more = part(0x7FFF, by), stays = 16 - by;
          if (changes && effect == 3) stays = 16 - by;
          mixing->plain[to] = (mixing->plain[to] & 0xFFFFFF) | (can_mix ? 3u : 2u) << 24, mixing->more[to] = more | stays << 24, mixing->under[to] = whole(next);
        };
        Line without;
        all_mixed(over, its, below, of, without);
        uint32_t* const plain = mixing->plain.data() + row + 1;
        for (size_t x = 0; x < 256; ++x) plain[x] = whole(without[x]);
        std::fill_n(mixing->more.data() + row + 1, 256, 0), std::fill_n(mixing->under.data() + row + 1, 256, 0);
        for (size_t x = 0; x < 256; ++x) {
          if (above[x] > 1) continue;
          const size_t to = row + x + 1;
          if (above[x] == 0) uppermost(to, x, over[x], its[x]), ++in_front;
          if (above[x] != 1) continue;
          const bool can_mix = how >> 8 & 1, changes = allowed[x] & 32 && how >> its[x] & 1;
          uint32_t more = whole(over[x]), stays = 0;
          if (its[x] == 4 && sheer[x] && can_mix) more = part(over[x], sheer[x] == 1 ? first : sheer[x] - 1u), stays = sheer[x] == 1 ? second : 17u - sheer[x];
          else if (changes && effect == 1 && can_mix) more = part(over[x], first), stays = second;
          else if (changes && effect == 2) more = part(over[x], 16 - by, 0x7FFF, by);
          else if (changes && effect == 3) more = part(over[x], 16 - by);
          mixing->plain[to] |= 1u << 24, mixing->more[to] = more | stays << 24;
        }
        for (const size_t x : {size_t(0), size_t(255)}) {
          const size_t to = row + (x ? 257 : 0);
          mixing->plain[to] = whole(mixed(over[x], its[x], below[x], of[x], x, 31)), uppermost(to, x, color(0), 5);
        }
        mixing->lines[size_t(y)][2] = float(from), mixing->sides = sides_shown;
      }
      for (int view = 0; view < (to_gpu ? 0 : solid_views); ++view) {
      std::vector<uint16_t>* const fine = &(*finer)[size_t(view)];
      const std::vector<uint32_t>& solid_fine = *solid_view[size_t(view)];
      fine->resize(across * k * k);
      for (size_t x = 0; x < 256; ++x) {
        const uint16_t plain = mixed(over[x], its[x], below[x], of[x], x, 31);
        const uint32_t sx = (uint32_t(x) + from) & 511;
        // nothing over the 3D, and no effect on it: what most of a picture is
        const bool alone = above[x] == 0 && sx < 256 && !(allowed[x] & 32 && how & 1 && effect);
        for (size_t i = 0; i < k; ++i)
          for (size_t j = 0; j < k; ++j) {
            uint16_t v = plain;
            if (above[x] < 2 && sx < 256) {
              if (const uint32_t s = solid_fine[((size_t(y) * k + i) * across + size_t(side) + sx) * k + j]; alone && s >> 16 == 31) v = uint16_t(s) | kSolid;
              else if (s >> 16)
                v = above[x] ? mixed(over[x], its[x], uint16_t(s) | kSolid, 0, x, 31) : mixed(uint16_t(s) | kSolid, 0, over[x], its[x], x, uint8_t(s >> 16));
            }
            (*fine)[(i * across + size_t(side) + x) * k + j] = v;
          }
        in_front += view == 0 && above[x] == 0;
      }
      const uint32_t nothing = (r[0x350 / 2] & 0x7FFFu) | (r[0x352 / 2] & 31u) << 16;  // the color where no 3D is
      for (size_t x = 0; x < size_t(2 * side); ++x) {
        const bool leftmost = x < size_t(side);
        const size_t by = leftmost ? 0 : 255, to = leftmost ? x : x + 256;  // as the last point of the screen is
        const uint16_t plain = mixed(over[by], its[by], below[by], of[by], by, 31);
        for (size_t i = 0; i < k; ++i)
          for (size_t j = 0; j < k; ++j) {
            const uint32_t s = from ? 0 : solid_fine[((size_t(y) * k + i) * across + to) * k + j];
            deep += view == 0 && s >> 16 && s != nothing;
            (*fine)[(i * across + to) * k + j] = !sides_shown ? 0 : s >> 16 ? mixed(uint16_t(s) | kSolid, 0, color(0), 5, by, uint8_t(s >> 16)) : plain;
          }
      }
      }
      // a wider view is only shown where there is one: the 3D is what the screen shows, and it goes on beyond its sides
      if (y == 191) sides_now = side && in_front * 4 > 256 * 192 && (to_gpu ? gpu_beyond * 3 > 1 : size_t(deep) * 3 > size_t(2 * side) * 192 * k * k);
    }
    if (mixes) {
      const Line over = out;
      all_mixed(over, who, under, whose, out);
      if (sees_through)
        for (size_t x = 0; x < 256; ++x)
          if (who[x] == 0 && opacity[x] < 31) out[x] = mixed(over[x], 0, under[x], whose[x], x, opacity[x]);
    } else if (sees_through)
      for (size_t x = 0; x < 256; ++x) out[x] = mixed(out[x], who[x], under[x], whose[x], x, opacity[x]);
  }

  // what this engine draws goes to video memory as well
  void capture(int y, const Line& drawn) const {
    const uint32_t c = r[0x32] | uint32_t(r[0x33]) << 16;
    const uint32_t size = c >> 20 & 3, wide = size ? 256 : 128, tall = size == 0 ? 128 : size * 64;
    if (uint32_t(y) >= tall) return;
    const uint32_t to = kVram + (c >> 16 & 3) * 0x20000, row = uint32_t(y) * wide * 2;
    const uint32_t from = kVram + (control >> 18 & 3) * 0x20000 + ((control >> 16 & 3) == 2 ? 0 : (c >> 26 & 3) * 0x8000);
    const uint32_t source = c >> 29 & 3, a = std::min(16u, c & 31), b = std::min(16u, c >> 8 & 31);
    for (uint32_t x = 0; x < wide; ++x) {
      uint16_t one = drawn[x] | kSolid, other = 0;
      if (c >> 24 & 1) {
        const uint32_t v = solid[size_t(y) * 256 + x];
        one = uint16_t((v & 0x7FFF) | (v >> 16 ? kSolid : 0));
      }
      if (source && c >> 25 & 1) other = sent_line[x];
      else if (source) other = fetch<uint16_t>(kVram + (((from - kVram) & 0x60000) | ((from - kVram + row + x * 2) & 0x1FFFF)));
      uint16_t v = source == 0 ? one : other;
      if (source >= 2) {
        const uint32_t of_one = one & kSolid ? a : 0, of_other = other & kSolid ? b : 0;
        v = uint16_t((mix(one, of_one, other, of_other, 4) & 0x7FFF) | (of_one || of_other ? kSolid : 0));
      }
      std::memcpy(memory + to + (((c >> 18 & 3) * 0x8000 + row + x * 2) & 0x1FFFF), &v, 2);
      if (keeping && x < 256) keeping->points[size_t(y) * 256 + x] = v;
    }
  }

  void line(int y, uint32_t* pixels, int screen) const {
    Line out;
    const bool lit = power & 1 && power & (e ? 0x200 : 2);
    const uint32_t show = control >> 16 & (e ? 1 : 3);
    const bool captures = !e && r[0x33] & 0x8000;
    Line drawn;
    static std::array<std::vector<uint16_t>, kMostPictures> finer;
    for (auto& f : finer) f.clear();
    const bool better = fineness > 1 || side || pictures_each || to_gpu;
    if (to_gpu && !e && y == 0) mixing = std::make_shared<Layers>();
    has_solid_here = false;
    if (!e && y == 0) {
      const uint32_t c = r[0x32] | uint32_t(r[0x33]) << 16;
      keeping = to_gpu && captures && (c >> 20 & 3) == 3 && !(c >> 29 & 3) ? &kept[kept_last ^= 1] : nullptr;
      if (keeping) keeping->of = {}, keeping->planned = nullptr;
      only_solid = c >> 24 & 1, hidden = keeping && show != 1 && !only_solid ? std::make_shared<Layers>() : nullptr;
    }
    if (!e && !captures) keeping = nullptr;
    if (hidden && keeping && !e) {
      mixing.swap(hidden), layers(y, drawn, &finer), mixing.swap(hidden);
      hidden->screen = has_solid_here ? 1 : hidden->screen, hidden->lines[size_t(y)][0] = 1, hidden->lines[size_t(y)][1] = 0;
      has_solid_here = false;
    } else if (show == 1 || captures) layers(y, drawn, !e && better && show == 1 ? &finer : nullptr);
    if (captures) capture(y, drawn);
    switch (show) {
      case 1: out = drawn; break;
      case 2:
        for (uint32_t x = 0; x < 256; ++x) out[x] = fetch<uint16_t>(kVram + (control >> 18 & 3) * 0x20000 + (uint32_t(y) * 256 + x) * 2);
        break;
      case 3: out = sent_line; break;
      default: out.fill(0xFFFF);
    }
    const uint32_t bright = r[0x36] >> 14, by = std::min(16, r[0x36] & 31);
    uint32_t shades[32];
    for (uint32_t i = 0; i < 32; ++i) {
      uint32_t v = i << 3 | i >> 2;
      if (bright == 1) v += (255 - v) * by / 16;
      if (bright == 2) v -= v * by / 16;
      shades[i] = lit ? v : 0;
    }
    const auto seen = [&](uint16_t from) {
      if (!from) return 0xFF000000;  // beyond the screen, not even its brightness counts
      return 0xFF000000 | shades[from & 31] | shades[from >> 5 & 31] << 8 | shades[from >> 10 & 31] << 16;
    };
    for (size_t x = 0; x < 256; ++x) pixels[x] = seen(out[x] | kSolid);
    if (e) return;
    if (to_gpu) {
      if (!has_solid_here)
        for (size_t x = 0; x < 256; ++x) {
          mixing->plain[size_t(y) * Layers::kWide + x + 1] = whole(out[x]);
        }
      else mixing->screen = screen;
      mixing->lines[size_t(y)][0] = !lit ? 0 : bright == 1 || bright == 2 ? float(16 - by) / 16 : 1, mixing->lines[size_t(y)][1] = lit && bright == 1 ? float(by) / 16 : 0;
      return;
    }
    const size_t k = size_t(fineness), part = smooth_edges && k % 2 == 0 ? 2 : 1, shown = k / part, across = size_t(256 + 2 * side), wide = across * shown;
    for (int view = 0; view < solid_views; ++view) {
    FinePicture& fine_picture = fine_pictures[size_t(view)];
    const std::vector<uint16_t>& fine = finer[size_t(view)];
    if (y == 0) fine_picture.screen = 0, fine_picture.scale = int(shown), fine_picture.wide = int(across);
    if (!better) return;
    fine_picture.pixels.resize(wide * 192 * shown);
    uint32_t* const to = fine_picture.pixels.data() + size_t(y) * shown * wide;
    if (fine.empty()) {
      for (size_t n = 0; n < wide * shown; ++n) {
        const size_t x = n % wide / shown - size_t(side);  // (beyond the sides: a very large one)
        to[n] = x < 256 ? pixels[x] : 0xFF000000;
      }
      continue;
    }
    fine_picture.screen = screen;
    if (part == 1) {
      for (size_t n = 0; n < fine.size(); ++n) to[n] = seen(fine[n]);
      continue;
    }
    for (size_t i = 0; i < shown; ++i)
      for (size_t x = 0; x < wide; ++x) {
        const uint16_t* four = &fine[(i * 2 * across * k) + x * 2];
        const uint32_t all[4] = {seen(four[0]), seen(four[1]), seen(four[across * k]), seen(four[across * k + 1])};
        uint32_t two = 0, one = 0;  // red and blue; green
        for (uint32_t c : all) two += c & 0xFF00FF, one += c >> 8 & 0xFF;
        to[i * wide + x] = 0xFF000000 | ((two + 0x20002) >> 2 & 0xFF00FF) | (one + 2) >> 2 << 8;
      }
    }
  }
};

// a 3D part and nothing else
std::shared_ptr<const Layers> bare() {
  static const std::shared_ptr<const Layers> its = [] {
    const auto l = std::make_shared<Layers>();
    l->screen = 1, l->alone = true, l->both.fill(0xFF000000), l->plain.fill(2u << 24), l->more.fill(16u << 24), l->under.fill(0);
    for (auto& line : l->lines) line = {1, 0, 0, 0};
    return l;
  }();
  return its;
}

// Is a screen, or a part of it, one of those kept before? Then it is shown as it was drawn
void look_for_kept(Layers& l) {
  gpu_repeated.fill({});
  size_t most = 0;
  const Kept* found = nullptr;
  const auto whole_one = [](uint16_t c) {
    uint32_t v = 0xFF000000;
    for (int i = 0; i < 3; ++i) v |= ((c >> (5 * i) & 31) << 3 | (c >> (5 * i + 2) & 7)) << (8 * i);
    return v;
  };
  for (const Kept& k : kept)
    for (int screen = 1; screen <= 2; ++screen) {
      if (!k.of.picture || screen == l.screen) continue;
      const uint32_t* const shown = l.both.data() + (screen == 2 ? 256 * 192 : 0);
      size_t same = 0, drawn = 0;
      for (size_t i = 0; i < k.points.size(); ++i) {
        const bool some = k.points[i] & 0x7FFF;
        drawn += some, same += some && shown[i] == whole_one(k.points[i]);
      }
      // a large part of the screen, or about all of something small
      if (same > most && (same > 256 * 192 / 8 || (same >= 256 && same * 4 >= drawn * 3))) most = same, found = &k, l.repeated = screen;
    }
  if (!found) return;
  uint32_t* const shown = l.both.data() + (l.repeated == 2 ? 256 * 192 : 0);
  for (size_t i = 0; i < found->points.size(); ++i)
    if (found->points[i] & kSolid && shown[i] == whole_one(found->points[i])) shown[i] &= 0xFFFFFF;
  gpu_repeated.fill(found->of);
  if (found->fills) copied_at[size_t(l.repeated == 1)] = solid_drawn;
  if (!found->planned || found->planned->each != pictures_each) return;
  if (solid_views == 1)
    for (int i = 1; i < pictures_each; ++i) gpu_pictures[size_t(i)] = gpu_pictures[0];
  solid_views = pictures_each;
  for (int i = 0; i < solid_views; ++i) gpu_repeated[size_t(i)].picture = found->planned->at(solid_drawn, i);
}

void take_reference(int e, int n, int axis) {
  const uint16_t* r = io[0] + e * 0x800 + 0x14 + n * 8 + axis * 2;
  reference[e][n][axis] = int32_t((r[0] | uint32_t(r[1]) << 16) << 4) >> 4;
}

}  // namespace

void video_reset() {
  std::memset(reference, 0, sizeof reference);
  for (Kept& k : kept) k.of = {}, k.planned = nullptr;
  copied_at.fill(-100);
  keeping = nullptr, hidden = nullptr, gpu_repeated.fill({});
}

void video_register_written(int engine, uint32_t offset) {
  if (offset >= 0x28 && offset < 0x40 && offset & 8) take_reference(engine, offset >= 0x38, offset >> 2 & 1);
}

void draw_line(int y, Picture& picture) {
  const bool above = power & 0x8000;
  // a capture asked for halfway waits for the next picture
  static bool capturing;
  if (y == 0) capturing = io[0][0x66 / 2] & 0x8000;
  const uint16_t asked = io[0][0x66 / 2];
  if (!capturing) io[0][0x66 / 2] &= 0x7FFF;
  for (int e = 0; e < 2; ++e) {
    if (y == 0)
      for (int n = 0; n < 2; ++n) take_reference(e, n, 0), take_reference(e, n, 1);
    Engine(e).line(y, ((e == 0) == above ? picture.top : picture.bottom).data() + y * 256, (e == 0) == above ? 1 : 2);
    for (int n = 0; n < 2; ++n)
      for (int axis = 0; axis < 2; ++axis) reference[e][n][axis] += int16_t(io[0][e * 0x800 + 0x10 + n * 8 + 1 + axis * 2]);
  }
  if (to_gpu && y == 191 && mixing) {
    std::copy(picture.top.begin(), picture.top.end(), mixing->both.begin()), std::copy(picture.bottom.begin(), picture.bottom.end(), mixing->both.begin() + 256 * 192);
    for (int i = 0; i < solid_views; ++i)
      if (gpu_pictures[size_t(i)]) gpu_pictures[size_t(i)]->layers = mixing;
    if (!mixing->screen) solid_views = 1;  // it was not shown: nothing moved
    look_for_kept(*mixing);
    const auto whole = gpu_planned ? gpu_planned->pictures.back() : solid_views == 1 ? gpu_pictures[0] : nullptr;
    if (keeping && whole) {
      const std::shared_ptr<const Layers> around = only_solid ? bare() : hidden ? hidden : mixing;
      const bool plain = std::all_of(around->lines.begin(), around->lines.end(), [](const auto& line) { return line[0] == 1 && line[1] == 0; });
      if (around->screen && plain) {
        keeping->of = {whole, around};
        const auto covered = std::count_if(keeping->points.begin(), keeping->points.end(), [](uint16_t v) { return v & kSolid; });
        keeping->fills = covered * 20 >= 256 * 192 * 19;
        if (keeping->fills) keeping->planned = gpu_planned;
      }
    }
    keeping = nullptr, hidden = nullptr;
    mixing = nullptr;
  }
  io[0][0x66 / 2] = y == 191 && capturing ? asked & 0x7FFF : asked;
}

}  // namespace ds
