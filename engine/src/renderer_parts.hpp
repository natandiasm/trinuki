#pragma once

#include <functional>

// What renderer.cpp and between.cpp share.
#include "picanative/color.hpp"
#include "picanative/renderer.hpp"

#include <fstream>

namespace picanative {

constexpr uint32_t kVsUniformsSize = 96 * 16 + 32; // a vertex shader's: 96 vectors, 4 integers, the booleans
constexpr uint32_t kUniformAlign = 256;

constexpr uint32_t align_up(uint32_t value, uint32_t to) { return (value + to - 1) / to * to; }
void put_string(std::ofstream& out, const std::string& s); // the recipes' file
// what the GPU took for the passes of one submit (PN_LOG_SLOW, every few seconds)
struct Renderer::Clock {
  static constexpr uint32_t kPasses = 512;
  wgpu::QuerySet times;
  wgpu::Buffer resolved, read;
  wgpu::Future mapped{};
  wgpu::PassTimestampWrites writes{};
  struct Pass { uint32_t width, height, draws, vertices, halves, longest, look = 0, shader = 0; };
  std::vector<Pass> passes; // the first is the vertices' compute pass, if any
  bool recording = false;
  int variant = 0; // draw::lighting_variant
};

uint64_t hash_of(const std::string& id); // upkeep.cpp
bool general_one(const std::string& id);
bool first_needed(const std::string& id);
bool soon_made(const std::string& id); // renderer.cpp: a draw's own fragment stage, vertices from a buffer
bool all_of_it(const std::string& id); // with all of the vertex program in it
wgpu::ShaderModule shader_module(gpu::Context& g, const std::string& source);
wgpu::Buffer make_buffer(gpu::Context& g, const void* data, size_t size, wgpu::BufferUsage usage);

struct Renderer::Surface {
  uint32_t address, width, height;
  bool depth;
  // a color surface's format in memory (the GPU holds it as RGBA8); a depth surface's, register 0x116:
  // 0 D16, 2 D24, 3 D24S8 (the GPU holds all three as Depth32FloatStencil8)
  ColorFormat format = ColorFormat::RGBA8;
  uint32_t depth_format = 3;
  uint32_t pixel_bytes() const { return depth ? (depth_format == 0 ? 2 : depth_format == 2 ? 3 : 4) : bytes_per_pixel(format); }
  uint32_t bytes() const { return width * height * pixel_bytes(); }
  wgpu::Texture texture;
  bool loaded = false; // holds what memory had, in this command list
  bool drawn = false;  // drawn into since, to write back
  // memory as it was when drawing began: the console's GPU writes at once, this one when the range is read; bytes the
  // game changed meanwhile (the buffer freed and given to other data) are its own, the write-back leaves them
  Was before;
  bool pending = false; // told to on_pending
  const PendingDraw* clearing = nullptr; // in submit: filled, the pass that draws into it next starts so
  bool storage = false;                  // its texture can be written by a compute pass (gpu_tiled_transfer)
  wgpu::TextureView view; // to sample it as a texture (render to texture), made at the first such use
  uint64_t version = 0;    // drawn into: one more (a depth buffer read as a color texture is made again)
  // a D24S8 depth buffer read as an RGBA8 texture: its words as the console's memory has them, on the GPU
  wgpu::Texture as_color;
  wgpu::TextureView as_color_view;
  uint64_t as_color_version = ~0ull;
  // drawn into as a shadow map: its words while the draws last, and what those draw on
  wgpu::Buffer shadow_words;
  wgpu::BindGroup shadow_group;
  wgpu::TextureView shadow_target;
  uint64_t held() const { // bytes on the GPU
    const uint64_t pixels = texture ? uint64_t{texture.GetWidth()} * texture.GetHeight() : 0;
    return pixels * (depth ? 8 : 4) + (as_color ? pixels * 4 : 0) + (shadow_words ? shadow_words.GetSize() : 0);
  }
  uint64_t used = 0; // the transfer it was last drawn into or read at (tick_)
};

struct Renderer::Texture {
  wgpu::Texture texture;
  wgpu::TextureView view;
  uint64_t bytes = 0; // on the GPU
  uint64_t used = 0;  // the picture it was last drawn in (tick_)
};

struct Renderer::PendingDraw {
  wgpu::RenderPipeline pipeline;
  wgpu::RenderPipeline depth_first; // drawn with first, its depth alone (draw::Config::depth_first)
  const vertex_batch::Program* program = nullptr; // what makes its vertices before the pass, if the pipeline does not
  uint32_t vertices = 0;        // how many
  uint32_t made_at = 0;         // where they are (made_vertices_), in bytes
  Surface* color;
  Surface* depth;
  bool depth_upload = false; // not a draw: load the depth surface from the arena
  bool clear = false;        // not a draw: fill color (or depth, stencil_reference) on the GPU
  double clear_color[4] = {};
  uint32_t vs_offset, draw_offset, vertex_count;
  bool shapes = false;               // its arrays are in the shapes' buffer (shapes.cpp), not in the arena
  uint32_t first_index = UINT32_MAX; // in the arena's 32-bit words: the vertices' numbers, or none (in order)
  bool wide = false;                 // 32-bit ones
  wgpu::TextureView views[3];
  wgpu::Sampler samplers[3];
  uint32_t scissor[4];
  uint32_t stencil_reference;
  float blend_constant[4];
  bool layered = false;       // unit 0's texture has the six faces of a cube
  bool shadow_map = false;    // into color as a shadow map (depth is null)
  bool only_depth = false;    // and can only put its depth there (draw::Config::only_depth)
  bool depth_if_dark = false; // the same, if its vertices have no green
  bool depth_used = true;     // its depth or stencil tested or written
  const Reads* reads = nullptr; // while frames are kept: the vectors its vertex program reads (between.cpp)
  uint32_t upload_offset = 0; // depth upload: where its D24 words start in the arena
  // not a draw: levels of a texture chain copied from the buffers drawn into, or a part of a buffer into another (views: those read)
  struct Copy {
    wgpu::Texture from, to;
    uint32_t level;
    wgpu::Extent3D extent;
    wgpu::Origin3D origin{}; // in the one copied from
  };
  std::shared_ptr<const std::vector<Copy>> copies;
  std::shared_ptr<const std::function<void(const wgpu::CommandEncoder&)>> op; // not a draw: along's commands
  uint32_t look = 0, shader = 0; // PN_DRAW_CLOCK: what it is (lights, blending...), its fragment stage's name, hashed
};

// between.cpp's
struct Renderer::Between {
  // what the GPU made moved on by it, outside of any draw (late.cpp)
  struct Move {
    enum Kind { Stored, Bytes, Copied, Loaded } kind; // a surface to bytes, bytes through a shader, as they are, to a surface
    Surface* surface = nullptr;
    wgpu::Buffer from, to;
    Shown shown{}; // Stored, a color one
    int what = 0;  // Bytes: move_bytes'
    std::array<uint32_t, 12> parameters{};
    uint32_t across = 0, down = 0;
    uint64_t from_at = 0, to_at = 0, size = 0;
  };
  struct Batch { // a submit's draws and what they read
    std::vector<PendingDraw> draws;
    DrawBuffers buffers;
    gpu::Held uniforms, arena; // the arena where the processor makes vertices from it
    Batch(std::vector<PendingDraw> d, const DrawBuffers& b, gpu::Held u, gpu::Held a)
        : draws(std::move(d)), buffers(b), uniforms(std::move(u)), arena(std::move(a)) {}
    Batch(Batch&&) noexcept = default; // (or a growing vector copies them)
    Batch& operator=(Batch&&) = default;
    std::vector<Move> moves;     // after the draws
    std::vector<int64_t> before; // each draw's vertex uniforms in the frame before (batch << 32 | offset), or -1
  };
  struct Frame {
    uint64_t number = 0;
    uint32_t address = 0, bytes = 0;
    Shown shown{};
    Surface* from = nullptr; // among the shadows; null: the picture was put together, in `made`
    wgpu::Buffer made;
    std::vector<Batch> batches;
    bool whole = false, moves = false; // can be drawn again; its draws are found in the frame before
  };
  std::vector<Batch> now; // since the last frame
  std::set<Surface*> loaded;
  bool cut = false;
  std::deque<Frame> frames; // the newest last
  // where the top screen's pictures were seen, and what has been written of the one on its way there
  struct Top {
    uint32_t address, stride, line;
    std::set<std::array<uint32_t, 3>> parts;
    uint64_t written;
  };
  std::vector<Top> tops; // the last one seen last
  std::map<Surface*, std::unique_ptr<Surface>> shadows;
};

} // namespace picanative
