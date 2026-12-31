#pragma once

#include "picanative/pica.hpp"

#include <cstdint>
#include <memory>
#include <string>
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

// the draw's booleans and integers (count, first, step) that the program looks at, the others 0
struct Decided {
  uint32_t booleans = 0;
  uint8_t integers[4][4] = {};
};
Decided decides(const Program& program, const pica::ShaderUnit& unit);

// The program written out for the GPU, for those alone: WGSL statements that read the inputs v0 to v15 (those of `inputs`)
// and the uniforms (vsu), with pmul1, pmax1, pmin1 and cu, and leave the outputs asked for in o0x to o15w.
// outputs: a bit for each part of the 16. Not there: a program that cannot be followed
struct Straight {
  bool there = false, leaner = false; // leaner: than its text was at first (the pipelines' key)
  std::string text;
  uint32_t inputs = 0;
  uint32_t booleans = 0; // those of the decided ones that change the text: the pipelines' key has no others
};
Straight straight(const Program& program, const Decided& decided, uint64_t outputs);

// The position as so much times each part of one input, plus so much (vertex_place.hpp): `size` is the most that anything
// on the way to it came to, for how exact it is
struct Placed {
  float times[4] = {}, plus = 0, size = 0;
};
struct Placing;
// the way to the four parts of the position (`outputs`: register times 4 and part), or null: not such a program; arrays: a bit for
// each input that has one
std::shared_ptr<const Placing> placing(const Program& program, const Decided& decided, uint32_t arrays, const int (&outputs)[4]);
uint32_t inputs_of(const Placing& of); // those with an array that it reads, a bit each
// input: the one its amounts are of; largest: how far from 0 the parts of that get; values: the others', the same for every vertex
bool place(const Placing& of, const float (*uniforms)[4], const float (*values)[4], uint32_t input, const float (&largest)[4], Placed (&position)[4]);

// The triangles of a list that the GPU would drop anyway, taken out of it, those left in their order: a game may keep a whole
// room in one model, of which a picture shows a tenth, and a phone's GPU runs the vertex program for all of it first
struct Model {
  const Placed* position;  // four
  const uint8_t* vertices; // of the input its amounts are of, from the lowest vertex named
  uint32_t stride, count, type, parts; // type: vertex::Type
  uint32_t cull;           // 1 drops the triangles that go counter-clockwise with y up, 2 the others
  float width, height;     // of the viewport, in the target's pixels
};
// the names left, in place, of so many (threes, all below count)
uint32_t fit(const Model& model, uint32_t* names, uint32_t count);
// The same on other threads, while the thread that asked goes on with the next draws: a large model's vertices are the
// longest part of a draw for it (Luigi's Mansion 2's rooms, drawn for each half of the picture and for the shadows). In
// parts, so that the asking thread, which takes them too when it waits, never waits long for a slow core
struct Fitting {
  Placed position[4];
  const uint8_t* vertices;
  uint32_t stride, count, type, parts, cull;
  float width, height;
  std::vector<uint32_t> names; // from the lowest vertex
  std::vector<uint32_t> left;  // of each part of the names, the first so many of it are those left
  struct Made;
  std::shared_ptr<Made> made;
};
constexpr uint32_t kFitApart = 12288; // names, at least
void fit_soon(std::shared_ptr<Fitting> fitting);
void fits_done(); // all of those started: done when it returns
// the names left, at the start of `names`, in their order: how many
uint32_t fitted(Fitting& fitting); // (after fits_done)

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

// Some draws' vertices, made over several of the processor's cores: begun as they are added, there once it has finished.
// Until then what they are made of stays where it is, as it is
class Making {
public:
  Making() = default;
  Making(const Making&) = delete;
  Making& operator=(const Making&) = delete;
  ~Making() { finish(); }
  void add(const Work& work);
  void finish();

private:
  size_t left_ = 0; // parts, the threads' (under their lock)
  bool any_ = false;
};

} // namespace picanative::vertex_batch
