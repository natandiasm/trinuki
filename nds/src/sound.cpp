// The sound: sixteen channels, two captures, and what comes out of the speakers, 32768 times a second.
#include <algorithm>
#include <cstring>

#include "ds.hpp"

namespace ds {

std::vector<int16_t> sound;

namespace {

constexpr int64_t kSample = 1024;  // cycles of the ARM7's clock between two of them

struct Channel {
  uint32_t control = 0, from = 0, words = 0;
  uint16_t timer = 0, loop = 0;
  bool on = false;
  uint32_t ticks = 0;  // of the channel's timer, since its last step
  int64_t at = 0;      // the next piece of sound; below 0 it has not begun
  int32_t now = 0;     // what it gives, 16 bits
  uint32_t word = 0, word_at = 0xFFFFFFFF;
  int32_t value = 0, index = 0, loop_value = 0, loop_index = 0;  // ADPCM
  uint16_t noise = 0;
};
Channel channels[16];

struct Capture {
  uint8_t control = 0;
  uint32_t to = 0;
  uint16_t words = 0;
  uint32_t ticks = 0, at = 0, waiting = 0;
};
Capture captures[2];
uint16_t master, bias;
int64_t made_until;

constexpr int16_t kSteps[89] = {
    7,    8,    9,    10,   11,   12,   13,   14,   16,   17,   19,   21,   23,   25,   28,   31,   34,   37,   41,   45,   50,   55,   60,
    66,   73,   80,   88,   97,   107,  118,  130,  143,  157,  173,  190,  209,  230,  253,  279,  307,  337,  371,  408,  449,  494,  544,
    598,  658,  724,  796,  876,  963,  1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
constexpr int8_t kNext[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

uint32_t word_of(Channel& c, uint32_t n) {
  if (c.word_at != n) c.word = dma_read(Arm7, c.from + n * 4, true), c.word_at = n;
  return c.word;
}

void begin(Channel& c, int n) {
  c.on = true, c.ticks = 0, c.now = 0, c.word_at = 0xFFFFFFFF, c.noise = 0x7FFF;
  c.at = (c.control >> 29 & 3) == 3 ? 0 : -3;  // it takes some steps to fill
  if ((c.control >> 29 & 3) == 3 && n < 8) c.on = false;
}

void step(Channel& c, int n) {
  const uint32_t format = c.control >> 29 & 3;
  if (format == 3) {
    if (n < 14) {
      c.now = uint32_t(c.at++ & 7) >= 7 - (c.control >> 24 & 7) && (c.control >> 24 & 7) != 7 ? 0x7FFF : -0x7FFF;
    } else {
      const bool out = c.noise & 1;
      c.noise = uint16_t(c.noise >> 1 ^ (out ? 0x6000 : 0));
      c.now = out ? -0x7FFF : 0x7FFF;
    }
    return;
  }
  if (c.at < 0) {
    ++c.at;
    return;
  }
  const uint32_t each = format == 0 ? 4 : format == 1 ? 2 : 8, end = (c.loop + c.words) * each;
  if (format == 2 && c.at == 0) {
    const uint32_t head = word_of(c, 0);
    c.value = int16_t(head), c.index = std::min(88, int(head >> 16 & 127));
    c.at = 8;
  }
  if (uint64_t(c.at) >= end) {
    if ((c.control >> 27 & 3) == 1 && c.words) {
      c.at = std::max<int64_t>(c.loop * each, format == 2 ? 8 : 0);
      if (format == 2) c.value = c.loop_value, c.index = c.loop_index;
    } else {
      c.on = false;
      if (!(c.control & 0x8000)) c.now = 0;
      return;
    }
  }
  const uint32_t at = uint32_t(c.at++), w = word_of(c, at / each);
  if (format == 0) c.now = int32_t(w >> (at % 4 * 8) << 24) >> 16;
  else if (format == 1) c.now = int16_t(w >> (at % 2 * 16));
  else {
    if (at == uint32_t(c.loop) * 8) c.loop_value = c.value, c.loop_index = c.index;
    const uint32_t v = w >> (at % 8 * 4) & 15;
    const int32_t by = kSteps[c.index];
    int32_t change = by >> 3;
    if (v & 1) change += by >> 2;
    if (v & 2) change += by >> 1;
    if (v & 4) change += by;
    c.value = v & 8 ? std::max(c.value - change, -0x7FFF) : std::min(c.value + change, 0x7FFF);
    c.index = std::clamp(c.index + kNext[v & 7], 0, 88);
    c.now = c.value;
  }
}

void capture(Capture& c, int n, int32_t mixed) {
  const uint32_t each = c.control & 8 ? 4 : 2, words = std::max<uint32_t>(1, c.words), period = 0x10000u - channels[n * 2 + 1].timer;
  c.ticks += uint32_t(kSample / 2);
  while (c.control & 0x80 && c.ticks >= period) {
    c.ticks -= period;
    const int32_t v = std::clamp(c.control & 2 ? channels[n * 2].now : mixed, -0x8000, 0x7FFF);
    const uint32_t part = c.at % each;
    if (part == 0) c.waiting = 0;
    c.waiting |= each == 4 ? uint32_t(v >> 8 & 255) << (part * 8) : uint32_t(v & 0xFFFF) << (part * 16);
    if (part == each - 1) dma_write(Arm7, c.to + c.at / each * 4, c.waiting, true);
    if (++c.at >= words * each) {
      c.at = 0;
      if (c.control & 4) c.control &= 0x7F;
    }
  }
}

// a DSi mixes what its other processor plays into it, so many eighths of each
void mix_in() {
  const uint32_t how = dsi_sound();
  const auto its = dsp_sound(how >> 13 & 1);
  const int32_t own = int32_t(std::min(how & 15, 8u));
  if (own == 8) return;
  for (size_t side = 0; side < 2; ++side) {
    int16_t& v = sound[sound.size() - 2 + side];
    v = int16_t((v * own + its[side] * (8 - own)) / 8);
  }
}

void sample() {
  if (!(master & 0x8000)) {
    sound.push_back(0), sound.push_back(0);
    return;
  }
  int64_t left = 0, right = 0, alone[2][2] = {};  // the channels 1 and 3 may go out by themselves
  for (int n = 0; n < 16; ++n) {
    Channel& c = channels[n];
    if (c.on) {
      const uint32_t period = 0x10000u - c.timer;
      for (c.ticks += uint32_t(kSample / 2); c.on && c.ticks >= period; c.ticks -= period) step(c, n);
    }
    if (!c.now) continue;
    static constexpr uint8_t kLess[4] = {0, 1, 2, 4};
    const auto whole = [](uint32_t v) { return int64_t(v == 127 ? 128 : v); };
    const int64_t v = (int64_t(c.now) * whole(c.control & 127)) >> kLess[c.control >> 8 & 3];
    const int64_t to_right = whole(c.control >> 16 & 127), l = v * (128 - to_right) >> 14, r = v * to_right >> 14;
    if (n == 1 || n == 3) alone[n / 2][0] = l, alone[n / 2][1] = r;
    if ((n == 1 && master & 0x1000) || (n == 3 && master & 0x2000)) continue;
    left += l, right += r;
  }
  for (int n = 0; n < 2; ++n)
    if (captures[n].control & 0x80) capture(captures[n], n, int32_t(std::clamp<int64_t>(n ? right : left, -0x8000, 0x7FFF)));
  const int64_t loud = (master & 127) == 127 ? 128 : master & 127;
  const auto out = [&](uint32_t from, int64_t mixed, int side) {
    const int64_t v = from == 0 ? mixed : from == 1 ? alone[0][side] : from == 2 ? alone[1][side] : alone[0][side] + alone[1][side];
    sound.push_back(int16_t(std::clamp<int64_t>(v * loud >> 7, -0x8000, 0x7FFF)));
  };
  out(master >> 8 & 3, left, 0), out(master >> 10 & 3, right, 1);
}

}  // namespace

void sound_reset() {
  for (auto& c : channels) c = {};
  for (auto& c : captures) c = {};
  master = 0, bias = 0x200, made_until = 0;
  sound.clear();
}

void sound_until(int64_t time) {
  for (; made_until + kSample <= time; made_until += kSample) {
    sample();
    if (dsi) mix_in();
  }
}

// 0x400 to 0x51F, on the ARM7
uint16_t sound_read(uint32_t at) {
  if (at < 0x500) {
    const Channel& c = channels[at >> 4 & 15];
    if ((at & 15) == 0) return uint16_t(c.control);
    if ((at & 15) == 2) return uint16_t((c.control >> 16 & 0x7FFF) | uint32_t(c.on) << 15);
    return 0;
  }
  switch (at) {
    case 0x500: return master;
    case 0x504: return bias;
    case 0x508: return uint16_t(captures[0].control | captures[1].control << 8);
    case 0x510: case 0x518: return uint16_t(captures[at >> 3 & 1].to);
    case 0x512: case 0x51A: return uint16_t(captures[at >> 3 & 1].to >> 16);
  }
  return 0;
}

void sound_write(uint32_t at, uint16_t v) {
  if (at < 0x500) {
    const int n = at >> 4 & 15;
    Channel& c = channels[n];
    switch (at & 15) {
      case 0: c.control = (c.control & 0xFFFF0000) | v; break;
      case 2:
        c.control = (c.control & 0xFFFF) | uint32_t(v) << 16;
        if (!(v >> 15)) c.on = false, c.now = 0;
        else if (!c.on) begin(c, n);
        break;
      case 4: c.from = (c.from & 0x07FF0000) | (v & 0xFFFC); break;
      case 6: c.from = (c.from & 0xFFFF) | uint32_t(v & 0x7FF) << 16; break;
      case 8: c.timer = v; break;
      case 10: c.loop = v; break;
      case 12: c.words = (c.words & 0x3F0000) | v; break;
      case 14: c.words = (c.words & 0xFFFF) | uint32_t(v & 63) << 16; break;
    }
    return;
  }
  if (at == 0x500) master = v & 0xBF7F;
  if (at == 0x504) bias = v & 0x3FF;
  if (at == 0x508)
    for (int n = 0; n < 2; ++n) {
      Capture& c = captures[n];
      const uint8_t control = uint8_t(v >> (8 * n)) & 0x8F;
      if (control & 0x80 && !(c.control & 0x80)) c.ticks = c.at = 0;
      c.control = control;
    }
  if (at >= 0x510 && at < 0x520) {
    Capture& c = captures[at >> 3 & 1];
    if ((at & 7) == 0) c.to = (c.to & 0x07FF0000) | (v & 0xFFFC);
    if ((at & 7) == 2) c.to = (c.to & 0xFFFF) | uint32_t(v & 0x7FF) << 16;
    if ((at & 7) == 4) c.words = v;
  }
}

}  // namespace ds
