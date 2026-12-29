#include "picanative/geometry.hpp"

#include "picanative/vertex.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace picanative::geometry {
namespace {

using pica::ShaderUnit;
using pica::Vec4;
using Vertex = pica::CommandProcessor::Vertex;

float product(float a, float b) { // 0 times infinity is 0
  const float p = a * b;
  return p != p && a == a && b == b ? 0.0f : p;
}
float larger(float a, float b) { return a > b ? a : b; }
float smaller(float a, float b) { return a < b ? a : b; }
int32_t whole(float a) { return a == a ? static_cast<int32_t>(std::clamp(a, -2147483648.0f, 2147483520.0f)) : 0; }

bool compare(uint32_t mode, float a, float b) {
  switch (mode) {
  case 0: return a == b;
  case 1: return a != b;
  case 2: return a < b;
  case 3: return a <= b;
  case 4: return a > b;
  case 5: return a >= b;
  default: return true;
  }
}

// One run of a program: the instructions mean what shadergen_vertex.cpp
// makes of them, and blocks end and return as in its state machine.
template <typename Emit>
void execute(const ShaderUnit& unit, const std::array<Vec4, 16>& v, std::array<Vec4, 16>& o, const Emit& emit) {
  struct Block {
    uint32_t end, back, repeats, start;
    int32_t step;
    bool loop;
  };
  std::array<Vec4, 16> r;
  r.fill({0, 0, 0, 1});
  int32_t address[3] = {};
  bool cx = false, cy = false;
  Block blocks[32];
  uint32_t depth = 0, pc = unit.entry_point, vertex = 0;
  bool completes = false, reversed = false;

  const auto source = [&](uint32_t reg, uint32_t index, uint32_t descriptor, int which) {
    static constexpr int shifts[3] = {5, 14, 23};
    static constexpr Vec4 zero{};
    const Vec4* from;
    if (reg < 0x10) {
      from = &v[reg];
    } else if (reg < 0x20) {
      from = &r[reg - 0x10];
    } else {
      const int64_t at = int64_t{reg} - 0x20 + (index ? address[index - 1] : 0);
      from = at >= 0 && at < pica::kFloatUniforms ? &unit.float_uniforms[at] : &zero;
    }
    const uint32_t pattern = descriptor >> shifts[which] & 0xFF;
    const Vec4& in = *from;
    Vec4 out = in; // most read it as it is, 0x1B
    if (pattern != 0x1B) out = {in[pattern >> 6], in[pattern >> 4 & 3], in[pattern >> 2 & 3], in[pattern & 3]};
    if (descriptor >> (shifts[which] - 1) & 1)
      for (float& c : out) c = -c;
    return out;
  };
  const auto store = [&](uint32_t reg, uint32_t mask, const Vec4& value) {
    Vec4& to = reg < 0x10 ? o[reg] : r[reg - 0x10];
    if ((mask & 0xF) == 0xF) return void(to = value);
    for (int c = 0; c < 4; ++c)
      if (mask & (8 >> c)) to[c] = value[c];
  };
  const auto condition = [&](uint32_t word) {
    const bool x = cx == static_cast<bool>(word >> 25 & 1), y = cy == static_cast<bool>(word >> 24 & 1);
    switch (word >> 22 & 3) {
    case 0: return x || y;
    case 1: return x && y;
    case 2: return x;
    default: return y;
    }
  };
  const auto set = [&](uint32_t word) { return (unit.bool_uniforms >> (word >> 22 & 0xF) & 1) != 0; };
  const auto enter = [&](const Block& block) {
    if (depth < 32) blocks[depth++] = block;
  };

  for (uint32_t budget = 0; budget < 65536; ++budget) {
    while (depth && pc == blocks[depth - 1].end) {
      Block& b = blocks[depth - 1];
      address[2] += b.step;
      if (b.repeats == 0) pc = b.back, --depth;
      else --b.repeats, pc = b.start;
    }
    if (pc >= pica::kProgramSize) return;
    const uint32_t word = unit.program[pc], op = word >> 26, to = word >> 10 & 0xFFF, n = word & 0xFF;
    const uint32_t next = pc + 1;
    pc = next;

    if (op >= 0x30) { // mad, and madi with the uniform third
      const bool third = op < 0x38;
      const uint32_t d = unit.descriptors[word & 0x1F], index = word >> 22 & 3;
      const Vec4 a = source(word >> 17 & 0x1F, 0, d, 0);
      const Vec4 b = third ? source(word >> 12 & 0x1F, 0, d, 1) : source(word >> 10 & 0x7F, index, d, 1);
      const Vec4 c = third ? source(word >> 5 & 0x7F, index, d, 2) : source(word >> 5 & 0x1F, 0, d, 2);
      Vec4 t;
      for (int k = 0; k < 4; ++k) t[k] = product(a[k], b[k]) + c[k];
      store(word >> 24 & 0x1F, d, t);
      continue;
    }
    switch (op) {
    case 0x20: case 0x23: // break, breakc
      if (op == 0x20 || condition(word))
        while (depth) {
          const Block& b = blocks[--depth];
          if (b.loop) {
            pc = b.back;
            break;
          }
        }
      continue;
    case 0x21: continue; // nop
    case 0x22: return;   // end
    case 0x24: case 0x25: case 0x26: // call, callc, callu
      if (op == 0x24 || (op == 0x25 ? condition(word) : set(word))) enter({to + n, next, 0, to, 0, false}), pc = to;
      continue;
    case 0x27: case 0x28: // ifu, ifc
      if (op == 0x27 ? set(word) : condition(word)) enter({std::max(to, next), to + n, 0, next, 0, false});
      else enter({to + n, to + n, 0, to, 0, false}), pc = to;
      continue;
    case 0x29: { // loop
      const auto& i = unit.int_uniforms[word >> 22 & 3];
      address[2] = i[1];
      enter({to + 1, to + 1, i[0], next, static_cast<int8_t>(i[2]), true});
      continue;
    }
    case 0x2A: emit(vertex, completes, reversed); continue;
    case 0x2B: vertex = word >> 24 & 3, completes = word >> 23 & 1, reversed = word >> 22 & 1; continue; // setemit
    case 0x2C: if (condition(word)) pc = to; continue;                                                   // jmpc
    case 0x2D: if (set(word) != static_cast<bool>(n & 1)) pc = to; continue;                             // jmpu
    default: break;
    }

    const uint32_t d = unit.descriptors[word & 0x7F], index = word >> 19 & 3;
    const bool second = op >= 0x18 && op <= 0x1B; // the uniform in the second operand
    const Vec4 a = second ? source(word >> 14 & 0x1F, 0, d, 0) : source(word >> 12 & 0x7F, index, d, 0);
    const Vec4 b = second ? source(word >> 7 & 0x7F, index, d, 1) : source(word >> 7 & 0x1F, 0, d, 1);
    const auto each = [&](const auto& f) { return Vec4{f(a[0], b[0]), f(a[1], b[1]), f(a[2], b[2]), f(a[3], b[3])}; };
    const auto all = [](float x) { return Vec4{x, x, x, x}; };
    const auto dot3 = [&] { return product(a[0], b[0]) + product(a[1], b[1]) + product(a[2], b[2]); };
    Vec4 t;
    switch (op) {
    case 0x00: t = each([](float x, float y) { return x + y; }); break;
    case 0x01: t = all(dot3()); break;
    case 0x02: t = all(dot3() + product(a[3], b[3])); break;
    case 0x03: case 0x18: t = all(dot3() + b[3]); break;
    case 0x04: case 0x19: t = {1.0f, product(a[1], b[1]), a[2], b[3]}; break;
    case 0x05: t = all(std::exp2(a[0])); break;
    case 0x06: t = all(std::log2(a[0])); break;
    case 0x07: // litp
      cx = a[0] >= 0.0f, cy = a[3] >= 0.0f;
      t = {larger(a[0], 0.0f), std::clamp(a[1], -127.9961f, 127.9961f), 0.0f, larger(a[3], 0.0f)};
      break;
    case 0x08: t = each(product); break;
    case 0x09: case 0x1A: t = each([](float x, float y) { return x >= y ? 1.0f : 0.0f; }); break;
    case 0x0A: case 0x1B: t = each([](float x, float y) { return x < y ? 1.0f : 0.0f; }); break;
    case 0x0B: t = {std::floor(a[0]), std::floor(a[1]), std::floor(a[2]), std::floor(a[3])}; break;
    case 0x0C: t = each(larger); break;
    case 0x0D: t = each(smaller); break;
    case 0x0E: t = all(1.0f / a[0]); break;
    case 0x0F: t = all(1.0f / std::sqrt(a[0])); break;
    case 0x12: // mova
      if (d & 8) address[0] = whole(a[0]);
      if (d & 4) address[1] = whole(a[1]);
      continue;
    case 0x13: t = a; break;
    case 0x2E: case 0x2F: // cmp
      cx = compare(word >> 24 & 7, a[0], b[0]), cy = compare(word >> 21 & 7, a[1], b[1]);
      continue;
    default: continue;
    }
    store(word >> 21 & 0x1F, d, t);
  }
}

// the enabled outputs of a program, in order
std::array<Vec4, 16> packed(const std::array<Vec4, 16>& outputs, uint32_t mask) {
  std::array<Vec4, 16> out{};
  for (uint32_t i = 0, k = 0; i < 16; ++i)
    if (mask >> i & 1) out[k++] = outputs[i];
  return out;
}

} // namespace

