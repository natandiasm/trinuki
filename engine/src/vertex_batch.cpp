#include "picanative/vertex_batch.hpp"

#include "picanative/draw.hpp"
#include "picanative/shadergen.hpp"
#include "picanative/vertex.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#if defined(__linux__)
#include <sched.h>
#endif

namespace picanative::vertex_batch {
namespace {

constexpr uint32_t kLanes = 16;
typedef float F __attribute__((vector_size(kLanes * 4)));
typedef int32_t I __attribute__((vector_size(kLanes * 4)));
struct Wide { F c[4]; };
struct Flags { I x, y; };

inline F all(float v) { return F{v, v, v, v, v, v, v, v, v, v, v, v, v, v, v, v}; }
inline F pick(I where, F a, F b) { return (F)((where & (I)a) | (~where & (I)b)); }
inline F larger(F a, F b) { return pick(a > b, a, b); }
inline F smaller(F a, F b) { return pick(a < b, a, b); }
inline F product(F a, F b, bool exact) { // 0 times infinity is 0, where one may come up
  const F p = a * b;
  return exact ? pick((p != p) & (a == a) & (b == b), all(0), p) : p;
}

enum class Do : uint8_t { Add, Dp3, Dp4, Dph, Dst, Ex2, Lg2, LitP, Mul, Sge, Slt, Flr, Max, Min, Rcp, Rsq, Mova, Mov, Cmp, Mad, Flow, Nothing };

struct Operand {
  uint8_t reg = 0;   // as Batch::regs has them, or a uniform's number
  bool uniform = false;
  uint8_t index = 0; // the address register added to a uniform's number, from 1
  uint8_t part[4] = {0, 1, 2, 3};
  bool negated = false;
};
struct Instruction {
  Do what = Do::Nothing;
  bool exact = false;
  uint8_t to = 0, mask = 0; // Batch::regs'; x the lowest bit
  Operand a, b, c;
  uint32_t word = 0;
};

} // namespace

namespace {
struct Uniforms {
  float vectors[96][4];
  uint8_t integers[4][4];
  uint32_t booleans;
};
} // namespace
} // namespace picanative::vertex_batch

#include "vertex_native.hpp"
#include "vertex_straight.hpp"

