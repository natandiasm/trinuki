#pragma once

#include "picanative/pica.hpp"

#include <cstdint>
#include <memory>
#include <vector>

// A game's vertex programs on the processor, sixteen vertices at a time, for the draws whose pipelines take their vertices
// from a buffer (draw::Config::worked): no driver compiles a vertex program then, which some take 20 s for and make code
// of that takes a GPU longer over a scene's vertices than all of its pixels.
//
// Running the vertices in lanes, with those that branch apart going on in a copy of the batch, is as pocket-native and
// zakuro do it (MIT license, copyright (c) 2026 fearkov, (c) 2026 whovian).
namespace picanative::vertex_batch {

struct Program;
std::shared_ptr<const Program> decode(const pica::ShaderUnit& unit);

// What one draw's vertices are made of, laid out as the GPU's stages read it: the arrays, draw::DrawUniforms with
// fill_general's part, and the vertex uniforms (96 vectors, 4 integers' bytes, the booleans)
struct Work {
  const Program* program;
  const uint8_t* arena;
  size_t arena_bytes;
  const void* draw;
  const uint8_t* uniforms;
  uint32_t vertices;
  float* out; // draw::kWorkedVectors vectors a vertex, as the vertex stage would give them
};

// all of them, over several of the processor's cores
void run(const std::vector<Work>& work);

} // namespace picanative::vertex_batch