void run(const pica::State& state, ShaderUnit& gs, Unit& unit, Memory& memory, bool indexed, const std::vector<Vertex>* immediate,
         std::vector<Vertex>& out) {
  const auto& r = state.regs;
  const uint32_t mode = r[0x252] & 0xFF; // 0 points, 1 primitives of any size, 2 of a fixed one
  if (mode > 2 || (mode == 1 && (immediate || !indexed))) return; // the sizes are in the index list

  // the vertices, and for mode 1 where each primitive's begin
  std::vector<vertex::Inputs> inputs;
  std::vector<uint32_t> sizes;
  if (immediate) {
    const uint32_t attributes = (r[0x242] & 0xF) + 1;
    const uint64_t map = r[pica::kRegVsBlock + 0x0B] | uint64_t{r[pica::kRegVsBlock + 0x0C]} << 32;
    for (const Vertex& given : *immediate) {
      vertex::Inputs& in = inputs.emplace_back();
      for (uint32_t a = 0; a < attributes; ++a) in[map >> (a * 4) & 0xF] = given[a];
    }
  } else {
    std::vector<uint32_t> vertices = vertex::vertices(state, memory, indexed);
    if (mode == 1) {
      std::vector<uint32_t> only;
      for (size_t at = 0; at < vertices.size();) {
        const uint32_t size = vertices[at++];
        if (size == 0 || size > vertices.size() - at) break;
        only.insert(only.end(), vertices.begin() + at, vertices.begin() + at + size);
        sizes.push_back(size), at += size;
      }
      vertices = std::move(only);
    }
    vertex::fetch(vertex::decode(state), memory, vertices, inputs);
  }

  const uint32_t given = (r[0x24A] & 0xF) + 1; // the vertex shader's outputs handed on
  const uint32_t vs_mask = r[pica::kRegVsBlock + 0x0D], gs_mask = r[pica::kRegGsBlock + 0x0D];
  const auto shade = [&](size_t i) {
    std::array<Vec4, 16> o{};
    execute(state.vs, inputs[i], o, [](uint32_t, bool, bool) {});
    return packed(o, vs_mask);
  };
  std::array<Vec4, 16> v{};
  const auto primitive = [&] {
    execute(gs, v, unit.outputs, [&](uint32_t vertex, bool completes, bool reversed) {
      unit.emitted[vertex] = packed(unit.outputs, gs_mask);
      if (!completes) return;
      out.push_back(unit.emitted[reversed ? 1 : 0]);
      out.push_back(unit.emitted[reversed ? 0 : 1]);
      out.push_back(unit.emitted[2]);
    });
    gs.bool_uniforms |= 1u << 15;
  };
  const auto uniform = [&](uint32_t at, const Vec4& value) {
    if (at < pica::kFloatUniforms) gs.float_uniforms[at] = value;
  };

  if (mode == 0) { // vertices one after the other until the input registers are full
    const uint32_t wanted = (r[pica::kRegGsBlock + 0x09] & 0xF) + 1;
    const uint64_t map = r[pica::kRegGsBlock + 0x0B] | uint64_t{r[pica::kRegGsBlock + 0x0C]} << 32;
    uint32_t have = 0;
    for (size_t i = 0; i < inputs.size(); ++i) {
      const auto o = shade(i);
      for (uint32_t k = 0; k < given && have < wanted; ++k) v[map >> (have++ * 4) & 0xF] = o[k];
      if (have == wanted) primitive(), have = 0;
    }
  } else if (mode == 1) { // its size in c0, then its vertices, the first ones whole and the others their first output
    const uint32_t full = (r[0x254] & 0x1F) + 1;
    size_t i = 0;
    for (const uint32_t size : sizes) {
      const float n = static_cast<float>(size);
      uniform(0, {n, n, n, n});
      for (uint32_t k = 0, at = 1; k < size; ++k) {
        const auto o = shade(i++);
        for (uint32_t c = 0; c < (k < full ? given : 1); ++c) uniform(at++, o[c]);
      }
      primitive();
    }
  } else { // so many vertices, from a uniform on
    const uint32_t size = (r[0x252] >> 8 & 0xF) + 1, stride = (r[0x252] >> 12 & 0xF) + 1, first = r[0x252] >> 16 & 0xFF;
    for (size_t i = 0; i + size <= inputs.size(); i += size) {
      for (uint32_t k = 0; k < size; ++k) {
        const auto o = shade(i + k);
        for (uint32_t c = 0; c < std::min(given, stride); ++c) uniform(first + k * stride + c, o[c]);
      }
      primitive();
    }
  }
}

} // namespace picanative::geometry
