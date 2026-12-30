// Where a vertex program puts a model, for draws that turn out to be outside of the picture: part of vertex_batch.cpp.
// Most programs' positions are matrices times the vertex's place, so that each part of the position is so much times each
// part of that place, plus so much. Followed with those amounts rather than with vertices, a program gives them at once for
// all of a draw, and with the box the model is in they tell whether any of it can be inside. Bones chosen by the
// vertex are told where every vertex chooses the same; more than one array of places is not.
#pragma once

#include "vertex_path.hpp"

#include <cmath>

namespace picanative::vertex_batch {

struct Placing {
  struct Step {
    Instruction i;
    uint8_t mask;
    int32_t counter;
  };
  std::vector<Step> steps;
  std::vector<uint8_t> first; // registers' parts read before anything is put there
  uint8_t outputs[4];
  uint32_t inputs = 0; // read, of those with an array
};

std::shared_ptr<const Placing> placing(const Program& program, const Decided& decided, uint32_t arrays, const int (&outputs)[4]) {
  uint64_t wanted = 0;
  for (const int o : outputs) {
    if (o < 0) return nullptr;
    wanted |= uint64_t{1} << o;
  }
  Path path;
  if (!path.follow(program.code, program.entry, decided.booleans, decided.integers, wanted, true)) return nullptr;
  // from the end, what the position is made of: where vertices part ways for anything else is left out, and where they do
  // on the way to it, it is not told
  auto out = std::make_shared<Placing>();
  Ids live;
  for (const int o : outputs) live.set(128u + static_cast<uint32_t>(o));
  for (size_t n = path.steps.size(); n-- > 0;) {
    const Step& s = path.steps[n];
    if (s.kind != Step::Compute || s.i->what == Do::Cmp) continue;
    const Instruction& i = *s.i;
    const uint32_t to = i.what == Do::Mova ? 194u : i.to * 4u;
    uint8_t mask = 0;
    for (uint32_t k = 0; k < (i.what == Do::Mova ? 2u : 4u); ++k)
      if ((s.mask >> k & 1) && live[to + k]) mask |= static_cast<uint8_t>(1u << k), live.reset(to + k);
    if (!mask) continue;
    if (!s.all || i.what == Do::LitP || i.what == Do::Dst || i.what == Do::Ex2 || i.what == Do::Lg2 || out->steps.size() == 40) return nullptr;
    const auto reads = [&](const Operand& o, uint32_t parts) {
      if (o.uniform && (o.index == 1 || o.index == 2)) live.set(193u + o.index);
      if (o.uniform) return;
      for (uint32_t k = 0; k < 4; ++k)
        if (!(parts >> k & 1)) continue;
        else if (o.reg >= 16) live.set(o.reg * 4u + o.part[k]);
        else out->inputs |= arrays & 1u << o.reg;
    };
    const uint32_t parts = i.what == Do::Dp3 || i.what == Do::Dph ? 7u : i.what == Do::Dp4 ? 15u : i.what == Do::Rcp || i.what == Do::Rsq ? 1u : mask;
    reads(i.a, parts);
    if (i.what != Do::Mov && i.what != Do::Mova && i.what != Do::Flr && i.what != Do::Rcp && i.what != Do::Rsq) reads(i.b, i.what == Do::Dph ? 15u : parts);
    if (i.what == Do::Mad) reads(i.c, parts);
    out->steps.push_back({i, mask, s.counter});
  }
  std::reverse(out->steps.begin(), out->steps.end());
  if (live[194] || live[195]) return nullptr;
  for (uint32_t id = 64; id < 192; ++id)
    if (live[id]) out->first.push_back(static_cast<uint8_t>(id));
  for (int k = 0; k < 4; ++k) out->outputs[k] = static_cast<uint8_t>(128 + outputs[k]);
  return out;
}

uint32_t inputs_of(const Placing& of) { return of.inputs; }

bool place(const Placing& of, const float (*uniforms)[4], const float (*values)[4], uint32_t input, const float (&largest)[4], Placed (&position)[4]) {
  typedef float Four __attribute__((vector_size(16)));
  struct Amount {
    Four times;
    float plus, size;
    bool fixed;
  };
  static thread_local Amount parts[192]; // (each put there before it is read)
  int32_t address[2] = {};
  bool told = true;
  const auto constant = [](float v) { return Amount{Four{}, v, std::fabs(v), true}; };
  for (const uint8_t id : of.first) parts[id] = constant(id < 128 && id % 4 == 3 ? 1.0f : 0.0f);
  const auto times = [&](const Amount& a, const Amount& b) {
    const Amount &by = a.fixed ? a : b, &v = a.fixed ? b : a;
    told &= by.fixed;
    return Amount{v.times * by.plus, v.plus * by.plus, v.size * by.size, v.fixed};
  };
  const auto sum = [](const Amount& a, const Amount& b) { return Amount{a.times + b.times, a.plus + b.plus, a.size + b.size, a.fixed && b.fixed}; };
  for (const Placing::Step& s : of.steps) {
    const Instruction& i = s.i;
    const auto get = [&](const Operand& o, int part) {
      const uint32_t p = o.part[part];
      Amount v;
      if (o.uniform) {
        const int64_t n = int64_t{o.reg} + (o.index == 0 ? 0 : o.index == 3 ? s.counter : address[o.index - 1]);
        v = constant(n >= 0 && n < 96 ? uniforms[n][p] : 0.0f);
      } else if (o.reg >= 16) {
        v = parts[o.reg * 4u + p];
      } else if (o.reg == input) {
        v = {Four{}, 0, largest[p], false}, v.times[p] = 1;
      } else {
        v = constant(values[o.reg][p]);
      }
      if (o.negated) v.times = -v.times, v.plus = -v.plus;
      return v;
    };
    const auto a = [&](int k) { return get(i.a, k); };
    const auto b = [&](int k) { return get(i.b, k); };
    const auto alone = [&](const Amount& v) { return told &= v.fixed, v.plus; };
    Amount made[4];
    const auto each = [&](auto&& f) {
      for (int k = 0; k < 4; ++k)
        if (s.mask >> k & 1) made[k] = f(k);
    };
    const auto same = [&](const Amount& v) { each([&](int) { return v; }); };
    const auto dot3 = [&] { return sum(sum(times(a(0), b(0)), times(a(1), b(1))), times(a(2), b(2))); };
    switch (i.what) {
    case Do::Mov: each(a); break;
    case Do::Add: each([&](int k) { return sum(a(k), b(k)); }); break;
    case Do::Mul: each([&](int k) { return times(a(k), b(k)); }); break;
    case Do::Mad: each([&](int k) { return sum(times(a(k), b(k)), get(i.c, k)); }); break;
    case Do::Dp3: same(dot3()); break;
    case Do::Dp4: same(sum(dot3(), times(a(3), b(3)))); break;
    case Do::Dph: same(sum(dot3(), b(3))); break;
    // of what is the same for every vertex only
    case Do::Max: each([&](int k) { const float x = alone(a(k)), y = alone(b(k)); return constant(x > y ? x : y); }); break;
    case Do::Min: each([&](int k) { const float x = alone(a(k)), y = alone(b(k)); return constant(x < y ? x : y); }); break;
    case Do::Sge: each([&](int k) { return constant(alone(a(k)) >= alone(b(k)) ? 1.0f : 0.0f); }); break;
    case Do::Slt: each([&](int k) { return constant(alone(a(k)) < alone(b(k)) ? 1.0f : 0.0f); }); break;
    case Do::Flr: each([&](int k) { return constant(std::floor(alone(a(k)))); }); break;
    case Do::Mova:
      for (int k = 0; k < 2; ++k)
        if (s.mask >> k & 1) {
          const float at = alone(a(k));
          address[k] = std::fabs(at) < 1e6f ? static_cast<int32_t>(at) : -1000;
        }
      if (!told) return false;
      continue;
    case Do::Rcp: same(constant(1.0f / alone(a(0)))); break;
    case Do::Rsq: same(constant(1.0f / std::sqrt(alone(a(0))))); break;
    default: told = false;
    }
    if (!told) return false;
    for (uint32_t k = 0; k < 4; ++k)
      if (s.mask >> k & 1) parts[i.to * 4u + k] = made[k];
  }
  for (int k = 0; k < 4; ++k) {
    const Amount& v = parts[of.outputs[k]];
    if (!std::isfinite(v.size)) return false;
    std::memcpy(position[k].times, &v.times, 16);
    position[k].plus = v.plus, position[k].size = v.size;
  }
  return true;
}

} // namespace picanative::vertex_batch