namespace picanative::vertex_batch {

struct Program {
  std::vector<Instruction> code; // up to the last one it can come to
  uint32_t entry = 0;
#if defined(__aarch64__) && defined(__linux__)
  mutable Natives natives; // made as draws ask, by run()
#endif
};

namespace {

inline uint32_t bits(I where) {
  uint32_t out = 0;
  for (uint32_t l = 0; l < kLanes; ++l) out |= (where[l] ? 1u : 0u) << l;
  return out;
}

struct Block {
  uint32_t end, back, repeats, start;
  int32_t step;
  bool loop;
};

struct Batch {
  Wide regs[48]; // inputs, temporaries, outputs
  Flags flags;
  I address[2];
  int32_t counter;
  uint32_t depth, pc;
  Block blocks[32];
};

// an operand's parts where they lie, or in `room` when they are not there as such
struct Source {
  const F* from;
  const uint8_t* part;
  const F& operator[](int k) const { return from[part[k]]; }
};

inline Source read(const Batch& s, const Uniforms& u, const Operand& from, Wide& room) {
  static constexpr uint8_t kInOrder[4] = {0, 1, 2, 3};
  if (!from.uniform) {
    const F* in = s.regs[from.reg].c;
    if (!from.negated) return {in, from.part};
    for (int k = 0; k < 4; ++k) room.c[k] = -in[from.part[k]];
    return {room.c, kInOrder};
  }
  static constexpr float kNone[4] = {};
  const auto at = [&](int64_t n) { return n >= 0 && n < 96 ? u.vectors[n] : kNone; };
  const float* number = kNone;
  if (from.index == 0 || from.index == 3) {
    number = at(int64_t{from.reg} + (from.index ? s.counter : 0));
  } else {
    const I& address = s.address[from.index - 1];
    const int32_t first = address[0];
    if (bits(address != I{} + first) != 0) { // most often one bone for them all
      for (uint32_t l = 0; l < kLanes; ++l) {
        const float* in = at(int64_t{from.reg} + address[l]);
        for (int k = 0; k < 4; ++k) room.c[k][l] = from.negated ? -in[from.part[k]] : in[from.part[k]];
      }
      return {room.c, kInOrder};
    }
    number = at(int64_t{from.reg} + first);
  }
  for (int k = 0; k < 4; ++k) room.c[k] = all(from.negated ? -number[from.part[k]] : number[from.part[k]]);
  return {room.c, kInOrder};
}

template <typename Of> F each(F a, const Of& of) {
  for (uint32_t l = 0; l < kLanes; ++l) a[l] = of(a[l]);
  return a;
}

I compare(uint32_t mode, F a, F b) {
  switch (mode) {
  case 0: return a == b;
  case 1: return a != b;
  case 2: return a < b;
  case 3: return a <= b;
  case 4: return a > b;
  case 5: return a >= b;
  default: return I{} == I{};
  }
}

I whole(F a) {
  I out;
  for (uint32_t l = 0; l < kLanes; ++l) out[l] = a[l] == a[l] ? static_cast<int32_t>(std::clamp(a[l], -2147483648.0f, 2147483520.0f)) : 0;
  return out;
}

I condition(const Batch& s, uint32_t word) {
  const I x = word >> 25 & 1 ? s.flags.x : ~s.flags.x, y = word >> 24 & 1 ? s.flags.y : ~s.flags.y;
  switch (word >> 22 & 3) {
  case 0: return x | y;
  case 1: return x & y;
  case 2: return x;
  default: return y;
  }
}

// To the program's end for the lanes of `live`, their outputs into `done`. Blocks end and return as geometry.cpp's
void execute(const Program& program, const Uniforms& u, Batch& s, uint32_t live, Wide (&done)[16], uint32_t& budget) {
  const auto finish = [&] {
    if (live == (1u << kLanes) - 1) return void(std::memcpy(done, s.regs + 32, sizeof done));
    I where;
    for (uint32_t l = 0; l < kLanes; ++l) where[l] = live >> l & 1 ? -1 : 0;
    for (int i = 0; i < 16; ++i)
      for (int k = 0; k < 4; ++k) done[i].c[k] = pick(where, s.regs[32 + i].c[k], done[i].c[k]);
  };
  const auto enter = [](Batch& b, const Block& block) {
    if (b.depth < 32) b.blocks[b.depth++] = block;
  };
  for (; budget > 0; --budget) {
    while (s.depth && s.pc == s.blocks[s.depth - 1].end) {
      Block& b = s.blocks[s.depth - 1];
      s.counter += b.step;
      if (b.repeats == 0) s.pc = b.back, --s.depth;
      else --b.repeats, s.pc = b.start;
    }
    if (s.pc >= program.code.size()) return finish();
    const Instruction& i = program.code[s.pc++];
    if (i.what == Do::Flow) {
      const uint32_t word = i.word, op = word >> 26, to = word >> 10 & 0xFFF, n = word & 0xFF, next = s.pc;
      const auto set = [&] { return (u.booleans >> (word >> 22 & 0xF) & 1) != 0; };
      if (op == 0x22) return finish();
      if (op == 0x29) { // loop
        const uint8_t* count = u.integers[word >> 22 & 3];
        s.counter = count[1];
        enter(s, {to + 1, to + 1, count[0], next, static_cast<int8_t>(count[2]), true});
        continue;
      }
      // what a branch does, taken or not
      const auto go = [&](Batch& b, bool taken) {
        switch (op) {
        case 0x20: case 0x23: // break, breakc
          while (taken && b.depth) {
            const Block block = b.blocks[--b.depth];
            if (!block.loop) continue;
            b.pc = block.back;
            break;
          }
          break;
        case 0x24: case 0x25: case 0x26: // call, callc, callu
          if (taken) enter(b, {to + n, next, 0, to, 0, false}), b.pc = to;
          break;
        case 0x27: case 0x28: // ifu, ifc
          if (taken) enter(b, {std::max(to, next), to + n, 0, next, 0, false});
          else enter(b, {to + n, to + n, 0, to, 0, false}), b.pc = to;
          break;
        default: // jmpc, jmpu
          if (taken) b.pc = to;
        }
      };
      if (op == 0x20 || op == 0x24) { go(s, true); continue; }
      if (op == 0x26 || op == 0x27) { go(s, set()); continue; }
      if (op == 0x2D) { go(s, set() != static_cast<bool>(n & 1)); continue; }
      const uint32_t taken = bits(condition(s, word)) & live;
      if (taken != 0 && taken != live) { // the lanes that take it go on by themselves
        Batch apart = s;
        go(apart, true);
        execute(program, u, apart, taken, done, budget);
        live &= ~taken;
        go(s, false);
      } else {
        go(s, taken != 0);
      }
      continue;
    }
    if (i.what == Do::Nothing) continue;
    Wide room[3];
    F* const to = s.regs[i.to].c;
    const uint32_t mask = i.mask;
    const Source a = read(s, u, i.a, room[0]);
    // a value for each part, all made before any is stored: an instruction may read what it writes
    const auto parts = [&](const auto& f) __attribute__((always_inline)) {
      if (mask == 15) {
        const F x = f(0), y = f(1), z = f(2), w = f(3);
        to[0] = x, to[1] = y, to[2] = z, to[3] = w;
      } else if (mask == 7) {
        const F x = f(0), y = f(1), z = f(2);
        to[0] = x, to[1] = y, to[2] = z;
      } else {
        F t[4];
        for (int k = 0; k < 4; ++k)
          if (mask >> k & 1) t[k] = f(k);
        for (int k = 0; k < 4; ++k)
          if (mask >> k & 1) to[k] = t[k];
      }
    };
    const auto same = [&](F v) __attribute__((always_inline)) {
      for (int k = 0; k < 4; ++k)
        if (mask >> k & 1) to[k] = v;
    };
    switch (i.what) { // those with one operand
    case Do::Mov: parts([&](int k) { return a[k]; }); continue;
    case Do::Mova:
      if (mask & 1) s.address[0] = whole(a[0]);
      if (mask & 2) s.address[1] = whole(a[1]);
      continue;
    case Do::Rcp: same(all(1) / a[0]); continue;
    case Do::Rsq: same(all(1) / each(a[0], [](float x) { return std::sqrt(x); })); continue;
    case Do::Ex2: same(each(a[0], [](float x) { return std::exp2(x); })); continue;
    case Do::Lg2: same(each(a[0], [](float x) { return std::log2(x); })); continue;
    case Do::Flr: parts([&](int k) { return each(a[k], [](float x) { return std::floor(x); }); }); continue;
    case Do::LitP: {
      const F x = a[0], y = a[1], w = a[3];
      s.flags.x = x >= all(0), s.flags.y = w >= all(0);
      const F t[4] = {larger(x, all(0)), smaller(all(127.9961f), larger(all(-127.9961f), y)), all(0), larger(w, all(0))};
      parts([&](int k) { return t[k]; });
      continue;
    }
    default: break;
    }
    const Source b = read(s, u, i.b, room[1]);
    const auto dot3 = [&]() __attribute__((always_inline)) {
      if (i.exact) return product(a[0], b[0], true) + product(a[1], b[1], true) + product(a[2], b[2], true);
      return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    switch (i.what) {
    case Do::Add: parts([&](int k) { return a[k] + b[k]; }); continue;
    case Do::Mul:
      if (i.exact) parts([&](int k) { return product(a[k], b[k], true); });
      else parts([&](int k) { return a[k] * b[k]; });
      continue;
    case Do::Mad: {
      const Source c = read(s, u, i.c, room[2]);
      if (i.exact) parts([&](int k) { return product(a[k], b[k], true) + c[k]; });
      else parts([&](int k) { return a[k] * b[k] + c[k]; });
      continue;
    }
    case Do::Dp3: same(dot3()); continue;
    case Do::Dp4: same(dot3() + product(a[3], b[3], i.exact)); continue;
    case Do::Dph: same(dot3() + b[3]); continue;
    case Do::Dst: {
      const F t[4] = {all(1), product(a[1], b[1], i.exact), a[2], b[3]};
      parts([&](int k) { return t[k]; });
      continue;
    }
    case Do::Sge: parts([&](int k) { return pick(a[k] >= b[k], all(1), all(0)); }); continue;
    case Do::Slt: parts([&](int k) { return pick(a[k] < b[k], all(1), all(0)); }); continue;
    case Do::Max: parts([&](int k) { return larger(a[k], b[k]); }); continue;
    case Do::Min: parts([&](int k) { return smaller(a[k], b[k]); }); continue;
    case Do::Cmp:
      s.flags.x = compare(i.word >> 24 & 7, a[0], b[0]), s.flags.y = compare(i.word >> 21 & 7, a[1], b[1]);
      continue;
    default: continue;
    }
  }
  finish();
}

// the inputs of `count` vertices from `first` on, as draw::fill_general lays them out
void fetch(const Work& w, const draw::DrawUniforms& du, uint32_t first, uint32_t count, Wide* v) {
  for (uint32_t i = 0; i < 16; ++i) {
    const uint32_t f = i < 12 ? du.loaders[i][3] : du.loaders[i - 12][2];
    if (f == 0) {
      for (int k = 0; k < 4; ++k) v[i].c[k] = all(du.defaults[i][k]);
      continue;
    }
    const uint32_t* array_of = du.loaders[f >> 20 & 15];
    const uint32_t kind = f >> 16 & 3, parts = (f >> 18 & 3) + 1, size = kind < 2 ? 1 : kind == 2 ? 2 : 4;
    for (uint32_t k = parts; k < 4; ++k) v[i].c[k] = all(k == 3 ? 1.0f : 0.0f);
    for (uint32_t l = 0; l < count; ++l) {
      const size_t at = size_t{array_of[0]} + size_t{first + l} * array_of[1] + (f & 0xFFFF);
      if (at + parts * size > w.arena_bytes) {
        for (uint32_t k = 0; k < parts; ++k) v[i].c[k][l] = 0;
        continue;
      }
      const uint8_t* from = w.arena + at;
      for (uint32_t k = 0; k < parts; ++k, from += size) {
        float value;
        if (kind == 3) {
          std::memcpy(&value, from, 4);
        } else if (kind == 2) {
          int16_t raw;
          std::memcpy(&raw, from, 2);
          value = raw;
        } else {
          value = kind == 1 ? static_cast<float>(*from) : static_cast<float>(static_cast<int8_t>(*from));
        }
        v[i].c[k][l] = value;
      }
    }
    for (uint32_t l = count; l < kLanes; ++l) // the lanes left over: as the last, not to branch apart
      for (uint32_t k = 0; k < parts; ++k) v[i].c[k][l] = v[i].c[k][count - 1];
  }
}

struct Native;
void shade(const Work& w, uint32_t first, uint32_t end, const Native* native) {
  draw::DrawUniforms du;
  std::memcpy(&du, w.draw, sizeof du);
  Uniforms u;
  std::memcpy(&u, w.uniforms, sizeof u);
#if defined(__aarch64__) && defined(__linux__)
  if (native && native->one.run) {
    first = shade_native(w, *native, du, u, first, end, [&](uint32_t from, uint32_t to) { shade(w, from, to, nullptr); });
    if (first >= end) return;
  }
#endif
  (void)native;
  Batch s;
  Wide none{};
  none.c[3] = all(1);
  for (; first < end; first += kLanes) {
    const uint32_t count = std::min(end - first, kLanes);
    fetch(w, du, first, count, s.regs);
    std::fill(s.regs + 16, s.regs + 32, none);
    std::memset(s.regs + 32, 0, 16 * sizeof(Wide));
    s.flags = Flags{}, s.address[0] = s.address[1] = I{}, s.counter = 0, s.depth = 0, s.pc = w.program->entry;
    Wide o[16];
    uint32_t budget = 65536;
    execute(*w.program, u, s, (1u << kLanes) - 1, o, budget);
    const auto output = [&](uint32_t semantic) {
      const uint32_t place = du.loaders[4 + semantic / 4][2] >> (semantic % 4 * 8) & 0xFF;
      return place > 63 ? all(0) : o[place >> 2].c[place & 3];
    };
    const F x = output(0), y = output(1), z = output(2), pw = output(3), up = all(du.clip[2]) * y + all(du.clip[3]) * pw;
    const F beyond = all(du.clip_plane[0]) * x + all(du.clip_plane[1]) * y + all(du.clip_plane[2]) * z + all(du.clip_plane[3]) * pw;
    const F row[draw::kWorkedVectors * 4] = {
        all(du.clip[0]) * x + all(du.clip[1]) * pw, du.loaders[10][2] ? -up : up, -z, pw,
        output(8), output(9), output(10), output(11), output(12), output(13), output(14), output(15),
        output(4), output(5), output(6), output(7), output(18), output(19), output(20), output(16),
        output(22), output(23), beyond, all(0)};
    float* to = w.out + size_t{first} * draw::kWorkedVectors * 4;
    for (uint32_t l = 0; l < count; ++l)
      for (uint32_t k = 0; k < draw::kWorkedVectors * 4; ++k) *to++ = row[k][l];
  }
}

const Native* native_of(const Work& w) {
#if defined(__aarch64__) && defined(__linux__)
  draw::DrawUniforms du;
  std::memcpy(&du, w.draw, sizeof du);
  Uniforms u;
  std::memcpy(&u, w.uniforms, sizeof u);
  return w.program->natives.of(w.program->code, w.program->entry, du, u);
#else
  (void)w;
  return nullptr;
#endif
}

// a few threads that wait for work, beside those that ask
struct Pool {
  static constexpr uint32_t kPart = 256, kAlone = 1024; // vertices: fewer than these are not worth waking a thread for
  struct Part { Work work; const Native* native; uint32_t first, end; size_t* left; };
  std::deque<Part> parts;
  size_t vertices = 0; // in `parts`
  size_t asleep = 0;   // threads
  bool over = false;
  std::mutex lock;
  std::condition_variable wake, done;
  std::vector<std::thread> threads;

  Pool() {
    const uint32_t cores = std::max(std::thread::hardware_concurrency(), 1u);
    for (uint32_t i = 1; i < std::min(cores, 4u); ++i) threads.emplace_back([this] { serve(); });
  }
  ~Pool() {
    { const std::lock_guard held(lock); over = true; }
    wake.notify_all();
    for (std::thread& t : threads) t.join();
  }
  void take(std::unique_lock<std::mutex>& held) {
    const Part p = parts.front();
    parts.pop_front(), vertices -= p.end - p.first;
    const bool more = asleep && vertices > kAlone;
    held.unlock();
    if (more) wake.notify_one(); // each wakes the next
    shade(p.work, p.first, p.end, p.native);
#if defined(__aarch64__) && defined(__linux__)
    if (p.native) check(p);
#endif
    held.lock();
    if (--*p.left == 0) done.notify_all();
  }
#if defined(__aarch64__) && defined(__linux__)
  // PN_LOG_SLOW (which the app sets): one part in 64 made by the program's own code is made again by execute(), and a
  // difference told. Only a phone runs that code; a game's objects that came and went on one could be its doing
  static void check(const Part& p) {
    static const bool on = std::getenv("PN_LOG_SLOW") != nullptr;
    static std::atomic<uint64_t> parts{0}, differ{0};
    if (!on) return;
    const uint64_t index = parts.fetch_add(1, std::memory_order_relaxed);
    if (index % 64 != 0) return;
    constexpr size_t per = draw::kWorkedVectors * 4;
    std::vector<float> again(size_t{p.end} * per);
    Work w = p.work;
    w.out = again.data();
    shade(w, p.first, p.end, nullptr);
    const auto bits = [](float q) { uint32_t b; if (q != q) return 0x7FC00000u; if (q == 0) q = 0; std::memcpy(&b, &q, 4); return b; };
    for (size_t at = size_t{p.first} * per; at < size_t{p.end} * per; ++at) {
      if (bits(again[at]) == bits(p.work.out[at])) continue;
      const uint64_t n = differ.fetch_add(1, std::memory_order_relaxed);
      if (n < 20)
        std::fprintf(stderr, "[picanative] vertices made by own code differ from execute(): vertex %zu of %u, part %zu, %g against %g (program of %zu words from %u)\n",
                     at / per, p.work.vertices, at % per, p.work.out[at], again[at], p.work.program->code.size(), p.work.program->entry);
      break;
    }
    const uint64_t checked = index / 64 + 1;
    if (checked % 4096 == 0) std::fprintf(stderr, "[picanative] vertices made by own code checked: %llu parts, %llu differ\n", (unsigned long long)checked, (unsigned long long)differ.load());
  }
#endif
  void serve() {
#if defined(__linux__)
    cpu_set_t every; // the thread that asks may be kept to some of the cores, and this one began with the same
    std::memset(&every, 0xFF, sizeof every);
    sched_setaffinity(0, sizeof every, &every);
#endif
    std::unique_lock held(lock);
    while (!over) {
      if (!parts.empty()) take(held);
      else ++asleep, wake.wait(held), --asleep;
    }
  }
  void add(const Work& w, size_t& left) {
    bool call = false;
    {
      const std::lock_guard held(lock);
      const Native* native = native_of(w);
      for (uint32_t at = 0; at < w.vertices; at += kPart) parts.push_back({w, native, at, std::min(at + kPart, w.vertices), &left}), ++left;
      vertices += w.vertices;
      call = asleep && vertices > kAlone;
    }
    if (call) wake.notify_one();
  }
  void finish(size_t& left) {
    std::unique_lock held(lock);
    while (left)
      if (!parts.empty()) take(held);
      else done.wait(held);
  }
};

Pool& pool() {
  static Pool one;
  return one;
}

} // namespace

std::shared_ptr<const Program> decode(const pica::ShaderUnit& given) {
  auto out = std::make_shared<Program>();
  const pica::ShaderUnit unit = shadergen::reachable(given);
  size_t length = pica::kProgramSize;
  while (length && !unit.program[length - 1]) --length;
  out->code.resize(length);
  out->entry = unit.entry_point;
  const auto operand = [&](uint32_t reg, uint32_t index, uint32_t d, int which) {
    static constexpr int kShifts[3] = {5, 14, 23};
    Operand o;
    o.uniform = reg >= 32, o.reg = static_cast<uint8_t>(o.uniform ? reg - 32 : reg), o.index = static_cast<uint8_t>(o.uniform ? index : 0);
    for (int k = 0; k < 4; ++k) o.part[k] = d >> (kShifts[which] + 6 - 2 * k) & 3;
    o.negated = d >> (kShifts[which] - 1) & 1;
    return o;
  };
  const auto mask = [](uint32_t d) { return static_cast<uint8_t>((d >> 3 & 1) | (d >> 1 & 2) | (d << 1 & 4) | (d << 3 & 8)); };
  for (uint32_t pc = 0; pc < length; ++pc) {
    Instruction& i = out->code[pc];
    const uint32_t word = unit.program[pc], op = word >> 26;
    i.word = word;
    if (op >= 0x30) {
      const bool third = op < 0x38;
      const uint32_t d = unit.descriptors[word & 0x1F], index = word >> 22 & 3;
      i.what = Do::Mad, i.to = word >> 24 & 0x1F, i.mask = mask(d);
      i.a = operand(word >> 17 & 0x1F, 0, d, 0);
      i.b = third ? operand(word >> 12 & 0x1F, 0, d, 1) : operand(word >> 10 & 0x7F, index, d, 1);
      i.c = third ? operand(word >> 5 & 0x7F, index, d, 2) : operand(word >> 5 & 0x1F, 0, d, 2);
      continue;
    }
    if (op >= 0x20 && op <= 0x2D) {
      i.what = op == 0x21 || op == 0x2A || op == 0x2B ? Do::Nothing : Do::Flow;
      continue;
    }
    static constexpr Do kDo[0x1C] = {Do::Add, Do::Dp3, Do::Dp4, Do::Dph, Do::Dst, Do::Ex2, Do::Lg2, Do::LitP, Do::Mul, Do::Sge, Do::Slt, Do::Flr, Do::Max, Do::Min,
                                     Do::Rcp, Do::Rsq, Do::Nothing, Do::Nothing, Do::Mova, Do::Mov, Do::Nothing, Do::Nothing, Do::Nothing, Do::Nothing,
                                     Do::Dph, Do::Dst, Do::Sge, Do::Slt};
    i.what = op >= 0x2E ? Do::Cmp : op < 0x1C ? kDo[op] : Do::Nothing;
    const uint32_t d = unit.descriptors[word & 0x7F], index = word >> 19 & 3;
    const bool second = op >= 0x18 && op <= 0x1B;
    i.a = second ? operand(word >> 14 & 0x1F, 0, d, 0) : operand(word >> 12 & 0x7F, index, d, 0);
    i.b = second ? operand(word >> 7 & 0x7F, index, d, 1) : operand(word >> 7 & 0x1F, 0, d, 1);
    i.to = word >> 21 & 0x1F, i.mask = mask(d);
  }
  // the temporaries that may hold an infinity: what these four give, and what is computed from it (as shadergen_vertex.cpp)
  uint32_t unsafe = 0;
  const auto risky = [&](const Operand& o) { return !o.uniform && o.reg >= 16 && (unsafe >> (o.reg - 16) & 1); };
  for (uint32_t before = ~0u; before != unsafe;) {
    before = unsafe;
    for (const Instruction& i : out->code) {
      if (i.what >= Do::Cmp && i.what != Do::Mad) continue;
      if (i.what == Do::Mova || i.what == Do::Sge || i.what == Do::Slt || i.to < 16) continue;
      if (i.what == Do::Rcp || i.what == Do::Rsq || i.what == Do::Ex2 || i.what == Do::Lg2 || risky(i.a) || risky(i.b) || (i.what == Do::Mad && risky(i.c)))
        unsafe |= 1u << (i.to - 16);
    }
  }
  for (Instruction& i : out->code) {
    i.exact = risky(i.a) || risky(i.b);
    i.to = i.to < 16 ? i.to + 32 : i.to; // the outputs last
  }
#if defined(__aarch64__) && defined(__linux__)
  out->natives.look(out->code);
#endif
  return out;
}

Straight straight(const Program& program, const Decided& decided, uint64_t outputs) {
  Straight out;
  Path path;
  if (!path.follow(program.code, program.entry, decided.booleans, decided.integers, outputs, true)) return out;
  Writer writer(path, outputs);
  out.text = writer.make();
  out.inputs = writer.inputs, out.leaner = writer.leaner, out.there = true;
  return out;
}

} // namespace picanative::vertex_batch

#include "vertex_place.hpp"

namespace picanative::vertex_batch {

Decided decides(const Program& program, const pica::ShaderUnit& unit) {
  Decided out;
  for (const Instruction& i : program.code) {
    if (i.what != Do::Flow) continue;
    const uint32_t op = i.word >> 26;
    if (op == 0x26 || op == 0x27 || op == 0x2D) out.booleans |= unit.bool_uniforms & 1u << (i.word >> 22 & 0xF);
    if (op == 0x29) std::memcpy(out.integers[i.word >> 22 & 3], unit.int_uniforms[i.word >> 22 & 3].data(), 3);
  }
  return out;
}

void Making::add(const Work& work) {
  if (work.vertices) any_ = true, pool().add(work, left_);
}

void Making::finish() {
  if (std::exchange(any_, false)) pool().finish(left_);
}

namespace {

typedef float Place __attribute__((vector_size(16)));
typedef int32_t Bits __attribute__((vector_size(16)));

// where a vertex is, as the triangles need it
struct Corner {
  float x, y, w;    // x and y in pixels from the middle where w is good for it, else w is 0
  uint32_t outside; // of which of the six edges, a bit each
};

template <uint32_t kType> float part(const uint8_t* at, uint32_t k) {
  if constexpr (kType == vertex::Float) {
    float v;
    return std::memcpy(&v, at + k * 4, 4), v;
  } else if constexpr (kType == vertex::Short) {
    int16_t v;
    return std::memcpy(&v, at + k * 2, 2), v;
  } else {
    return kType == vertex::Byte ? static_cast<float>(static_cast<int8_t>(at[k])) : static_cast<float>(at[k]);
  }
}

template <uint32_t kType> void corners(const Model& m, float least, Corner* out, uint32_t first, uint32_t end) {
  Place times[4], plus;
  for (int k = 0; k < 4; ++k) {
    plus[k] = m.position[k].plus;
    for (int part = 0; part < 4; ++part) times[part][k] = m.position[k].times[part];
  }
  if (m.parts < 4) plus += times[3]; // a fourth part not there is 1, the others 0
  const float w_size = m.position[3].size;
  // the GPU's sums are rounded otherwise
  const Place unsure = {(m.position[0].size + w_size) * 1e-5f, (m.position[1].size + w_size) * 1e-5f, (m.position[2].size + w_size) * 1e-5f, INFINITY};
  const uint8_t* at = m.vertices + size_t{first} * m.stride;
  for (uint32_t v = first; v < end; ++v, at += m.stride) {
    Place p = plus + times[0] * part<kType>(at, 0);
    if (m.parts > 1) p += times[1] * part<kType>(at, 1);
    if (m.parts > 2) p += times[2] * part<kType>(at, 2);
    if (m.parts > 3) p += times[3] * part<kType>(at, 3);
    const float w = p[3];
    const Bits below = p + w < -unsure, above = p - Place{w, w, 0, 0} > unsure;
    const Bits bits = (below & Bits{1, 2, 4, 0}) | (above & Bits{8, 16, 32, 0});
    Corner& c = out[v];
    c.outside = static_cast<uint32_t>(bits[0] | bits[1] | bits[2]);
    const float one = w > least ? 1.0f / w : 0.0f;
    c.x = p[0] * one * m.width * 0.5f, c.y = p[1] * one * m.height * 0.5f, c.w = one;
  }
}

float least_of(const Model& m) { return std::max({m.position[0].size, m.position[1].size, m.position[3].size}) * 1e-3f; }

void corners_of(const Model& m, Corner* out, uint32_t first, uint32_t end) {
  const float least = least_of(m);
  switch (m.type) {
  case vertex::Float: corners<vertex::Float>(m, least, out, first, end); break;
  case vertex::Short: corners<vertex::Short>(m, least, out, first, end); break;
  case vertex::Byte: corners<vertex::Byte>(m, least, out, first, end); break;
  default: corners<vertex::UnsignedByte>(m, least, out, first, end);
  }
}

// those of the triangles in names left, at its start: how many
uint32_t triangles(const Model& m, const Corner* at, uint32_t* names, uint32_t count) {
  // how far from the camera a vertex has to be for its pixel to be known well
  const float size = least_of(m) * 1e3f;
  const float way = m.cull == 1 ? 1.0f : m.cull == 2 ? -1.0f : 0.0f; // of the area of those dropped
  const float off = size * 1e-5f * std::max(m.width, m.height);      // pixels, times 1/w: how far off one may be
  uint32_t left = 0;
  for (uint32_t i = 0; i + 2 < count; i += 3) {
    const uint32_t n[3] = {names[i], names[i + 1], names[i + 2]};
    const Corner &a = at[n[0]], &b = at[n[1]], &c = at[n[2]];
    if (a.outside & b.outside & c.outside) continue;
    if (way != 0 && a.w > 0 && b.w > 0 && c.w > 0) {
      const float x1 = b.x - a.x, y1 = b.y - a.y, x2 = c.x - a.x, y2 = c.y - a.y;
      const float area = (x1 * y2 - x2 * y1) * way;
      // a GPU puts the corners on a grid of its own (1/16 of a pixel at the coarsest) first: a thin one may turn over
      const float far = std::fabs(x1) + std::fabs(y1) + std::fabs(x2) + std::fabs(y2);
      if (area > far * (0.125f + off * std::max({a.w, b.w, c.w}))) continue;
    }
    names[left] = n[0], names[left + 1] = n[1], names[left + 2] = n[2], left += 3;
  }
  return left;
}

} // namespace

uint32_t fit(const Model& m, uint32_t* names, uint32_t count) {
  static thread_local std::vector<Corner> made;
  if (made.size() < m.count) made.resize(m.count);
  corners_of(m, made.data(), 0, m.count);
  return triangles(m, made.data(), names, count);
}

struct Fitting::Made {
  Model model;
  std::unique_ptr<Corner[]> corners; // (each written before it is read)
  std::atomic<uint32_t> waiting{0}; // parts of the corners not made yet
};

namespace {
// so many vertices, or names, a part: about a tenth of a millisecond on a slow core
constexpr uint32_t kVertices = 2048, kNames = 6144;

struct Fitter {
  struct Part {
    std::shared_ptr<Fitting> fitting;
    bool corners; // else triangles
    uint32_t first, end;
  };
  std::mutex lock;
  std::condition_variable wake, done;
  std::deque<Part> parts;
  size_t busy = 0;
  bool over = false;
  std::vector<std::thread> threads;
  Fitter() {
    const uint32_t cores = std::max(std::thread::hardware_concurrency(), 1u);
    for (uint32_t i = 1; i < std::min(cores, 4u); ++i) threads.emplace_back([this] { serve(); });
  }
  ~Fitter() {
    { const std::lock_guard held(lock); over = true; }
    wake.notify_all();
    for (std::thread& t : threads) t.join();
  }
  // the triangles' parts, once all of the corners are there
  void then(const std::shared_ptr<Fitting>& f) {
    const auto count = static_cast<uint32_t>(f->names.size());
    f->left.assign((count + kNames - 1) / kNames, 0);
    {
      const std::lock_guard held(lock);
      for (uint32_t at = 0; at < count; at += kNames) parts.push_back({f, false, at, std::min(at + kNames, count)});
    }
    if (f->left.size() > 1) wake.notify_all();
  }
  void run(const Part& p) {
    Fitting& f = *p.fitting;
    Fitting::Made& m = *f.made;
    if (p.corners) {
      corners_of(m.model, m.corners.get(), p.first, p.end);
      if (m.waiting.fetch_sub(1, std::memory_order_acq_rel) == 1) then(p.fitting);
    } else {
      f.left[p.first / kNames] = triangles(m.model, m.corners.get(), f.names.data() + p.first, p.end - p.first);
    }
  }
  bool one(std::unique_lock<std::mutex>& held) {
    if (parts.empty()) return false;
    const Part p = std::move(parts.front());
    parts.pop_front(), ++busy;
    held.unlock();
    run(p);
    held.lock();
    if (!--busy && parts.empty()) done.notify_all();
    return true;
  }
  void serve() {
#if defined(__linux__)
    cpu_set_t every; // the thread that asks may be kept to some of the cores, and this one began with the same
    std::memset(&every, 0xFF, sizeof every);
    sched_setaffinity(0, sizeof every, &every);
#endif
    std::unique_lock held(lock);
    while (!over)
      if (!one(held)) wake.wait(held);
  }
};
Fitter& fitter() {
  static Fitter f;
  return f;
}
} // namespace

void fit_soon(std::shared_ptr<Fitting> f) {
  Fitter& fitter_ = fitter();
  f->made = std::make_shared<Fitting::Made>();
  Fitting::Made& m = *f->made;
  m.model = {f->position, f->vertices, f->stride, f->count, f->type, f->parts, f->cull, f->width, f->height};
  m.corners.reset(new Corner[f->count]);
  const uint32_t pieces = (f->count + kVertices - 1) / kVertices;
  if (!pieces) return f->left.assign(1, 0);
  m.waiting.store(pieces, std::memory_order_relaxed);
  {
    const std::lock_guard held(fitter_.lock);
    for (uint32_t at = 0; at < f->count; at += kVertices) fitter_.parts.push_back({f, true, at, std::min(at + kVertices, f->count)});
  }
  if (pieces > 1) fitter_.wake.notify_all();
  else fitter_.wake.notify_one();
}

void fits_done() {
  Fitter& f = fitter();
  std::unique_lock held(f.lock);
  while (f.one(held)) {} // the asking thread too, rather than wait
  f.done.wait(held, [&] { return f.parts.empty() && !f.busy; });
}

uint32_t fitted(Fitting& f) {
  uint32_t left = 0;
  for (size_t k = 0; k < f.left.size(); ++k) {
    const uint32_t* from = f.names.data() + k * kNames;
    if (left != k * kNames) std::memmove(f.names.data() + left, from, size_t{f.left[k]} * 4);
    left += f.left[k];
  }
  f.made.reset();
  return left;
}

} // namespace picanative::vertex_batch
