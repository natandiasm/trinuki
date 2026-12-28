#pragma once

#include "picanative/memory.hpp"
#include "picanative/pica.hpp"

#include <array>
#include <cstdint>
#include <vector>

// The geometry shader, on the CPU: runs a draw's vertex shader, hands its
// outputs to the geometry shader as the draw's mode asks, and collects the
// triangles that one emits.
namespace picanative::geometry {

inline constexpr uint32_t kOutputs = 7; // the output registers the rasterizer's map can name

// what the unit keeps from one run to the next, draws included
struct Unit {
  std::array<pica::Vec4, 16> outputs{};
  std::array<std::array<pica::Vec4, 16>, 4> emitted{}; // the vertices emit put at each index of setemit's
};

// Appends to `out` the triangles of a draw, three vertices each: a vertex is
// the geometry shader's enabled outputs, in order. `gs` is the unit's state,
// which the draw changes (its input among the uniforms, b15).
void run(const pica::State& state, pica::ShaderUnit& gs, Unit& unit, Memory& memory, bool indexed,
         const std::vector<pica::CommandProcessor::Vertex>* immediate, std::vector<pica::CommandProcessor::Vertex>& out);

} // namespace picanative::geometry
