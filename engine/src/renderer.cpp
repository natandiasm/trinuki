#include <optional>
#include "picanative/renderer.hpp"

#include "renderer_parts.hpp"

#include "picanative/color.hpp"
#include "picanative/shadergen.hpp"
#include "picanative/texture.hpp"
#include "picanative/transfer.hpp"
#include "picanative/vertex.hpp"

#include <algorithm>
#include <chrono>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <span>

namespace picanative {

static wgpu::Buffer empty_buffer(gpu::Context& g, size_t size, wgpu::BufferUsage usage) {
  wgpu::BufferDescriptor d{};
  d.size = align_up(static_cast<uint32_t>(std::max<size_t>(size, 16)), 16);
  d.usage = usage | wgpu::BufferUsage::CopyDst;
  return g.stock.take(g, d);
}

wgpu::Buffer make_buffer(gpu::Context& g, const void* data, size_t size, wgpu::BufferUsage usage) {
  const wgpu::Buffer buffer = empty_buffer(g, size, usage);
  if (data && size) g.queue.unused().WriteBuffer(buffer, 0, data, align_up(static_cast<uint32_t>(size), 4));
  return buffer;
}

namespace {

constexpr uint32_t kTextureUnits[3] = {0x081, 0x091, 0x099};

// adds the time from its creation to the end of its scope to a counter
struct Timed {
  double& total;
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  ~Timed() { total += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }
};
// The same for what each draw does, thousands of times a picture: one time in sixteen, for all of them. The clock read
// fifteen times a draw took longer than some of what it timed, the more so where asking for it is a call to the kernel
struct Sampled {
  double& total;
  const bool on;
  std::chrono::steady_clock::time_point start{};
  Sampled(double& to, uint32_t& turn) : total(to), on((turn++ & 15) == 0) { if (on) start = std::chrono::steady_clock::now(); }
  ~Sampled() { if (on) total += 16 * std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }
};



float f24(uint32_t raw) { return pica::decode_float24(raw); }

void unpack(uint32_t value, float out[4]) {
  for (int c = 0; c < 4; ++c) out[c] = static_cast<float>(value >> (8 * c) & 0xFF) / 255.0f;
}

// a float of `mantissa` and `exponent` bits with a sign above them
float pica_float(uint32_t bits, uint32_t mantissa, uint32_t exponent) {
  const uint32_t width = mantissa + exponent + 1;
  const uint32_t sign = (bits >> (mantissa + exponent) & 1) << 31;
  if ((bits & ((1u << (width - 1)) - 1)) == 0) return std::bit_cast<float>(sign);
  uint32_t biased = bits >> mantissa & ((1u << exponent) - 1);
  biased = biased == (1u << exponent) - 1 ? 255 : biased + 128 - (1u << (exponent - 1));
  return std::bit_cast<float>(sign | (bits & ((1u << mantissa) - 1)) << (23 - mantissa) | biased << 23);
}

void light_color(uint32_t v, float out[4]) {
  out[0] = static_cast<float>(v >> 20 & 0x3FF) / 255.0f;
  out[1] = static_cast<float>(v >> 10 & 0x3FF) / 255.0f;
  out[2] = static_cast<float>(v & 0x3FF) / 255.0f;
  out[3] = 0;
}

float fixed13(uint32_t v) { return static_cast<float>(static_cast<int32_t>((v & 0x1FFF) << 19) >> 19) / 2047.0f; }

uint64_t fnv(const uint8_t* data, size_t size, uint64_t hash = 0xCBF29CE484222325ull) {
  // whole words where possible, the hash only has to tell contents apart. Four lanes side by side: each
  // multiplication waits only on its own lane's last, so the processor runs four at once (textures are hashed
  // every command list: this was most of the time spent on them)
  size_t i = 0;
  if (size >= 64) {
    uint64_t lane[4] = {hash, hash ^ 0x9E3779B97F4A7C15ull, hash ^ 0xBF58476D1CE4E5B9ull, hash ^ 0x94D049BB133111EBull};
    for (; i + 32 <= size; i += 32) {
      uint64_t w[4];
      std::memcpy(w, data + i, 32);
      for (int k = 0; k < 4; ++k) lane[k] = (lane[k] ^ w[k]) * 0x100000001B3ull;
    }
    hash = lane[0];
    for (int k = 1; k < 4; ++k) hash = (hash ^ lane[k] ^ (lane[k] >> 29)) * 0x100000001B3ull;
  }
  for (; i + 8 <= size; i += 8) {
    uint64_t word;
    std::memcpy(&word, data + i, 8);
    hash = (hash ^ word) * 0x100000001B3ull;
  }
  for (; i < size; ++i) hash = (hash ^ data[i]) * 0x100000001B3ull;
  return hash;
}

wgpu::CompareFunction compare(uint32_t function) {
  static const wgpu::CompareFunction map[8] = {
      wgpu::CompareFunction::Never,   wgpu::CompareFunction::Always,    wgpu::CompareFunction::Equal,
      wgpu::CompareFunction::NotEqual, wgpu::CompareFunction::Less,     wgpu::CompareFunction::LessEqual,
      wgpu::CompareFunction::Greater, wgpu::CompareFunction::GreaterEqual};
  return map[function & 7];
}

wgpu::StencilOperation stencil_op(uint32_t op) {
  static const wgpu::StencilOperation map[8] = {
      wgpu::StencilOperation::Keep,           wgpu::StencilOperation::Zero,
      wgpu::StencilOperation::Replace,        wgpu::StencilOperation::IncrementClamp,
      wgpu::StencilOperation::DecrementClamp, wgpu::StencilOperation::Invert,
      wgpu::StencilOperation::IncrementWrap,  wgpu::StencilOperation::DecrementWrap};
  return map[op & 7];
}

wgpu::BlendFactor blend_factor(uint32_t raw) {
  switch (raw & 0xF) {
  case 0: return wgpu::BlendFactor::Zero;
  case 2: return wgpu::BlendFactor::Src;
  case 3: return wgpu::BlendFactor::OneMinusSrc;
  case 4: return wgpu::BlendFactor::Dst;
  case 5: return wgpu::BlendFactor::OneMinusDst;
  case 6: return wgpu::BlendFactor::SrcAlpha;
  case 7: return wgpu::BlendFactor::OneMinusSrcAlpha;
  case 8: return wgpu::BlendFactor::DstAlpha;
  case 9: return wgpu::BlendFactor::OneMinusDstAlpha;
  // WebGPU has one constant: for the constant alpha it is that in every channel (Renderer::record)
  case 10: case 12: return wgpu::BlendFactor::Constant;
  case 11: case 13: return wgpu::BlendFactor::OneMinusConstant;
  case 14: return wgpu::BlendFactor::SrcAlphaSaturated;
  default: return wgpu::BlendFactor::One;
  }
}

wgpu::BlendOperation blend_op(uint32_t raw) {
  switch (raw & 7) {
  case 1: return wgpu::BlendOperation::Subtract;
  case 2: return wgpu::BlendOperation::ReverseSubtract;
  case 3: return wgpu::BlendOperation::Min;
  case 4: return wgpu::BlendOperation::Max;
  default: return wgpu::BlendOperation::Add;
  }
}

wgpu::ShaderModule module(gpu::Context& g, const std::string& source) {
  wgpu::ShaderSourceWGSL wgsl{};
  wgsl.code = wgpu::StringView(source.data(), source.size());
  wgpu::ShaderModuleDescriptor d{};
  d.nextInChain = &wgsl;
  return g.device.CreateShaderModule(&d);
}

constexpr const char* kDepthUploadWgsl = R"(
@group(0) @binding(0) var<storage, read> depth: array<u32>;
@group(0) @binding(1) var<uniform> size: vec4u;
@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
  let p = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
  return vec4f(p * 2.0 - 1.0, 0.0, 1.0);
}
@fragment fn fs(@builtin(position) p: vec4f) -> @builtin(frag_depth) f32 {
  let x = u32(p.x);
  let y = u32(p.y);
  return f32(depth[y * size.x + x] & 0xFFFFFFu) / 16777215.0;
}
)";

// DisplayTransfer on the GPU: each invocation makes a word of the output,
// byte for byte as transfer.cpp encodes it (little endian, linear lines).
// p: output width, height (output pixels), format | flip << 8 | input format << 9 | (scale x - 1) << 12 |
// (scale y - 1) << 13 | first input line << 16 | internal scale << 26, words. A downscale averages each 2x1 or
// 2x2 block of the stored colors, rounding to nearest, as transfer.cpp.
const char* kTransferWgsl = R"(
@group(0) @binding(0) var source: texture_2d<f32>;
@group(0) @binding(1) var<storage, read_write> output: array<u32>;
@group(0) @binding(2) var<uniform> p: vec4u;
// the color as the surface's format in memory holds it (bits dropped, then widened back as the
// transfer engine reads it), so that the output is what transfer.cpp makes from memory
fn stored(c: vec4u, format: u32) -> vec4u {
  switch format {
    case 1u: { return vec4u(c.rgb, 255u); }
    case 2u: {
      let r = c.r >> 3u; let g = c.g >> 2u; let b = c.b >> 3u;
      return vec4u((r << 3u) | (r >> 2u), (g << 2u) | (g >> 4u), (b << 3u) | (b >> 2u), 255u);
    }
    case 3u: {
      let q = c.rgb >> vec3u(3u);
      return vec4u((q << vec3u(3u)) | (q >> vec3u(2u)), select(0u, 255u, c.a >= 128u));
    }
    case 4u: { let q = c >> vec4u(4u); return (q << vec4u(4u)) | q; }
    default: { return c; }
  }
}
fn fetched(x: u32, y: u32) -> vec4u {
  return stored(vec4u(round(textureLoad(source, vec2u(x, y), 0) * 255.0)), (p.z >> 9u) & 7u);
}
fn encoded(c: vec4u, format: u32) -> u32 {
  switch format {
    case 0u: { return c.a | (c.b << 8u) | (c.g << 16u) | (c.r << 24u); }
    case 1u: { return c.b | (c.g << 8u) | (c.r << 16u); }
    case 2u: { return ((c.r >> 3u) << 11u) | ((c.g >> 2u) << 5u) | (c.b >> 3u); }
    case 3u: { return ((c.r >> 3u) << 11u) | ((c.g >> 3u) << 6u) | ((c.b >> 3u) << 1u) | select(0u, 1u, c.a >= 128u); }
    default: { return ((c.r >> 4u) << 12u) | ((c.g >> 4u) << 8u) | ((c.b >> 4u) << 4u) | (c.a >> 4u); }
  }
}
@compute @workgroup_size(64) fn main(@builtin(global_invocation_id) id: vec3u) {
  let i = id.y * 65535u * 64u + id.x;
  if (i >= p.w) { return; }
  let format = p.z & 0xFFu;
  let flip = ((p.z >> 8u) & 1u) != 0u;
  let first = (p.z >> 16u) & 1023u;
  let scale = p.z >> 26u; // one sample per block of the scaled surface
  let sx = ((p.z >> 12u) & 1u) + 1u;
  let sy = ((p.z >> 13u) & 1u) + 1u;
  let bpp = select(2u, select(3u, 4u, format == 0u), format <= 1u);
  var word = 0u;
  var last = 0xFFFFFFFFu; // a pixel's bytes from one look at it: a word holds one of four bytes, or of two or three
  var value = 0u;
  for (var b = 0u; b < 4u; b++) {
    let at = i * 4u + b;
    let pixel = at / bpp;
    if (pixel >= p.x * p.y) { break; }
    if (pixel != last) {
    last = pixel;
    var line = pixel / p.x;
    var x = pixel % p.x;
    if (((p.z >> 14u) & 1u) != 0u) { // in tiles, as a color buffer lies in memory
      let tile = pixel >> 6u;
      x = (tile % (p.x >> 3u)) * 8u + ((pixel & 1u) | ((pixel >> 1u) & 2u) | ((pixel >> 2u) & 4u));
      line = (tile / (p.x >> 3u)) * 8u + (((pixel >> 1u) & 1u) | ((pixel >> 2u) & 2u) | ((pixel >> 3u) & 4u));
    }
    let y = select(line, p.y - 1u - line, flip); // the copied line, from the first
    var sum = vec4u(0u);
    for (var dy = 0u; dy < sy; dy++) {
      for (var dx = 0u; dx < sx; dx++) {
        sum += fetched((x * sx + dx) * scale, (first + y * sy + dy) * scale);
      }
    }
    let count = sx * sy;
    let c = (sum + vec4u(count / 2u)) / vec4u(count);
    value = encoded(c, format);
    }
    word |= ((value >> ((at % bpp) * 8u)) & 0xFFu) << (b * 8u);
  }
  output[i] = word;
}
// The same by whole pixels, with shifts for divisions (a GPU's division is many instructions): a thread for each group of
// pixels whose bytes fill words, as memory lies (a word of RGBA8, two pixels of two bytes, four of RGB8 in three words; in
// tiles, four are a square of two by two). p.x and p.y a multiple of the group's sides (Renderer::transferred_into)
fn averaged(x: u32, y: u32) -> vec4u {
  let first = (p.z >> 16u) & 1023u;
  let scale = p.z >> 26u;
  let sx = ((p.z >> 12u) & 1u) + 1u;
  let sy = ((p.z >> 13u) & 1u) + 1u;
  let line = select(y, p.y - 1u - y, ((p.z >> 8u) & 1u) != 0u);
  var sum = vec4u(0u);
  for (var dy = 0u; dy < sy; dy++) {
    for (var dx = 0u; dx < sx; dx++) {
      sum += fetched((x * sx + dx) * scale, (first + line * sy + dy) * scale);
    }
  }
  let shift = (sx >> 1u) + (sy >> 1u); // the count is 1, 2 or 4
  return (sum + vec4u((1u << shift) >> 1u)) >> vec4u(shift);
}
fn place(x: u32, y: u32) -> u32 { // the pixel's place among those in memory
  if (((p.z >> 14u) & 1u) == 0u) { return y * p.x + x; }
  let m = (x & 1u) | ((y & 1u) << 1u) | ((x & 2u) << 1u) | ((y & 2u) << 2u) | ((x & 4u) << 2u) | ((y & 4u) << 3u);
  return ((y >> 3u) * (p.x >> 3u) + (x >> 3u)) * 64u + m;
}
@compute @workgroup_size(8, 8) fn by_pixels(@builtin(global_invocation_id) id: vec3u) {
  let format = p.z & 0xFFu;
  let tiles = ((p.z >> 14u) & 1u) != 0u;
  if (format == 0u) { // a word a pixel
    if (id.x >= p.x || id.y >= p.y) { return; }
    output[place(id.x, id.y)] = encoded(averaged(id.x, id.y), 0u);
  } else if (format == 1u) { // four pixels in three words
    let gx = select(4u, 2u, tiles);
    let gy = select(1u, 2u, tiles);
    let x = id.x * gx;
    let y = id.y * gy;
    if (x >= p.x || y >= p.y) { return; }
    let x1 = select(x + 1u, x + 1u, tiles);
    let x2 = select(x + 2u, x, tiles);
    let y2 = select(y, y + 1u, tiles);
    let x3 = select(x + 3u, x + 1u, tiles);
    let v0 = encoded(averaged(x, y), 1u);
    let v1 = encoded(averaged(x1, y), 1u);
    let v2 = encoded(averaged(x2, y2), 1u);
    let v3 = encoded(averaged(x3, y2), 1u);
    let at = place(x, y) / 4u * 3u;
    output[at] = v0 | (v1 << 24u);
    output[at + 1u] = (v1 >> 8u) | (v2 << 16u);
    output[at + 2u] = (v2 >> 16u) | (v3 << 8u);
  } else { // two pixels of two bytes
    let x = id.x * 2u;
    if (x >= p.x || id.y >= p.y) { return; }
    output[place(x, id.y) >> 1u] = encoded(averaged(x, id.y), format) | (encoded(averaged(x + 1u, id.y), format) << 16u);
  }
}
)";

} // namespace

wgpu::ShaderModule shader_module(gpu::Context& g, const std::string& source) { return module(g, source); }

Renderer::Renderer(gpu::Context& gpu, Memory& memory, bool cache_surfaces, bool trust_cpu_writes)
    : gpu_(gpu), memory_(memory), cached_(cache_surfaces), trusted_(trust_cpu_writes), processor_(memory) {
  processor_.on_draw = [this](const pica::State& state, bool indexed) { record(state, indexed); };
  processor_.on_immediate = [this](const pica::State& state, const std::vector<pica::CommandProcessor::Vertex>& v) {
    record(state, false, &v);
  };

  wgpu::BindGroupLayoutEntry entries[4] = {};
  for (int i = 0; i < 2; ++i) {
    entries[i].binding = i;
    entries[i].visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment;
    entries[i].buffer.type = wgpu::BufferBindingType::Uniform;
    entries[i].buffer.hasDynamicOffset = true;
  }
  for (int i = 2; i < 4; ++i) {
    entries[i].binding = i;
    entries[i].visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment;
    entries[i].buffer.type = wgpu::BufferBindingType::ReadOnlyStorage;
  }
  wgpu::BindGroupLayoutDescriptor ld{};
  ld.entryCount = 4;
  ld.entries = entries;
  layout_ = gpu_.device.CreateBindGroupLayout(&ld);
  // the textures and their samplers, a group shared by the draws that use the same ones
  wgpu::BindGroupLayoutEntry te[6] = {};
  for (int i = 0; i < 3; ++i) {
    te[i].binding = i;
    te[i].visibility = wgpu::ShaderStage::Fragment;
    te[i].texture.sampleType = wgpu::TextureSampleType::Float;
    te[i].texture.viewDimension = wgpu::TextureViewDimension::e2D;
    te[3 + i].binding = 3 + i;
    te[3 + i].visibility = wgpu::ShaderStage::Fragment;
    te[3 + i].sampler.type = wgpu::SamplerBindingType::Filtering;
  }
  ld.entryCount = 6;
  ld.entries = te;
  texture_layout_ = gpu_.device.CreateBindGroupLayout(&ld);
  const wgpu::BindGroupLayout layouts[2] = {layout_, texture_layout_};
  wgpu::PipelineLayoutDescriptor pld{};
  pld.bindGroupLayoutCount = 2;
  pld.bindGroupLayouts = layouts;
  pipeline_layout_ = gpu_.device.CreatePipelineLayout(&pld);

  // a unit that is on but points at nothing samples transparent black
  wgpu::TextureDescriptor td{};
  td.size = {1, 1, 1};
  td.format = wgpu::TextureFormat::RGBA8Unorm;
  td.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
  const wgpu::Texture empty = gpu_.device.CreateTexture(&td);
  const uint32_t zero = 0;
  wgpu::TexelCopyTextureInfo dst{};
  dst.texture = empty;
  wgpu::TexelCopyBufferLayout layout{};
  layout.bytesPerRow = 4;
  wgpu::Extent3D one{1, 1, 1};
  gpu_.queue.WriteTexture(&dst, &zero, 4, &layout, &one);
  empty_texture_ = empty.CreateView();

  // the pass that loads a depth surface from memory
  wgpu::BindGroupLayoutEntry de[2] = {};
  de[0].binding = 0, de[0].visibility = wgpu::ShaderStage::Fragment;
  de[0].buffer.type = wgpu::BufferBindingType::ReadOnlyStorage;
  de[1].binding = 1, de[1].visibility = wgpu::ShaderStage::Fragment;
  de[1].buffer.type = wgpu::BufferBindingType::Uniform;
  wgpu::BindGroupLayoutDescriptor dld{};
  dld.entryCount = 2;
  dld.entries = de;
  depth_upload_layout_ = gpu_.device.CreateBindGroupLayout(&dld);
  wgpu::PipelineLayoutDescriptor dpl{};
  dpl.bindGroupLayoutCount = 1;
  dpl.bindGroupLayouts = &depth_upload_layout_;
  const wgpu::ShaderModule dm = module(gpu_, kDepthUploadWgsl);
  wgpu::RenderPipelineDescriptor pd{};
  pd.layout = gpu_.device.CreatePipelineLayout(&dpl);
  pd.vertex.module = dm;
  pd.vertex.entryPoint = "vs";
  wgpu::FragmentState fs{};
  fs.module = dm;
  fs.entryPoint = "fs";
  fs.targetCount = 0;
  pd.fragment = &fs;
  wgpu::DepthStencilState ds{};
  ds.format = wgpu::TextureFormat::Depth32FloatStencil8;
  ds.depthWriteEnabled = wgpu::OptionalBool::True;
  ds.depthCompare = wgpu::CompareFunction::Always;
  pd.depthStencil = &ds;
  depth_upload_ = gpu_.device.CreateRenderPipeline(&pd);

  wgpu::ComputePipelineDescriptor cd{};
  cd.compute.module = module(gpu_, kTransferWgsl);
  cd.compute.entryPoint = "main";
  transfer_pipeline_ = gpu_.device.CreateComputePipeline(&cd);
  cd.compute.entryPoint = "by_pixels";
  transfer_pixels_pipeline_ = gpu_.device.CreateComputePipeline(&cd);
}

Renderer::~Renderer() {
  {
    const std::lock_guard held(askers_lock_);
    askers_end_ = true;
  }
  asking_.notify_all();
  for (std::thread& t : askers_) t.join();
  deliver();
}

// decoded textures kept: a part of the machine's memory, 48 MiB at least and 384 at most
uint64_t Renderer::texture_budget() { return std::clamp<uint64_t>(device_memory() / 32, 48u << 20, 384u << 20); }

// A uniform buffer holding these bytes, the same one each time they are asked for: the operations outside of draws ask
// for the same few every frame, and making a buffer waits for Dawn's device (the thread sending work to the GPU has it
// at the time, often)
wgpu::Buffer Renderer::constants(const void* data, size_t size) {
  std::string key(static_cast<const char*>(data), size);
  auto found = constants_.find(key);
  if (found != constants_.end()) return found->second;
  if (constants_.size() >= 1024) constants_.clear();
  return constants_[std::move(key)] = make_buffer(gpu_, data, size, wgpu::BufferUsage::Uniform);
}

void Renderer::command_list(uint32_t address, uint32_t size) {
  Timed timed{stats_.lists};
  ++stats_.lists_run;
  if (async_) pump_pipelines(); // those that finished compiling since, without waiting for the others
  // the CPU may have changed textures since the last list unless the host
  // reports its writes; within a list it cannot. VRAM is the exception: what
  // writes it (DMA, fills, transfers, copies, the GPU) goes through the engine,
  // which forgets the textures there; so a VRAM texture stays known, unless a
  // surface overlaps it (the GPU may draw into it again in this list).
  // shortcut: the CPU writing VRAM directly goes unseen; no game seen does,
  // keep this clear() for one that does (PN_TRUST_CPU_WRITES aside)
  if (!trusted_ && on_watch) {
    if (known_.size() > 4096) known_.clear();
    for (auto& [key, k] : known_) k.asked = false;
  } else if (!trusted_) {
    for (auto it = known_.begin(); it != known_.end();) {
      const Known& k = it->second;
      bool keep = k.address >= 0x18000000 && k.address + k.bytes <= 0x18600000;
      for (const auto& [key, s] : surfaces_)
        if (keep && k.address < s->address + s->bytes() && s->address < k.address + k.bytes) keep = false;
      it = keep ? std::next(it) : known_.erase(it);
    }
  }
  listing_ = true;
  processor_.run(address, size);
  listing_ = false;
  fits_in(); // they read the list's memory
  ++round_;
  if (cached_) {
    // the draws wait for whatever needs their picture (a transfer, a read): a frame sent as many lists is then one
    // pass over each buffer, where a GPU that draws by tiles would bring them in and out of its tiles for each list
    arena_known_.clear(); // the CPU may write before the next list
    if (pending_.size() > 4096 || arena_.size() > 24u << 20) flush(false);
    return;
  }
  // safe mode: memory has everything, and is where the next list starts from
  flush(true);
  for (auto& [key, s] : surfaces_) s->loaded = false;
}

Renderer::Surface& Renderer::surface(uint32_t address, uint32_t width, uint32_t height, bool depth, uint32_t format) {
  auto& slot = surfaces_[{address, width, height, depth, format}];
  if (!slot) {
    slot = std::make_unique<Surface>();
    slot->address = address, slot->width = width, slot->height = height, slot->depth = depth;
    if (depth) slot->depth_format = format;
    else slot->format = static_cast<ColorFormat>(format);
    wgpu::TextureDescriptor td{};
    td.size = {width * scale_, height * scale_, 1};
    td.format = depth ? wgpu::TextureFormat::Depth32FloatStencil8 : wgpu::TextureFormat::RGBA8Unorm;
    td.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::CopySrc | wgpu::TextureUsage::CopyDst;
    td.usage |= wgpu::TextureUsage::TextureBinding; // a depth one too: read as a color texture (depth_as_color)
    slot->texture = gpu_.device.CreateTexture(&td);
  }
  slot->used = tick_;
  return *slot;
}

// what memory holds in a surface, before this command list draws into it
void Renderer::load(Surface& s) {
  if (s.loaded || load_late(s)) return;
  deliver(s.address, s.bytes());
  Timed timed{stats_.load};
  s.loaded = true;
  if (between_) keep_loaded(s);
  const uint32_t bpp = s.pixel_bytes();
  const uint8_t* bytes = memory_.map(s.address, s.width * s.height * bpp);
  const uint32_t n = scale_, sw = s.width * n, sh = s.height * n;
  // each of the console's pixels, repeated n x n
  auto grow = [&](auto& small) {
    if (n == 1) return small;
    std::remove_reference_t<decltype(small)> big(size_t{sw} * sh * (small.size() / (size_t{s.width} * s.height)));
    const size_t unit = small.size() / (size_t{s.width} * s.height);
    for (uint32_t y = 0; y < sh; ++y)
      for (uint32_t x = 0; x < sw; ++x)
        std::memcpy(&big[(size_t{y} * sw + x) * unit], &small[(size_t{y / n} * s.width + x / n) * unit],
                    unit * sizeof small[0]);
    return big;
  };
  if (!s.depth) {
    std::vector<uint8_t> rgba(size_t{s.width} * s.height * 4, 0);
    if (bytes)
      for (uint32_t y = 0; y < s.height; ++y)
        for (uint32_t x = 0; x < s.width; ++x) {
          const Rgba c = decode(s.format, bytes + tiled_offset(x, y, s.width, bpp));
          std::memcpy(&rgba[(size_t{y} * s.width + x) * 4], c.data(), 4);
        }
    const auto big = grow(rgba);
    wgpu::TexelCopyTextureInfo dst{};
    dst.texture = s.texture;
    wgpu::TexelCopyBufferLayout layout{};
    layout.bytesPerRow = sw * 4;
    layout.rowsPerImage = sh;
    wgpu::Extent3D extent{sw, sh, 1};
    gpu_.queue.WriteTexture(&dst, big.data(), big.size(), &layout, &extent);
    return;
  }
  // the stencil straight into its aspect (0 without one), the depth by a pass, as 24 bits: D16 widened (v * 0xFFFFFF / 0xFFFF)
  std::vector<uint8_t> stencil(size_t{s.width} * s.height, 0);
  std::vector<uint32_t> depth(size_t{s.width} * s.height, 0);
  if (bytes)
    for (uint32_t y = 0; y < s.height; ++y)
      for (uint32_t x = 0; x < s.width; ++x) {
        uint32_t word = 0;
        std::memcpy(&word, bytes + tiled_offset(x, y, s.width, bpp), bpp);
        const size_t at = size_t{y} * s.width + x;
        if (bpp == 2) depth[at] = word << 8 | word >> 8;
        else depth[at] = word & 0xFFFFFF;
        if (bpp == 4) stencil[at] = static_cast<uint8_t>(word >> 24);
      }
  const auto big_stencil = grow(stencil);
  const auto big_depth = grow(depth);
  wgpu::TexelCopyTextureInfo dst{};
  dst.texture = s.texture;
  dst.aspect = wgpu::TextureAspect::StencilOnly;
  wgpu::TexelCopyBufferLayout layout{};
  layout.bytesPerRow = sw;
  layout.rowsPerImage = sh;
  wgpu::Extent3D extent{sw, sh, 1};
  gpu_.queue.WriteTexture(&dst, big_stencil.data(), big_stencil.size(), &layout, &extent);
  PendingDraw upload{};
  upload.depth_upload = true;
  upload.depth = &s;
  // a storage binding starts on 256 bytes
  make_room(arena_, 256 + big_depth.size() * 4);
  arena_.resize(align_up(static_cast<uint32_t>(arena_.size()), 256), 0);
  upload.upload_offset = static_cast<uint32_t>(arena_.size());
  arena_.resize(arena_.size() + big_depth.size() * 4);
  std::memcpy(arena_.data() + upload.upload_offset, big_depth.data(), big_depth.size() * 4);
  pending_.push_back(upload);
}

// beside: the one drawn into along with it
void Renderer::remember(Surface& s, const Surface* beside) {
  // drawn over by another: what that one drew comes before what this one will
  if (late_can())
    for (auto& [key, other] : surfaces_)
      if (other.get() != &s && other.get() != beside && other->drawn && s.address < other->address + other->bytes() && other->address < s.address + s.bytes() && !store_late(*other)) submit({other.get()});
  if (!cut(s.address, s.bytes())) deliver(s.address, s.bytes()); // the buffer holds those too, and is what is stored
  // the others there, as they were loaded: no longer what is there
  for (auto& [key, other] : surfaces_)
      if (other.get() != &s && other.get() != beside && other->loaded && !other->drawn && s.address < other->address + other->bytes() && other->address < s.address + s.bytes()) {
        if (other->view) submit({}); // those that read it as it was
        other->loaded = false;
      }
  if (on_pending && !s.pending) s.pending = true, on_pending(s.address, s.bytes(), true);
  s.before = as_it_is(s.address, s.bytes());
}

// back to memory, tiled, as the PICA leaves its buffers; bytes the game wrote since drawing began kept (remember)
void Renderer::store(Surface& s, const std::vector<uint8_t>& data) {
  Timed timed{stats_.store};
  uint8_t* memory = memory_.map(s.address, s.bytes());
  if (!memory) return;
  const size_t size = s.bytes();
  const bool changed = s.before.size() == size && !s.before.same(memory);
  std::vector<uint8_t> merged;
  if (changed) merged.assign(memory, memory + size), ++stats_.stores_merged;
  uint8_t* bytes = changed ? merged.data() : memory;
  struct Merge { // on leaving: the stored pixels into memory where the game left it alone
    Surface& s; uint8_t* memory; const std::vector<uint8_t>& merged; bool changed;
    ~Merge() {
      if (changed)
        for (size_t i = 0; i < merged.size(); ++i)
          if (memory[i] == s.before[i]) memory[i] = merged[i];
      s.before.clear();
    }
  } merge{s, memory, merged, changed};
  wrote(s.address, s.bytes());
  // the readback is at the scale: one sample per block, its top left
  const uint32_t n = scale_, row = align_up(s.width * n * 4, 256);
  if (!s.depth) {
    for (uint32_t y = 0; y < s.height; ++y)
      for (uint32_t x = 0; x < s.width; ++x) {
        const uint8_t* c = &data[size_t{y * n} * row + x * n * 4];
        encode(s.format, {c[0], c[1], c[2], c[3]}, bytes + tiled_offset(x, y, s.width, bytes_per_pixel(s.format)));
      }
    return;
  }
  const uint32_t stencil_row = align_up(s.width * n, 256);
  const size_t stencil_at = align_up(static_cast<uint32_t>(size_t{row} * s.height * n), 256);
  for (uint32_t y = 0; y < s.height; ++y)
    for (uint32_t x = 0; x < s.width; ++x) {
      float d;
      std::memcpy(&d, &data[size_t{y * n} * row + x * n * 4], 4);
      const uint32_t bpp = s.pixel_bytes();
      if (bpp == 2) {
        const uint32_t d16 = static_cast<uint32_t>(std::lround(std::clamp(d, 0.0f, 1.0f) * 65535.0f)); // exact back
        std::memcpy(bytes + tiled_offset(x, y, s.width, 2), &d16, 2);
        continue;
      }
      const uint32_t d24 = static_cast<uint32_t>(std::clamp(d, 0.0f, 1.0f) * 16777215.0f);
      const uint32_t word = d24 | uint32_t{data[stencil_at + size_t{y * n} * stencil_row + x * n]} << 24;
      std::memcpy(bytes + tiled_offset(x, y, s.width, bpp), &word, bpp); // D24: its 3 low bytes
    }
}

// so much more in one of the pending draws' arrays, which the threads making vertices are reading: moved to a larger place
// only once they are done
void Renderer::make_room(gpu::Bytes& array, size_t more) {
  if (array.capacity() - array.size() >= more) return;
  vertices_.finish();
  array.reserve(std::max(array.size() + more, array.capacity() * 2));
}

uint32_t Renderer::arena_copy(const Vertices& of) {
  // on a word boundary each vertex, so the shader reads whole words
  const uint32_t total = of.spread_size(), size = of.size();
  // the same range copied before in this list (one vertex array for many draws): that copy again; memory does
  // not change while a list runs (the CPU waits)
  auto [known, added] = arena_known_.try_emplace(of, 0u);
  if (!added) return known->second;
  const uint32_t at = static_cast<uint32_t>(arena_.size());
  known->second = at;
  make_room(arena_, total);
  if (of.stride % 4 == 0) { // copied whole: only what is past it to clear
    arena_.resize(arena_.size() + total);
    std::memset(arena_.data() + at + size, 0, total - size);
  } else {
    arena_.resize(arena_.size() + total, 0);
  }
  if (const uint8_t* bytes = memory_.map(of.address, size)) {
    of.spread(bytes, arena_.data() + at);
  } else {
    std::vector<uint8_t> found(size, 0);
    for (uint32_t i = 0; i < size; ++i)
      if (const uint8_t* b = memory_.map(of.address + i, 1)) found[i] = *b;
    of.spread(found.data(), arena_.data() + at);
  }
  return at;
}

uint32_t Renderer::lookup_tables(const pica::State& state) {
  // the same tables as the last draw's (the usual case): already uploaded
  if (last_luts_at_ != UINT32_MAX && last_tables_ == processor_.tables) return last_luts_at_;
  last_tables_ = processor_.tables;
  // the same tables met before (materials take turns): their place again
  const uint64_t hash = last_tables_ ^ 0x6C75747361743234ull;
  if (const auto seen = luts_known_.find(hash); seen != luts_known_.end()) return last_luts_at_ = seen->second;
  const uint32_t* first = state.light_tables[0].data(); // 24 tables of 256, one after the other
  const std::span<const uint32_t> lights{first, 24 * 256}, fog{state.fog_table};
  const uint32_t at = static_cast<uint32_t>(luts_held() / 2);
  for (uint32_t w : lights) {
    const float step = static_cast<float>(w >> 12 & 0x7FF) / 2047.0f;
    luts_.push_back(static_cast<float>(w & 0xFFF) / 4095.0f);
    luts_.push_back(w >> 23 & 1 ? -step : step);
  }
  for (uint32_t w : fog) {
    luts_.push_back(static_cast<float>(w >> 13 & 0x7FF) / 2048.0f);
    luts_.push_back(static_cast<float>(static_cast<int32_t>((w & 0x1FFF) << 19) >> 19) / 2048.0f);
  }
  Reach reach;
  const auto nothing = [&](int table, int entry) { return (first[table * 256 + entry] & 0xFFFFFF) == 0; };
  for (int n = 0; n < 8; ++n) {
    int last = 255, whole = 0, half = -128;
    while (last >= 0 && nothing(16 + n, last)) --last;
    while (whole < 256 && nothing(8 + n, whole)) ++whole;
    while (half < 128 && nothing(8 + n, half & 0xFF)) ++half;
    reach.distance[n] = last == 255 ? INFINITY : static_cast<float>(last + 1) / 256.0f;
    reach.cone[0][n] = whole == 256 ? INFINITY : static_cast<float>(whole) / 256.0f;
    reach.cone[1][n] = half == 128 ? INFINITY : static_cast<float>(half) / 128.0f;
  }
  reaches_[at] = reach;
  last_luts_at_ = at;
  luts_known_[hash] = at;
  return at;
}

// The textures' group of a draw, made once for each set of textures and
// samplers. It holds them, so their handles stay unique while it is cached.
wgpu::BindGroup Renderer::texture_group(const wgpu::TextureView views[3], const wgpu::Sampler samplers[3], bool layered) {
  std::array<void*, 6> key;
  for (int u = 0; u < 3; ++u) key[u] = views[u].Get(), key[3 + u] = samplers[u].Get();
  auto& slot = texture_groups_[key];
  if (slot) return slot;
  // shortcut: a game cycling through more sets than this rebuilds them; an LRU if one does
  if (texture_groups_.size() > 8192) {
    texture_groups_.clear();
    return texture_group(views, samplers, layered);
  }
  wgpu::BindGroupEntry e[6] = {};
  for (int u = 0; u < 3; ++u) {
    e[u].binding = u, e[u].textureView = views[u];
    e[3 + u].binding = 3 + u, e[3 + u].sampler = samplers[u];
  }
  wgpu::BindGroupDescriptor bd{};
  bd.layout = texture_layout(layered);
  bd.entryCount = 6;
  bd.entries = e;
  slot = gpu_.device.CreateBindGroup(&bd);
  return slot;
}

const wgpu::BindGroupLayout& Renderer::texture_layout(bool layered) {
  if (!layered) return texture_layout_;
  if (!layered_layout_) {
    wgpu::BindGroupLayoutEntry te[6] = {};
    for (int i = 0; i < 3; ++i) {
      te[i].binding = i;
      te[i].visibility = wgpu::ShaderStage::Fragment;
      te[i].texture.sampleType = wgpu::TextureSampleType::Float;
      te[i].texture.viewDimension = i ? wgpu::TextureViewDimension::e2D : wgpu::TextureViewDimension::e2DArray;
      te[3 + i].binding = 3 + i;
      te[3 + i].visibility = wgpu::ShaderStage::Fragment;
      te[3 + i].sampler.type = wgpu::SamplerBindingType::Filtering;
    }
    wgpu::BindGroupLayoutDescriptor ld{};
    ld.entryCount = 6;
    ld.entries = te;
    layered_layout_ = gpu_.device.CreateBindGroupLayout(&ld);
  }
  return layered_layout_;
}

const wgpu::BindGroupLayout& Renderer::shadow_layout() {
  if (!shadow_layout_) {
    wgpu::BindGroupLayoutEntry e{};
    e.visibility = wgpu::ShaderStage::Fragment;
    e.buffer.type = wgpu::BufferBindingType::Storage;
    wgpu::BindGroupLayoutDescriptor ld{};
    ld.entryCount = 1;
    ld.entries = &e;
    shadow_layout_ = gpu_.device.CreateBindGroupLayout(&ld);
  }
  return shadow_layout_;
}

const wgpu::PipelineLayout& Renderer::pipeline_layout(uint32_t kind) {
  if (kind == 0 || kind > 3) return pipeline_layout_;
  if (!pipeline_layouts_[kind]) {
    wgpu::BindGroupLayout layouts[3] = {layout_, texture_layout((kind & kLayered) != 0)};
    if (kind & kShadowMap) layouts[2] = shadow_layout();
    wgpu::PipelineLayoutDescriptor pld{};
    pld.bindGroupLayoutCount = kind & kShadowMap ? 3 : 2;
    pld.bindGroupLayouts = layouts;
    pipeline_layouts_[kind] = gpu_.device.CreatePipelineLayout(&pld);
  }
  return pipeline_layouts_[kind];
}

// A shadow map's fragments read what they write, which no blending does: its words go to a buffer the draws change,
// then back. RGBA8 as a word is the strength, then the depth's 24 bits, lowest first
void Renderer::open_shadow(const wgpu::CommandEncoder& encoder, Surface& s) {
  const uint32_t w = s.width * scale_, h = s.height * scale_, row = align_up(w * 4, 256);
  if (!s.shadow_words) {
    wgpu::BufferDescriptor bd{};
    bd.size = uint64_t{row} * h;
    bd.usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopySrc | wgpu::BufferUsage::CopyDst;
    s.shadow_words = gpu_.device.CreateBuffer(&bd);
    wgpu::BindGroupEntry e{};
    e.buffer = s.shadow_words, e.size = bd.size;
    wgpu::BindGroupDescriptor gd{};
    gd.layout = shadow_layout();
    gd.entryCount = 1;
    gd.entries = &e;
    s.shadow_group = gpu_.device.CreateBindGroup(&gd);
    wgpu::TextureDescriptor td{};
    td.size = {w, h, 1};
    td.format = wgpu::TextureFormat::R8Unorm;
    td.usage = wgpu::TextureUsage::RenderAttachment;
    s.shadow_target = gpu_.device.CreateTexture(&td).CreateView();
  }
  wgpu::TexelCopyTextureInfo from{};
  from.texture = s.texture;
  wgpu::TexelCopyBufferInfo to{};
  to.buffer = s.shadow_words;
  to.layout.bytesPerRow = row, to.layout.rowsPerImage = h;
  wgpu::Extent3D extent{w, h, 1};
  encoder.CopyTextureToBuffer(&from, &to, &extent);
}

void Renderer::close_shadow(const wgpu::CommandEncoder& encoder, Surface& s) {
  const uint32_t w = s.width * scale_, h = s.height * scale_;
  wgpu::TexelCopyBufferInfo from{};
  from.buffer = s.shadow_words;
  from.layout.bytesPerRow = align_up(w * 4, 256), from.layout.rowsPerImage = h;
  wgpu::TexelCopyTextureInfo to{};
  to.texture = s.texture;
  wgpu::Extent3D extent{w, h, 1};
  encoder.CopyBufferToTexture(&from, &to, &extent);
}

// Linear fog (0x0E2 a slope, 0x0E3 an offset, 11 bits of each after the point) as a table like the usual one's: its
// 128 pieces are of one line, which the shader clamps after interpolating
uint32_t Renderer::linear_fog(const pica::State& state) {
  const uint32_t content[2] = {state.regs[0x0E2] & 0xFFFF, state.regs[0x0E3] & 0xFFFF};
  const uint64_t hash = fnv(reinterpret_cast<const uint8_t*>(content), sizeof content);
  if (const auto seen = luts_known_.find(hash); seen != luts_known_.end()) return seen->second;
  const float slope = static_cast<float>(static_cast<int16_t>(content[0])) / 2048.0f;
  const float offset = static_cast<float>(static_cast<int16_t>(content[1])) / 2048.0f;
  const uint32_t at = static_cast<uint32_t>(luts_held() / 2);
  for (int i = 0; i < 128; ++i) luts_.push_back(slope * static_cast<float>(i) / 128.0f + offset), luts_.push_back(slope / 128.0f);
  luts_known_[hash] = at;
  return at;
}

// The sampler a texture unit's configuration register describes: its wraps
// (the border is the shader's), its filters.
wgpu::Sampler Renderer::sampler(uint32_t config) {
  const uint32_t key = config & 0x01007706;
  auto& slot = samplers_[key];
  if (slot) return slot;
  auto wrap = [](uint32_t mode) {
    switch (mode & 7) {
    case 2: case 6: case 7: return wgpu::AddressMode::Repeat;
    case 3: return wgpu::AddressMode::MirrorRepeat;
    default: return wgpu::AddressMode::ClampToEdge; // edge, and border outside the shader's test
    }
  };
  auto filter = [](uint32_t bit) { return bit ? wgpu::FilterMode::Linear : wgpu::FilterMode::Nearest; };
  wgpu::SamplerDescriptor sd{};
  sd.addressModeU = wrap(key >> 12);
  sd.addressModeV = wrap(key >> 8);
  sd.magFilter = filter(key >> 1 & 1);
  sd.minFilter = filter(key >> 2 & 1);
  sd.mipmapFilter = key >> 24 & 1 ? wgpu::MipmapFilterMode::Linear : wgpu::MipmapFilterMode::Nearest;
  // PN_ANISOTROPY=n: textures the game filters linearly read along their slope, n samples at most
  const int anisotropy = draw::texture_anisotropy;
  if (anisotropy > 1 && (key >> 2 & 1)) {
    sd.magFilter = sd.minFilter = wgpu::FilterMode::Linear;
    sd.mipmapFilter = wgpu::MipmapFilterMode::Linear;
    sd.maxAnisotropy = static_cast<uint16_t>(std::min(anisotropy, 16));
  }
  slot = gpu_.device.CreateSampler(&sd);
  return slot;
}

namespace {
// textures as files (uncompressed 32-bit TGA: any editor reads and writes it), named by content: a pack of
// replacements made from a dump works from one run to the next, wherever the game puts its textures
void write_tga(const std::string& path, uint32_t w, uint32_t h, const uint8_t* rgba) {
  std::ofstream out(path, std::ios::binary);
  uint8_t header[18] = {};
  header[2] = 2, header[12] = w & 0xFF, header[13] = w >> 8, header[14] = h & 0xFF, header[15] = h >> 8;
  header[16] = 32, header[17] = 0x28; // top-left origin, 8 bits of alpha
  out.write(reinterpret_cast<const char*>(header), 18);
  std::vector<uint8_t> bgra(size_t{w} * h * 4);
  for (size_t i = 0; i < size_t{w} * h; ++i)
    bgra[i * 4] = rgba[i * 4 + 2], bgra[i * 4 + 1] = rgba[i * 4 + 1], bgra[i * 4 + 2] = rgba[i * 4], bgra[i * 4 + 3] = rgba[i * 4 + 3];
  out.write(reinterpret_cast<const char*>(bgra.data()), static_cast<std::streamsize>(bgra.size()));
}
bool read_tga(const std::string& path, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba) {
  std::ifstream in(path, std::ios::binary);
  uint8_t header[18];
  if (!in.read(reinterpret_cast<char*>(header), 18) || header[2] != 2 || (header[16] != 32 && header[16] != 24)) return false;
  w = header[12] | header[13] << 8, h = header[14] | header[15] << 8;
  const uint32_t bpp = header[16] / 8;
  if (!w || !h || w > 8192 || h > 8192) return false;
  in.seekg(18 + header[0]);
  std::vector<uint8_t> raw(size_t{w} * h * bpp);
  if (!in.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()))) return false;
  rgba.resize(size_t{w} * h * 4);
  const bool top_down = header[17] & 0x20;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const uint8_t* p = &raw[(size_t{top_down ? y : h - 1 - y} * w + x) * bpp];
      uint8_t* o = &rgba[(size_t{y} * w + x) * 4];
      o[0] = p[2], o[1] = p[1], o[2] = p[0], o[3] = bpp == 4 ? p[3] : 0xFF;
    }
  return true;
}
} // namespace

wgpu::TextureView Renderer::texture(const pica::State& state, int unit, uint32_t size[4], float border[4],
                                    float lod[4]) {
  static uint32_t turn = 0, turn_back = 0, turn_known = 0; // (the engine is one thread's at a time)
  Sampled timed{stats_.textures, turn};
  const auto& r = state.regs;
  const uint32_t base = kTextureUnits[unit];
  const uint32_t dimensions = r[base + 1], height = dimensions & 0x7FF, width = dimensions >> 16 & 0x7FF;
  const uint32_t config = r[base + 2], lod_reg = r[base + 3];
  const uint32_t address = (r[base + 4] & 0x0FFFFFFF) << 3;
  const uint32_t format = r[unit == 0 ? base + 13 : base + 5] & 0xF;
  unpack(r[base], border);
  if (width == 0 || height == 0 || address == 0 || format > 13) {
    size[0] = size[1] = size[2] = 1, size[3] = 0;
    lod[0] = lod[1] = lod[2] = lod[3] = 0;
    return empty_texture_;
  }
  const uint32_t largest = lod_reg >> 16 & 0xF;
  const uint32_t tz = std::min<uint32_t>(std::countr_zero(width), std::countr_zero(height));
  const uint32_t levels = 1 + std::min(largest, tz >= 3 ? tz - 3 : 0);
  // PN_MIPMAPS=1: a texture with no smaller levels that the game filters linearly gets them, averaged here
  const bool mipmaps = draw::texture_mipmaps;
  const uint32_t made = mipmaps && levels == 1 && (config >> 2 & 1) && std::has_single_bit(width) &&
                                std::has_single_bit(height) && std::min(width, height) >= 16
                            ? 1 + std::countr_zero(std::min(width, height)) - 2 // down to 4 texels
                            : 0;
  size[0] = width, size[1] = height, size[2] = made ? made : levels, size[3] = config;
  const uint32_t max = made ? made - 1 : std::min(largest, levels - 1);
  lod[0] = static_cast<float>(static_cast<int32_t>(lod_reg << 19) >> 19) / 256.0f;
  lod[1] = made ? 0.0f : static_cast<float>(std::min(lod_reg >> 24 & 0xF, max));
  lod[2] = static_cast<float>(max);
  lod[3] = static_cast<float>((config >> 2 & 1) | (config >> 24 & 1) << 1);

  ++stats_.tex_calls;
  // render to texture: a texture that is a color buffer the GPU holds (drawn or loaded), of the same size and
  // format, is read from the GPU as it is, without the trip through memory (finish the work, read back, encode,
  // hash, decode, send again) that cost Smash a quarter of its time. Not the buffer the draw renders into.
  // The GPU holds the others at 8 bits where the console has its few: a copy with those few (color_as_memory).
  // PN_NO_RTT=1 turns it off; PN_RTT_RGBA8=1 leaves the others to memory
  static const bool rtt = std::getenv("PN_NO_RTT") == nullptr, rtt_all = std::getenv("PN_RTT_RGBA8") == nullptr;
  if (rtt && cached_ && levels == 1 && format <= 4 && address != (r[0x11D] & 0x0FFFFFFF) << 3) {
    static constexpr ColorFormat as_buffer[5] = {ColorFormat::RGBA8, ColorFormat::RGB8, ColorFormat::RGB5A1,
                                                 ColorFormat::RGB565, ColorFormat::RGBA4};
    for (auto& [key, s] : surfaces_) {
      if (s->depth || s->address != address || s->width != width || s->height != height ||
          s->format != as_buffer[format] || !(s->drawn || s->loaded))
        continue;
      ++stats_.rtt_seen[format];
      if (format != 0 && !rtt_all) break;
      ++stats_.textures_from_buffers;
      if (format != 0) {
        s->used = tick_;
        return color_as_memory(*s);
      }
      if (!s->view) s->view = s->texture.CreateView();
      s->used = tick_;
      return s->view;
    }
    // a D24S8 depth buffer read as RGBA8 (Pokemon's effects): its words made on the GPU as memory would hold them
    if (format == 0)
      for (auto& [key, s] : surfaces_)
        if (s->depth && s->depth_format == 3 && s->address == address && s->width == width && s->height == height &&
            (s->drawn || s->loaded)) {
          ++stats_.textures_from_depth;
          s->used = tick_;
          return depth_as_color(*s);
        }
  }
  if (rtt && cached_ && levels > 1 && format <= 4)
    if (const wgpu::TextureView view = chain_texture(state, address, width, height, format, levels)) return view;
  uint32_t bytes = 0;
  for (uint32_t l = 0; l < levels; ++l) bytes += texture::size(format, std::max(width >> l, 1u), std::max(height >> l, 1u));
  // PN_RTT_LOG=1: textures over a drawn color buffer the fast way above did not take (the first 40 kinds)
  static const bool rtt_log = std::getenv("PN_RTT_LOG") != nullptr || std::getenv("PN_LOG_SLOW") != nullptr;
  if (rtt_log)
    for (auto& [key, s] : surfaces_)
      if (s->drawn && address < s->address + s->bytes() && s->address < address + bytes) {
        static std::set<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>> told;
        const auto kind = std::tuple{width, height, format, levels, s->width, s->height,
                                     static_cast<uint32_t>(s->format) | (s->depth ? 0x100u : 0u) | (address - s->address) << 12};
        if (told.size() < 40 && told.insert(kind).second)
          std::fprintf(stderr, "[picanative] texture %08x %ux%u format %u levels %u over a drawn %s buffer %08x %ux%u format %u\n",
                       address, width, height, format, levels, s->depth ? "depth" : "color", s->address, s->width, s->height,
                       s->depth ? s->depth_format : static_cast<uint32_t>(s->format));
      }
  // a picture made on the GPU by other means (a copy, a transfer): a buffer of its own from it, without a wait
  if (rtt && levels == 1 && format <= 4 && width % 8 == 0 && height % 8 == 0 && address != (r[0x11D] & 0x0FFFFFFF) << 3 && late_can() && late_in(address, bytes)) {
    static constexpr ColorFormat as_buffer[5] = {ColorFormat::RGBA8, ColorFormat::RGB8, ColorFormat::RGB5A1, ColorFormat::RGB565, ColorFormat::RGBA4};
    Surface& s = surface(address, width, height, false, static_cast<uint32_t>(as_buffer[format]));
    if (s.loaded || load_late(s)) {
      if (!s.view) s.view = s.texture.CreateView();
      return s.view;
    }
  }
  bool known = false;
  Stamp seen;
  // drawn into in this command list: memory has to get it first
  {
    Sampled t{stats_.tex_writeback, turn_back};
    doing_ = {"texture", {address, width, height, format, levels}};
    write_back(address, bytes, false);
  }
  {
    Sampled t{stats_.tex_known, turn_known};
    const auto found = known_.find({address, format, width | height << 16, levels});
    if (found != known_.end()) {
      Known& k = found->second;
      if (!trusted_ && on_watch && !k.asked) {
        const Stamp now = stamp(address, bytes);
        k.asked = now && now == k.stamp;
        known = !k.asked, seen = now; // its content looked at again, that of this moment
      }
      if (!known) {
        if (Was::checked() && !trusted_)
          if (const uint8_t* data = memory_.map(address, bytes)) {
            const uint32_t id[4] = {address, format, width | height << 16, levels};
            const auto as = textures_.find(fnv(reinterpret_cast<const uint8_t*>(id), sizeof id, fnv(data, bytes)));
            if (as == textures_.end() || as->second.get() != k.texture) Was::missed("a texture");
          }
        return k.texture->used = tick_, k.texture->view;
      }
    }
  }
  Timed hashing{stats_.tex_hash};
  const uint8_t* data = memory_.map(address, bytes);
  std::vector<uint8_t> copy;
  if (!data) {
    copy.assign(bytes, 0);
    for (uint32_t i = 0; i < bytes; ++i)
      if (const uint8_t* b = memory_.map(address + i, 1)) copy[i] = *b;
    data = copy.data();
  }
  uint64_t key = fnv(data, bytes);
  const uint32_t id[4] = {address, format, width | height << 16, levels};
  key = fnv(reinterpret_cast<const uint8_t*>(id), sizeof id, key);
  auto& slot = textures_[key];
  if (slot) {
    known_[{address, format, width | height << 16, levels}] = {address, bytes, slot.get(), seen, true};
    slot->used = tick_;
    return slot->view;
  }
  Timed decoding{stats_.tex_decode};
  // PN_TEXTURE_DUMP=folder: each texture with no smaller levels saved as <content>.tga; PN_TEXTURE_PACK=folder:
  // one of the same name there taken in its place, at its own size (an HD pack; improvements, both off)
  static const char* dump_dir = std::getenv("PN_TEXTURE_DUMP");
  static const char* pack_dir = std::getenv("PN_TEXTURE_PACK");
  if ((dump_dir || pack_dir) && levels == 1) {
    const uint32_t shape[2] = {format, width | height << 16};
    const uint64_t content = fnv(reinterpret_cast<const uint8_t*>(shape), sizeof shape, fnv(data, bytes));
    char name[40];
    std::snprintf(name, sizeof name, "%016llx.tga", static_cast<unsigned long long>(content));
    if (pack_dir) {
      uint32_t w = 0, h = 0;
      std::vector<uint8_t> rgba;
      if (read_tga(std::string(pack_dir) + "/" + name, w, h, rgba)) {
        slot = std::make_unique<Texture>();
        wgpu::TextureDescriptor td{};
        td.size = {w, h, 1};
        td.format = wgpu::TextureFormat::RGBA8Unorm;
        td.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
        slot->texture = gpu_.device.CreateTexture(&td);
        wgpu::TexelCopyTextureInfo dst{};
        dst.texture = slot->texture;
        wgpu::TexelCopyBufferLayout layout{};
        layout.bytesPerRow = w * 4;
        layout.rowsPerImage = h;
        wgpu::Extent3D extent{w, h, 1};
        gpu_.queue.WriteTexture(&dst, rgba.data(), rgba.size(), &layout, &extent);
        slot->view = slot->texture.CreateView();
        ++stats_.textures_replaced;
        known_[{address, format, width | height << 16, levels}] = {address, bytes, slot.get(), {}, true};
        return slot->view;
      }
    }
    if (dump_dir) {
      const std::string path = std::string(dump_dir) + "/" + name;
      if (!std::ifstream(path)) {
        std::vector<uint8_t> rgba;
        texture::decode(format, data, bytes, width, height, rgba);
        write_tga(path, width, height, rgba.data());
      }
    }
  }
  // a large texture the game changes in part (an atlas it streams tiles into): the rows of 8x8 tiles that
  // changed, decoded and sent alone, into the same GPU texture (once the work using its old content is sent)
  const auto place = std::tuple{address, format, width | height << 16, levels};
  constexpr uint32_t kPartial = 0x40000;
  const uint32_t row_bytes = texture::size(format, width, 8), rows = height / 8;
  const uint32_t larger = upscale_ > 1 && levels == 1 && !made && (config >> 1 & 1) && std::max(width, height) <= 1024 ? upscale_ : 1;
  if (bytes >= kPartial && levels == 1 && larger == 1 && rows && row_bytes * rows == bytes) {
    const auto before = previous_.find(place);
    if (before != previous_.end()) {
      const auto old = textures_.find(before->second.key);
      if (old != textures_.end() && old->second && before->second.bytes.size() == bytes) {
        std::vector<uint32_t> changed;
        for (uint32_t r = 0; r < rows; ++r)
          if (std::memcmp(data + size_t{r} * row_bytes, before->second.bytes.data() + size_t{r} * row_bytes, row_bytes))
            changed.push_back(r);
        if (changed.size() * 2 <= rows) {
          if (!pending_.empty()) flush(false); // draws recorded with the old content first
          slot = std::move(old->second);
          textures_.erase(old);
          std::vector<uint8_t> rgba;
          for (size_t i = 0; i < changed.size();) {
            size_t j = i + 1;
            while (j < changed.size() && changed[j] == changed[j - 1] + 1) ++j;
            const uint32_t first = changed[i], count = static_cast<uint32_t>(j - i);
            texture::decode(format, data + size_t{first} * row_bytes, size_t{count} * row_bytes, width, count * 8, rgba);
            wgpu::TexelCopyTextureInfo dst{};
            dst.texture = slot->texture;
            dst.origin = {0, first * 8, 0};
            wgpu::TexelCopyBufferLayout layout{};
            layout.bytesPerRow = width * 4;
            layout.rowsPerImage = count * 8;
            wgpu::Extent3D extent{width, count * 8, 1};
            gpu_.queue.WriteTexture(&dst, rgba.data(), rgba.size(), &layout, &extent);
            i = j;
          }
          ++stats_.textures_updated;
          before->second.key = key;
          before->second.bytes.assign(data, data + bytes);
          before->second.changed = tick_;
          known_[place] = {address, bytes, slot.get(), {}, true};
          return slot->view;
        }
      }
    }
  }
  slot = std::make_unique<Texture>();
  // compressed as the game has it, where the GPU takes that and nothing is changed in it
  std::vector<std::vector<uint8_t>> blocks;
  if (format == 12 && gpu_.etc2 && larger == 1 && !made && bytes < kPartial) {
    uint32_t from = 0;
    for (uint32_t l = 0; l < levels; ++l) {
      const uint32_t w = std::max(width >> l, 1u), h = std::max(height >> l, 1u), level_bytes = texture::size(format, w, h);
      if (!texture::etc2(data + from, level_bytes, w, h, blocks.emplace_back())) { blocks.clear(); break; }
      from += level_bytes;
    }
  }
  if (!blocks.empty()) ++stats_.textures_compressed;
  ++stats_.textures_decoded;
  // PN_TEXTURE_LOG: which textures are decoded again and again (address, format, size, drawn there by the GPU?)
  static const bool log = std::getenv("PN_TEXTURE_LOG") != nullptr;
  if (log) {
    static std::map<std::tuple<uint32_t, uint32_t, uint32_t>, uint64_t> decoded;
    const uint64_t n = ++decoded[{address, format, width | height << 16}];
    bool surface = false;
    for (const auto& [k, s] : surfaces_)
      if (address < s->address + s->bytes() && s->address < address + bytes) surface = true;
    if (n == 10 || n == 100 || n == 1000 || n == 10000)
      std::fprintf(stderr, "[picanative] texture %08x format %u %ux%u decoded %llu times%s\n", address, format, width,
                   height, static_cast<unsigned long long>(n), surface ? " (a surface the GPU draws)" : "");
  }
  wgpu::TextureDescriptor td{};
  td.size = {width * larger, height * larger, 1};
  td.mipLevelCount = made ? made : levels;
  td.format = blocks.empty() ? wgpu::TextureFormat::RGBA8Unorm : wgpu::TextureFormat::ETC2RGB8Unorm;
  td.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
  slot->texture = gpu_.device.CreateTexture(&td);
  slot->used = tick_, slot->bytes = uint64_t{td.size.width} * td.size.height * (blocks.empty() ? 8 : 1) / 2;
  if (td.mipLevelCount > 1) slot->bytes += slot->bytes / 3;
  std::vector<uint8_t> rgba;
  uint32_t at = 0;
  for (uint32_t l = 0; l < td.mipLevelCount; ++l) {
    uint32_t w = std::max(width >> l, 1u), h = std::max(height >> l, 1u);
    if (!blocks.empty()) {
      wgpu::TexelCopyTextureInfo dst{};
      dst.texture = slot->texture;
      dst.mipLevel = l;
      wgpu::TexelCopyBufferLayout layout{};
      layout.bytesPerRow = w * 2;
      layout.rowsPerImage = h / 4;
      const wgpu::Extent3D extent{w, h, 1};
      gpu_.queue.WriteTexture(&dst, blocks[l].data(), blocks[l].size(), &layout, &extent);
      continue;
    }
    if (l < levels) {
      const uint32_t level_bytes = texture::size(format, w, h);
      texture::decode(format, data + at, level_bytes, w, h, rgba);
      at += level_bytes;
      if (larger > 1) rgba = texture::enlarge(rgba, w, h, larger), w *= larger, h *= larger;
    } else { // a made level: each texel the average of the four above it
      std::vector<uint8_t> half(size_t{w} * h * 4);
      const uint32_t pw = w * 2;
      for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
          for (uint32_t k = 0; k < 4; ++k) {
            const auto px = [&](uint32_t xx, uint32_t yy) { return uint32_t{rgba[(size_t{yy} * pw + xx) * 4 + k]}; };
            half[(size_t{y} * w + x) * 4 + k] =
                static_cast<uint8_t>((px(2 * x, 2 * y) + px(2 * x + 1, 2 * y) + px(2 * x, 2 * y + 1) + px(2 * x + 1, 2 * y + 1) + 2) / 4);
          }
      rgba.swap(half);
    }
    wgpu::TexelCopyTextureInfo dst{};
    dst.texture = slot->texture;
    dst.mipLevel = l;
    wgpu::TexelCopyBufferLayout layout{};
    layout.bytesPerRow = w * 4;
    layout.rowsPerImage = h;
    wgpu::Extent3D extent{w, h, 1};
    gpu_.queue.WriteTexture(&dst, rgba.data(), rgba.size(), &layout, &extent);
  }
  slot->view = slot->texture.CreateView();
  known_[{address, format, width | height << 16, levels}] = {address, bytes, slot.get(), {}, true};
  if (bytes >= kPartial && levels == 1) previous_[place] = {key, std::vector<uint8_t>(data, data + bytes), tick_};
  return slot->view;
}

wgpu::TextureView Renderer::chain_texture(const pica::State& state, uint32_t address, uint32_t width, uint32_t height, uint32_t format, uint32_t levels) {
  static constexpr ColorFormat kAsBuffer[5] = {ColorFormat::RGBA8, ColorFormat::RGB8, ColorFormat::RGB5A1, ColorFormat::RGB565, ColorFormat::RGBA4};
  const uint32_t drawn_into = (state.regs[0x11D] & 0x0FFFFFFF) << 3;
  std::vector<Surface*> of(levels, nullptr);
  std::vector<std::pair<const Surface*, uint64_t>> made_of;
  uint32_t bytes = 0;
  bool any = false;
  for (uint32_t l = 0; l < levels; ++l) {
    const uint32_t w = std::max(width >> l, 1u), h = std::max(height >> l, 1u), at = address + bytes, size = texture::size(format, w, h);
    if (drawn_into >= at && drawn_into < at + size) return nullptr;
    bool other = false;
    for (auto& [key, s] : surfaces_) {
      if (!s->drawn || at >= s->address + s->bytes() || s->address >= at + size) continue;
      if (!s->depth && s->address == at && s->width == w && s->height == h && s->format == kAsBuffer[format]) of[l] = s.get(), any = true;
      else other = true;
    }
    if (other) return nullptr;
    made_of.push_back({of[l], of[l] ? of[l]->version : 0});
    bytes += size;
  }
  if (!any) return nullptr;
  auto& chain = chains_[{address, format, width | height << 16, levels}];
  chain.used = tick_, chain.bytes = bytes;
  for (Surface* s : of)
    if (s) s->used = tick_;
  if (chain.texture && chain.made_of == made_of) return chain.view;
  Timed chain_timed{stats_.chain_time};
  ++stats_.chains_remade;
  deliver(address, bytes);
  // In order with the draws, as one of them, where the levels drawn into are RGBA8 and those from memory are in the texture
  // already as memory has them: a submit of their own first, for the draws into those buffers, was most of what a
  // chain made again cost (Luigi's Mansion 2 makes two or three a picture)
  if (!between_ && format == 0 && chain.texture && chain.in_memory.size() == levels) {
    bool in_order = true;
    uint32_t drawn = 0;
    for (uint32_t l = 0, at = address; l < levels && in_order; ++l) {
      const uint32_t size = texture::size(format, std::max(width >> l, 1u), std::max(height >> l, 1u));
      if (of[l]) ++drawn;
      else {
        const uint8_t* data = memory_.map(at, size);
        in_order = data && chain.in_memory[l].size() == size && std::memcmp(chain.in_memory[l].data(), data, size) == 0;
      }
      at += size;
    }
    if (in_order && drawn <= std::size(PendingDraw{}.views)) {
      auto copies = std::make_shared<std::vector<PendingDraw::Copy>>();
      PendingDraw op{};
      for (uint32_t l = 0, k = 0; l < levels; ++l) {
        if (!of[l]) continue;
        if (!of[l]->view) of[l]->view = of[l]->texture.CreateView();
        op.views[k++] = of[l]->view;
        copies->push_back({of[l]->texture, chain.texture, l, {std::max(width >> l, 1u) * scale_, std::max(height >> l, 1u) * scale_, 1}});
        chain.in_memory[l].clear();
      }
      op.copies = std::move(copies);
      pending_.push_back(std::move(op));
      chain.made_of = std::move(made_of);
      ++stats_.chains_made;
      return chain.view;
    }
  }
  submit_for(of, chain.view); // the draws into the levels first, and those that read the texture as it was
  flush_ops(); // (a copy into its levels among them: written at once below)
  if (!chain.texture) {
    std::erase_if(chains_, [&](const auto& c) { return c.second.used + 600 < tick_; });
    wgpu::TextureDescriptor td{};
    td.size = {width * scale_, height * scale_, 1};
    td.mipLevelCount = levels;
    td.format = wgpu::TextureFormat::RGBA8Unorm;
    td.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
    chain.texture = gpu_.device.CreateTexture(&td);
    chain.view = chain.texture.CreateView();
    chain.in_memory.clear();
  }
  chain.in_memory.resize(levels);
  std::vector<wgpu::Texture> from(levels);
  for (uint32_t l = 0; l < levels; ++l)
    if (of[l]) from[l] = format == 0 ? of[l]->texture : (color_as_memory(*of[l]), of[l]->as_color);
  const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
  std::vector<uint8_t> rgba;
  for (uint32_t l = 0, at = address; l < levels; ++l) {
    const uint32_t w = std::max(width >> l, 1u), h = std::max(height >> l, 1u), size = texture::size(format, w, h);
    wgpu::TexelCopyTextureInfo to{};
    to.texture = chain.texture, to.mipLevel = l;
    const wgpu::Extent3D extent{w * scale_, h * scale_, 1};
    std::vector<uint8_t>& was = chain.in_memory[l];
    if (from[l]) {
      wgpu::TexelCopyTextureInfo source{};
      source.texture = from[l];
      encoder.CopyTextureToTexture(&source, &to, &extent);
      was.clear();
    } else {
      const uint8_t* data = memory_.map(at, size);
      // A level from memory is the same as when it was made, most times: the chain is made again for its levels drawn
      // into, which change in every picture; decoding the others each time was most of the time textures took
      if (data && was.size() == size && std::memcmp(was.data(), data, size) == 0) {
        at += size;
        continue;
      }
      if (data) was.assign(data, data + size);
      else was.clear();
      const std::vector<uint8_t> none(data ? 0 : size, 0);
      texture::decode(format, data ? data : none.data(), size, w, h, rgba);
      if (scale_ > 1) { // each texel as many times as the buffers' pixels
        std::vector<uint8_t> big(rgba.size() * scale_ * scale_);
        for (size_t y = 0, k = 0; y < extent.height; ++y)
          for (size_t x = 0; x < extent.width; ++x, k += 4) std::memcpy(&big[k], &rgba[(y / scale_ * w + x / scale_) * 4], 4);
        rgba.swap(big);
      }
      wgpu::TexelCopyBufferLayout layout{};
      layout.bytesPerRow = extent.width * 4, layout.rowsPerImage = extent.height;
      gpu_.queue.WriteTexture(&to, rgba.data(), rgba.size(), &layout, &extent);
    }
    at += size;
  }
  const wgpu::CommandBuffer commands = encoder.Finish();
  send(commands);
  chain.made_of = std::move(made_of);
  ++stats_.chains_made;
  return chain.view;
}

// Texture unit 0 as a cube: six faces, each a texture like the others, in the layers of one
wgpu::TextureView Renderer::cube_texture(const pica::State& state, uint32_t size[4], float border[4], float lod[4]) {
  Timed timed{stats_.textures};
  const auto& r = state.regs;
  const uint32_t height = r[0x082] & 0x7FF, width = r[0x082] >> 16 & 0x7FF, config = r[0x083], lod_reg = r[0x084];
  const uint32_t format = r[0x08E] & 0xF, first = r[0x085] & 0x0FFFFFFF;
  unpack(r[0x081], border);
  if (width == 0 || height == 0 || first == 0 || format > 13) {
    size[0] = size[1] = size[2] = 1, size[3] = 0;
    lod[0] = lod[1] = lod[2] = lod[3] = 0;
    if (!empty_cube_) {
      wgpu::TextureDescriptor td{};
      td.size = {1, 1, 6};
      td.format = wgpu::TextureFormat::RGBA8Unorm;
      td.usage = wgpu::TextureUsage::TextureBinding; // zero, as WebGPU makes them
      wgpu::TextureViewDescriptor vd{};
      vd.dimension = wgpu::TextureViewDimension::e2DArray;
      empty_cube_ = gpu_.device.CreateTexture(&td).CreateView(&vd);
    }
    return empty_cube_;
  }
  const uint32_t tz = std::min<uint32_t>(std::countr_zero(width), std::countr_zero(height));
  const uint32_t levels = 1 + std::min(lod_reg >> 16 & 0xF, tz >= 3 ? tz - 3 : 0);
  size[0] = width, size[1] = height, size[2] = levels, size[3] = config;
  lod[0] = static_cast<float>(static_cast<int32_t>(lod_reg << 19) >> 19) / 256.0f;
  lod[1] = static_cast<float>(std::min(lod_reg >> 24 & 0xF, levels - 1));
  lod[2] = static_cast<float>(levels - 1);
  lod[3] = static_cast<float>((config >> 2 & 1) | (config >> 24 & 1) << 1);

  ++stats_.tex_calls;
  uint32_t bytes = 0;
  for (uint32_t l = 0; l < levels; ++l) bytes += texture::size(format, std::max(width >> l, 1u), std::max(height >> l, 1u));
  // the first address whole, the others' 6 high bits taken from it. Each face is known on its own (its place in the
  // key past the levels), with the texture they all are in: memory changed under one, the others are not enough
  uint32_t addresses[6];
  const auto place = [&](uint32_t face) { return std::tuple{addresses[face], format, width | height << 16, levels | (face + 1) << 8}; };
  for (uint32_t f = 0; f < 6; ++f) addresses[f] = (f ? (first & ~0x3FFFFFu) | (r[0x085 + f] & 0x3FFFFF) : first) << 3;
  // shortcut: faces the GPU drew go through memory (a texture read from color buffers has no layers)
  for (uint32_t f = 0; f < 6; ++f) write_back(addresses[f], bytes, false);
  Texture* known = nullptr;
  for (uint32_t f = 0; f < 6; ++f) {
    const auto found = known_.find(place(f));
    if (found == known_.end() || (f && found->second.texture != known)) {
      known = nullptr;
      break;
    }
    known = found->second.texture;
  }
  Stamp stamps[6];
  if (!trusted_ && on_watch && known)
    for (uint32_t f = 0; f < 6; ++f) {
      Known& k = known_.find(place(f))->second;
      if (k.asked) continue;
      stamps[f] = stamp(addresses[f], bytes);
      if (!(k.asked = stamps[f] && stamps[f] == k.stamp)) known = nullptr;
      if (!known) break;
    }
  if (known) return known->used = tick_, known->view;
  std::vector<uint8_t> data(size_t{bytes} * 6, 0);
  uint64_t key = fnv(reinterpret_cast<const uint8_t*>(addresses), sizeof addresses);
  for (uint32_t f = 0; f < 6; ++f)
    if (const uint8_t* from = memory_.map(addresses[f], bytes)) std::memcpy(data.data() + size_t{f} * bytes, from, bytes);
  const uint32_t id[3] = {format, width | height << 16, levels};
  key = fnv(data.data(), data.size(), fnv(reinterpret_cast<const uint8_t*>(id), sizeof id, key));
  auto& slot = textures_[key];
  if (!slot) {
    slot = std::make_unique<Texture>();
    ++stats_.textures_decoded;
    wgpu::TextureDescriptor td{};
    td.size = {width, height, 6};
    td.mipLevelCount = levels;
    td.format = wgpu::TextureFormat::RGBA8Unorm;
    td.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
    slot->texture = gpu_.device.CreateTexture(&td);
    slot->bytes = uint64_t{width} * height * 4 * 6;
    if (levels > 1) slot->bytes += slot->bytes / 3;
    std::vector<uint8_t> rgba;
    for (uint32_t f = 0; f < 6; ++f) {
      const uint8_t* from = data.data() + size_t{f} * bytes;
      for (uint32_t l = 0; l < levels; ++l) {
        const uint32_t w = std::max(width >> l, 1u), h = std::max(height >> l, 1u), level_bytes = texture::size(format, w, h);
        texture::decode(format, from, level_bytes, w, h, rgba);
        from += level_bytes;
        wgpu::TexelCopyTextureInfo dst{};
        dst.texture = slot->texture;
        dst.mipLevel = l;
        dst.origin = {0, 0, f};
        wgpu::TexelCopyBufferLayout layout{};
        layout.bytesPerRow = w * 4;
        layout.rowsPerImage = h;
        wgpu::Extent3D extent{w, h, 1};
        gpu_.queue.WriteTexture(&dst, rgba.data(), rgba.size(), &layout, &extent);
      }
    }
    wgpu::TextureViewDescriptor vd{};
    vd.dimension = wgpu::TextureViewDimension::e2DArray;
    slot->view = slot->texture.CreateView(&vd);
  }
  slot->used = tick_;
  for (uint32_t f = 0; f < 6; ++f) known_[place(f)] = {addresses[f], bytes, slot.get(), stamps[f], true};
  return slot->view;
}

bool Renderer::load_translations(const std::string& path, std::string& error) {
  shadergen::Translations loaded;
  if (!shadergen::load_translations(path, loaded, error)) return false;
  stats_.programs_ahead += loaded.size();
  translations_.merge(loaded);
  return true;
}

struct Renderer::Described {
  wgpu::RenderPipelineDescriptor pd{};
  wgpu::ColorTargetState target{};
  wgpu::BlendState blend{};
  wgpu::FragmentState fs{};
  wgpu::DepthStencilState ds{};
  wgpu::VertexAttribute attributes[draw::kWorkedVectors]{};
  wgpu::VertexBufferLayout vertices{};
};

// one thread makes it, the others that want it wait
wgpu::ShaderModule Renderer::shared_module(const std::string& text) {
  std::unique_lock held(askers_lock_);
  for (;;) {
    const auto [at, added] = modules_.try_emplace(text);
    at->second.used = ++module_uses_;
    if (at->second.module) return at->second.module;
    if (added) break;
    answered_.wait(held);
  }
  held.unlock();
  const wgpu::ShaderModule made = module(gpu_, text);
  held.lock();
  modules_[text].module = made;
  while (modules_.size() > kModules) {
    auto oldest = modules_.end();
    for (auto m = modules_.begin(); m != modules_.end(); ++m)
      if (m->second.module && (oldest == modules_.end() || m->second.used < oldest->second.used)) oldest = m;
    if (oldest == modules_.end()) break;
    modules_.erase(oldest);
  }
  held.unlock();
  answered_.notify_all();
  return made;
}

void Renderer::ask(const std::string& id, std::function<wgpu::Future()> how) {
  if (!gpu_.threads) {
    warming_[id] = how();
    return;
  }
  warming_[id] = {};
  {
    const std::lock_guard held(askers_lock_);
    to_ask_.emplace_back(id, std::move(how));
  }
  asking_.notify_one();
  constexpr size_t kAskers = 2;
  if (askers_.size() >= kAskers) return;
  const gpu::LowPriorityThreads low;
  askers_.emplace_back([this] {
    const gpu::LowPriorityThreads compilers; // Dawn starts its own from here
    std::unique_lock held(askers_lock_);
    for (;;) {
      asking_.wait(held, [&] { return askers_end_ || !to_ask_.empty(); });
      if (askers_end_) return;
      const auto next = std::move(to_ask_.front());
      to_ask_.pop_front();
      held.unlock();
      const wgpu::Future future = next.second();
      held.lock();
      asked_.push_back({next.first, future});
      answered_.notify_all();
    }
  });
}

void Renderer::take_asked() {
  const std::lock_guard held(askers_lock_);
  for (const auto& [id, future] : asked_) warming_[id] = future;
  asked_.clear();
}

wgpu::RenderPipelineDescriptor* Renderer::describe(const Recipe& r, Described& d) {
  const auto& s = r.state;
  const uint32_t kind = s[0] >> 8;
  d.pd.layout = pipeline_layout(kind & 3);
  d.pd.vertex.module = shared_module(r.vertex);
  d.pd.vertex.entryPoint = "vs";
  if (kind & kWorked) {
    for (uint32_t i = 0; i < draw::kWorkedVectors; ++i) d.attributes[i].format = wgpu::VertexFormat::Float32x4, d.attributes[i].offset = i * 16, d.attributes[i].shaderLocation = i;
    d.vertices.arrayStride = draw::kWorkedVectors * 16, d.vertices.stepMode = wgpu::VertexStepMode::Vertex;
    d.vertices.attributeCount = draw::kWorkedVectors, d.vertices.attributes = d.attributes;
    d.pd.vertex.bufferCount = 1, d.pd.vertex.buffers = &d.vertices;
  }
  d.pd.primitive.topology = wgpu::PrimitiveTopology::TriangleList;
  d.pd.primitive.cullMode = static_cast<wgpu::CullMode>(s[0] & 0xFF);
  d.pd.primitive.frontFace = static_cast<wgpu::FrontFace>(s[1]);
  // a shadow map's draws write a buffer, on a target of their own that keeps nothing
  d.target.format = kind & kShadowMap ? wgpu::TextureFormat::R8Unorm : wgpu::TextureFormat::RGBA8Unorm;
  d.target.writeMask = static_cast<wgpu::ColorWriteMask>(s[2]);
  if (s[3]) {
    d.blend.color = {static_cast<wgpu::BlendOperation>(s[4]), static_cast<wgpu::BlendFactor>(s[5]),
                     static_cast<wgpu::BlendFactor>(s[6])};
    d.blend.alpha = {static_cast<wgpu::BlendOperation>(s[7]), static_cast<wgpu::BlendFactor>(s[8]),
                     static_cast<wgpu::BlendFactor>(s[9])};
    d.target.blend = &d.blend;
  }
  d.fs.module = shared_module(r.fragment);
  d.fs.entryPoint = "fs";
  d.fs.targetCount = 1;
  d.fs.targets = &d.target;
  d.pd.fragment = &d.fs;
  if (kind & kShadowMap) return &d.pd;
  d.ds.format = wgpu::TextureFormat::Depth32FloatStencil8;
  d.ds.depthWriteEnabled = s[10] ? wgpu::OptionalBool::True : wgpu::OptionalBool::False;
  d.ds.depthCompare = static_cast<wgpu::CompareFunction>(s[11]);
  if (s[12]) {
    wgpu::StencilFaceState face{};
    face.compare = static_cast<wgpu::CompareFunction>(s[13]);
    face.failOp = static_cast<wgpu::StencilOperation>(s[14]);
    face.depthFailOp = static_cast<wgpu::StencilOperation>(s[15]);
    face.passOp = static_cast<wgpu::StencilOperation>(s[16]);
    d.ds.stencilFront = d.ds.stencilBack = face;
  }
  d.ds.stencilReadMask = s[17];
  d.ds.stencilWriteMask = s[18];
  d.pd.depthStencil = &d.ds;
  return &d.pd;
}

bool general_one(const std::string& id) {
  uint32_t end = 0;
  if (id.size() >= 4) std::memcpy(&end, id.data() + id.size() - 4, 4);
  return end == 1;
}

// Nothing can stand in for it: a general one itself, or the half of one with the procedural texture (Config::key ends
// with that texture's 5 words, then which kind it is)
bool first_needed(const std::string& id) {
  uint32_t end[6] = {};
  if (id.size() < sizeof end) return false;
  std::memcpy(end, id.data() + id.size() - sizeof end, sizeof end);
  return end[5] == 1 || (end[0] && end[5] == 2);
}

// the draw's own fragment stage with its vertices from a buffer: soon made, and nearly as good as the whole
bool soon_made(const std::string& id) {
  uint32_t end = 0;
  if (id.size() >= 4) std::memcpy(&end, id.data() + id.size() - 4, 4);
  return end == 2;
}

bool all_of_it(const std::string& id) {
  uint32_t end = 0;
  if (id.size() >= 4) std::memcpy(&end, id.data() + id.size() - 4, 4);
  return end == 0;
}

// with no other beside it: should this run die too, it is the one
bool Renderer::alone(const Recipe& recipe) const {
  return !suspects_.empty() && suspects_.count(making_file(recipe).filename().string());
}

size_t Renderer::pipeline_threads(bool ahead) {
  // PN_DAWN_THREADS=n: that many, as in the official engine
  static const int asked = [] { const char* n = std::getenv("PN_DAWN_THREADS"); return n ? std::atoi(n) : 0; }();
  if (asked > 0) return static_cast<size_t>(std::min(asked, 16));
  static const size_t cores = std::max(std::thread::hardware_concurrency(), 2u);
  // a driver takes hundreds of megabytes for the largest shaders: no more of them than the device has gigabytes
  static const size_t memory = std::max<size_t>(static_cast<size_t>(device_memory() >> 30), 2);
  return std::min({ahead ? cores - 1 : cores / 2, memory, size_t{6}});
}

// The general shader works out for each pixel what a draw's own was made for: a phone's GPU may take twenty times as long
// over it, and the game crawls until the others are there. The processor waits for the GPU then: it compiles as many at
// once as before the game, instead of the few that keep out of the game's way
bool Renderer::behind() const { return std::chrono::steady_clock::now() - behind_at_ < std::chrono::seconds(2); }

void Renderer::gpu_took(double seconds) {
  waited_ += seconds;
  // a game that reads what the GPU drew waits for it there, before any picture is shown
  seconds += stats_.wait - std::exchange(wait_told_, stats_.wait);
  if (stats_.general + stats_.worked == general_told_) return; // nothing drawn with a stand-in in this picture
  general_told_ = stats_.general + stats_.worked;
  if (seconds >= 0.04) behind_at_ = std::chrono::steady_clock::now();
  very_late_ = seconds >= 0.06 ? very_late_ + 1 : 0;
  in_time_ = seconds < 0.03 ? in_time_ + 1 : 0;
}

// Where that is not enough (three pictures in a row that took the GPU four of the display's turns or more), the console's
// own resolution, a quarter of the pixels at twice it, until nothing is drawn with the general shader any more. Where not even
// that is, only the first of the draws that wait for their own shaders, half as many each time, then more again as the
// GPU has the time: some objects missing for some seconds rather than a game that stands still. PN_KEEP_SCALE=1: neither
// A scene the GPU takes most of the time over, everything compiled: the vertex programs on the processor and the draws
// with their fragment stages alone, against the whole pipelines, before and after, each for some seconds (against
// those before alone, a scene with more draws than the last had won for them). A driver may make far slower code
// of one than of the other, and which is not told by the device's name. The two halves have
// the processor do what the GPU does with less, so they stay only for a clear gain, and only for a while: what is drawn
// changes, and with it what the GPU is late with. Nothing of it is kept for the next runs: one bad moment, or an earlier
// version's vertex stage, had a game that needed none of it pay for it ever after
void Renderer::weigh() {
  static const bool never = std::getenv("PN_NO_WEIGHING") != nullptr;
  if (never || !async_ || weighed_ == Weighed::Done) return;
  const auto now = std::chrono::steady_clock::now();
  const double lasted = std::chrono::duration<double>(now - weighed_at_).count();
  if (!compiling_.empty() || lasted > 30) { // not while something compiles; a pause
    if (weighed_ == Weighed::Halves && weighed_made_ != pipelines_made_) weighed_made_ = pipelines_made_, kept_.clear();
    weighed_at_ = now, weighed_wait_ = stats_.wait, weighed_draws_ = stats_.draws;
    return;
  }
  if (lasted < 4) return;
  const double share = (stats_.wait - weighed_wait_) / lasted;
  const double rate = static_cast<double>(stats_.draws - weighed_draws_) / lasted;
  weighed_at_ = now, weighed_wait_ = stats_.wait, weighed_draws_ = stats_.draws;
  const bool log = std::getenv("PN_LOG_SLOW") != nullptr;
  if (weighed_ == Weighed::Not) {
    static const char* asked = std::getenv("PN_WEIGH"); // from that share of the time on, for tests
    if (share < (asked ? std::atof(asked) : 0.3) || rate < 1) return;
    weighed_rate_ = rate, weighed_ = Weighed::Halves, weighed_made_ = pipelines_made_;
    kept_.clear();
    if (log) std::fprintf(stderr, "[picanative] the GPU waited for %.0f%% of the time, %.0f draws a second: in two halves, to compare\n", share * 100, rate);
    return;
  }
  if (weighed_ == Weighed::Halves) {
    weighed_halves_ = rate, weighed_ = Weighed::Again, kept_.clear();
    return;
  }
  const bool better = weighed_halves_ > std::max(weighed_rate_, rate) * 1.25;
  if (log) std::fprintf(stderr, "[picanative] in two halves %.0f draws a second, whole %.0f before and %.0f after: %s\n", weighed_halves_, weighed_rate_, rate, better ? "halves" : "whole");
  if (better) {
    weighed_ = Weighed::Halves, kept_.clear();
    weighed_kept_ = true;
    weighed_until_ = now + std::chrono::seconds(60);
  } else {
    weighed_ = Weighed::Done, kept_.clear();
  }
}

void Renderer::spare_gpu() {
  if (weighed_kept_ && weighed_ == Weighed::Halves && std::chrono::steady_clock::now() > weighed_until_) weighed_kept_ = false, weighed_ = Weighed::Not, kept_.clear(); // weighed again from here
  if (!weighed_kept_) weigh();
  static const bool never = std::getenv("PN_KEEP_SCALE") != nullptr;
  if (never) return;
  const auto now = std::chrono::steady_clock::now();
  if (scale_drops_) ease(now);
  if (stats_.general != general_seen_) general_seen_ = stats_.general, general_at_ = now;
  const uint32_t drawn = std::exchange(general_drawn_, 0);
  general_peak_ = std::max(drawn, general_peak_ - general_peak_ / 16);
  if (compiling_.empty()) {
    general_most_ = UINT32_MAX;
  } else if (very_late_ >= 3 && scale_ == 1 && general_peak_) {
    general_most_ = std::min(general_most_, general_peak_) / 2, very_late_ = 0;
    if (std::getenv("PN_LOG_SLOW")) std::fprintf(stderr, "[picanative] the first %u draws with the general shader for now\n", general_most_);
  } else if (in_time_ >= 15 && general_most_ != UINT32_MAX) {
    general_most_ += general_most_ / 4 + 1, in_time_ = 0;
  }
  if (!spared_ && scale_ > 1 && very_late_ >= 3 && !compiling_.empty() && now - spared_at_ > std::chrono::seconds(10)) {
    const uint32_t asked = scale_;
    rescale(1);
    spared_ = asked, spared_at_ = now, very_late_ = 0;
    if (std::getenv("PN_LOG_SLOW")) std::fprintf(stderr, "[picanative] the GPU cannot keep up with the general shader: at the console's resolution for now\n");
  } else if (spared_ && (compiling_.empty() || now - general_at_ > std::chrono::milliseconds(1500))) {
    rescale(std::exchange(spared_, 0));
    if (std::getenv("PN_LOG_SLOW"))
      std::fprintf(stderr, "[picanative] back at %u times the console's resolution after %.1f s\n", scale_, std::chrono::duration<double>(now - spared_at_).count());
    spared_at_ = now, very_late_ = 0;
  }
}

// The resolution left to the engine (PN_SCALE_DROPS): a scene whose pictures wait for the GPU a quarter of the time, each
// draw with its own shaders, is drawn at the scale below. The one asked for is tried again after a while; a longer one
// each time it did not last, so that a long heavy scene does not go back and forth
void Renderer::ease(std::chrono::steady_clock::time_point now) {
  constexpr std::chrono::milliseconds kWatched{1500};
  constexpr std::chrono::seconds kFirst{20}, kLongest{160};
  const auto watched = now - watched_since_;
  if (watched < kWatched) return;
  const double share = waited_ / std::chrono::duration<double>(watched).count();
  const bool own = stats_.general == watched_general_;
  watched_since_ = now, waited_ = 0, watched_general_ = stats_.general;
  if (spared_ || watched > 2 * kWatched) return; // (a pause, a loading)
  const bool log = std::getenv("PN_LOG_SLOW") != nullptr;
  if (own && scale_ > 1 && share > 0.25) {
    if (!eased_) ease_for_ = now - eased_at_ < std::chrono::seconds(15) ? std::min(ease_for_ * 2, kLongest) : kFirst, eased_ = scale_;
    eased_at_ = now;
    rescale(scale_ - 1);
    if (log) std::fprintf(stderr, "[picanative] the GPU waited for %.0f%% of the time: at %u times the console's resolution for %lld s\n", share * 100, scale_, static_cast<long long>(ease_for_.count()));
  } else if (eased_ && now - eased_at_ > ease_for_) {
    eased_at_ = now;
    rescale(std::exchange(eased_, 0));
    if (log) std::fprintf(stderr, "[picanative] %u times the console's resolution tried again\n", scale_);
  }
}

// During the game one, and one more for those that nothing can stand in for. Each has a general one drawing in its place,
// and several at once cost more than they give: beside four others one took 4 s for 1 alone, the processor heated, and
// the game went from 47 pictures a second to 25 (Snapdragon 695)
size_t Renderer::pipelines_at_once() const {
  static const bool asked = [] { const char* n = std::getenv("PN_DAWN_THREADS"); return n && std::atoi(n) > 0; }();
  if (ahead_ || asked) return pipeline_threads(ahead_);
  return behind() ? std::max<size_t>(pipeline_threads(true), 2) : 2;
}

// A driver may crash on a shader it cannot compile (Adreno ones on some lighting), or take all the memory. Each
// pipeline has an empty file in the cache's folder while it compiles. Those left there by a run that ended in the middle
// (a crash, or the app closed by force) are suspects: compiled again, one at a time. One left there again is not
// compiled any more on this device while its shaders stay the same, and its draws are the general one's, or none
std::filesystem::path Renderer::making_file(const Recipe& recipe) const {
  if (!async_) return {};
  const std::string all = recipe.id + recipe.vertex + recipe.fragment;
  char name[32];
  std::snprintf(name, sizeof name, "making-%016llx",
                static_cast<unsigned long long>(fnv(reinterpret_cast<const uint8_t*>(all.data()), all.size())));
  return gpu::cache_dir() / name;
}

// the run ends as it should: what still compiles is not to blame for it
void Renderer::ending() {
  gpu_.queue.settle(); // nothing half handed over as the process goes
  write_uses();
  ended_ = true;
  std::error_code ignored;
  for (const auto& making : making_) std::filesystem::remove(making, ignored);
  making_.clear();
}

void Renderer::set_async_pipelines(bool on, bool wait) {
  async_ = on, wait_ = wait;
  if (!on) return;
  read_pace();
  std::error_code error;
  std::filesystem::create_directories(gpu::cache_dir(), error);
  for (const char* earlier : {"pace-aside", "pace", "pace-straight", "halves", "halves-straight"}) std::filesystem::remove(gpu::cache_dir() / earlier, error); // versions'
  for (const auto& entry : std::filesystem::directory_iterator(gpu::cache_dir(), error))
    if (const std::string name = entry.path().filename().string(); name.starts_with("suspect-")) suspects_.insert(name.substr(8));
    else if (name.starts_with("making-")) refused_.insert(name);
  for (auto it = refused_.begin(); it != refused_.end();) {
    if (suspects_.erase(*it)) { ++it; continue; } // for the second time
    suspects_.insert(*it);
    std::filesystem::rename(gpu::cache_dir() / *it, gpu::cache_dir() / ("suspect-" + *it), error);
    it = refused_.erase(it);
  }
  if (!suspects_.empty()) std::fprintf(stderr, "[picanative] %zu pipelines were compiling when an earlier run ended: one at a time\n", suspects_.size());
  if (!refused_.empty())
    std::fprintf(stderr, "[picanative] %zu pipelines that an earlier run did not finish compiling are not tried again\n", refused_.size());
}

// One that its two halves can do the work of: the vertex program on the processor, and its own fragment stage
bool Renderer::can_be_halved(const std::string& id) { return !first_needed(id) && !soon_made(id); }

// Some drivers take 20 s for a vertex program and a fragment stage as one pipeline, and a second for each by itself
// (an Adreno 619). Found out from those compiled, whatever the device: the halves then are what the game draws with. The
// whole ones the disk has already are there in no time, and stay in use. Slow is most of several, and for this run only:
// a phone busy or hot for one compilation had a game drawn in halves ever after, all its vertices made by the processor
void Renderer::learn_pace(const std::string& id, double seconds) {
  constexpr double kRead = 0.1, kSlow = 4; // from the disk; compiled, others beside it or not
  if (wholes_made_.insert(hash_of(id)).second) {
    std::ofstream out(gpu::cache_dir() / "wholes", std::ios::binary | std::ios::app);
    const uint64_t of = hash_of(id);
    out.write(reinterpret_cast<const char*>(&of), 8);
  }
  if (pace_ == Pace::Slow || seconds < kRead) return; // (one easy one says little)
  ++(seconds >= kSlow ? slow_wholes_ : quick_wholes_);
  const Pace was = pace_;
  if (slow_wholes_ >= 3 && slow_wholes_ > quick_wholes_) pace_ = Pace::Slow;
  else if (quick_wholes_ >= slow_wholes_) pace_ = Pace::Fast;
  if (pace_ == was) return;
  if (pace_ == Pace::Fast) std::ofstream(gpu::cache_dir() / "pace-quick") << "fast\n";
  std::fprintf(stderr, "[picanative] a whole pipeline took %.1f s here: %s\n", seconds, pace_ == Pace::Slow ? "drawn with in two halves" : "made whole");
  if (pace_ != Pace::Slow) return;
  std::erase_if(queued_, [&](const Recipe& r) {
    if (r.id.size() < 4 || first_needed(r.id) || soon_made(r.id) || !halved_.count(r.id)) return false;
    compiling_.erase(r.id), ++pipelines_made_;
    return true;
  });
}

void Renderer::read_pace() {
  std::string said;
  std::ifstream(gpu::cache_dir() / "pace-quick") >> said;
  static const char* asked = std::getenv("PN_PACE"); // slow, fast: as if it had been found so
  if (asked && *asked) said = asked;
  pace_ = said == "slow" ? Pace::Slow : said == "fast" ? Pace::Fast : Pace::Unknown;
  std::ifstream in(gpu::cache_dir() / "wholes", std::ios::binary);
  for (uint64_t of; in.read(reinterpret_cast<char*>(&of), 8);) wholes_made_.insert(of);
}

constexpr double kHeavy = 80; // milliseconds: one from the disk takes 10 to 70

// on Dawn's threads; the draws that need it wait for it (pipeline())
void Renderer::start_pipeline(const Recipe& recipe, bool quiet) {
  if (warming_.count(recipe.id)) return;
  const std::filesystem::path making = making_file(recipe);
  if (!making.empty()) {
    if (refused_.count(making.filename().string())) {
      compiling_.erase(recipe.id), ++pipelines_made_;
      pipelines_[recipe.id] = {};
      return;
    }
    if (!ended_) std::ofstream{making}, making_.insert(making);
  }
  const std::string id = recipe.id, source = recipe.vertex + recipe.fragment;
  const bool whole = !recipe.fragment.empty() && !recipe.state.empty() && can_be_halved(id);
  const auto since = std::chrono::steady_clock::now();
  const auto finished = [this, id, source, making, since, quiet, whole, recipe](bool made, wgpu::StringView message) {
    // PN_LOG_SLOW: told as it is, this one among those compiling, for the app to show
    static const bool log = std::getenv("PN_LOG_SLOW") != nullptr;
    const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
    if (log && !quiet) std::fprintf(stderr, "[picanative] pipeline ready after %.0f ms (%zu compiling)\n", took, compiling_.size());
    compiling_.erase(id), ++pipelines_made_, compile_time_ += took / 1000;
    if (whole && made) learn_pace(id, took / 1000);
    if (made && lighten_ && took > kHeavy) heavy_.emplace_back(recipe, took);
    std::error_code ignored;
    if (making_.erase(making)) std::filesystem::remove(making, ignored);
    if (const std::string name = making.filename().string(); suspects_.erase(name)) std::filesystem::remove(gpu::cache_dir() / ("suspect-" + name), ignored);
    if (made) return;
    ++stats_.shader_errors;
    if (errors.size() < 3) errors.push_back(std::string(std::string_view(message)) + "\n--- WGSL ---\n" + source);
  };
  const gpu::LowPriorityThreads low;
  settled_ = false;
  pipeline_layout(recipe.state[0] >> 8 & 3); // made here: the threads only read it
  ask(id, [this, id, finished, recipe] {
    Described d;
    return gpu_.device.CreateRenderPipelineAsync(
        describe(recipe, d), wgpu::CallbackMode::WaitAnyOnly,
        [this, id, finished, recipe](wgpu::CreatePipelineAsyncStatus status, wgpu::RenderPipeline ready, wgpu::StringView message) {
          const bool made = status == wgpu::CreatePipelineAsyncStatus::Success;
          finished(made, message);
          pipelines_[id] = {std::move(ready), tick_};
          if (made) depth_alone(id, recipe, false);
        });
  });
}

// The pipeline of a draw's depth alone (draw::Config::depth_first): its own vertex stage, a fragment stage of nothing, no
// color written. Only for one that writes no more than its color and depth: the second time, the nearest of its
// fragments is left, and the picture is as if drawn once
void Renderer::depth_alone(const std::string& id, const Recipe& recipe, bool now) {
  const auto& s = recipe.state;
  if (recipe.vertex.rfind("// depth first\n", 0) != 0 || s.size() < 19 || (s[0] >> 8 & kShadowMap) || s[3] || !s[10] || s[12]) return;
  const auto compare = static_cast<wgpu::CompareFunction>(s[11]);
  if (compare != wgpu::CompareFunction::LessEqual && compare != wgpu::CompareFunction::GreaterEqual) return;
  if (recipe.fragment.find("discard") != std::string::npos || recipe.fragment.find("frag_depth") != std::string::npos) return;
  Recipe alone{id + " depth", recipe.vertex, "@fragment fn fs() -> @location(0) vec4f { return vec4f(0.0); }\n", s};
  alone.state[2] = static_cast<uint32_t>(wgpu::ColorWriteMask::None);
  if (!now) {
    depth_wanted_.emplace_back(id, std::move(alone));
    return;
  }
  Described d;
  pipelines_[id].depth = gpu_.device.CreateRenderPipeline(describe(alone, d));
}

void Renderer::lighten() {
  static const bool off = std::getenv("PN_KEEP_HEAVY") != nullptr;
  lightening_.clear();
  while (!heavy_.empty()) {
    auto [recipe, first] = std::move(heavy_.front());
    heavy_.pop_front();
    const auto made = pipelines_.find(recipe.id);
    if (off || !lighten_ || made == pipelines_.end() || !made->second.pipeline) continue;
    // Dawn hands out the one it has for the same texts; for the driver, and in the disk's cache, these are still the same
    // (one of the two is enough, and many share a vertex stage: less for that cache to hold)
    recipe.vertex += "\n// again\n";
    lightening_ = recipe.id;
    const gpu::LowPriorityThreads low;
    const auto since = std::chrono::steady_clock::now();
    ask(recipe.id, [this, recipe, first, since] {
      Described d;
      return gpu_.device.CreateRenderPipelineAsync(
          describe(recipe, d), wgpu::CallbackMode::WaitAnyOnly,
          [this, id = recipe.id, first, since](wgpu::CreatePipelineAsyncStatus status, wgpu::RenderPipeline ready, wgpu::StringView) {
            const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
            if (took > first / 2 && took > 200) lighten_ = false;
            static const bool log = std::getenv("PN_LOG_SLOW") != nullptr;
            if (log) std::fprintf(stderr, "[picanative] made again from the disk in %.0f ms (%.0f at first)\n", took, first);
            const auto at = pipelines_.find(id);
            if (status != wgpu::CreatePipelineAsyncStatus::Success || at == pipelines_.end()) return;
            const wgpu::RenderPipeline heavy = std::exchange(at->second.pipeline, std::move(ready));
            for (auto& [shape, k] : kept_) {
              if (k.pipeline.Get() == heavy.Get()) k.pipeline = at->second.pipeline;
              if (k.stand_in.Get() == heavy.Get()) k.stand_in = at->second.pipeline;
            }
            ++stats_.pipelines_lightened, settled_ = false;
          });
    });
    return;
  }
}

void Renderer::pump_pipelines() {
  const bool hurry = !ahead_ && behind();
  gpu::compilers_aside(!ahead_ && !hurry);
  take_asked();
  for (auto it = warming_.begin(); it != warming_.end();)
    if (it->second.id && gpu_.instance.WaitAny(it->second, 0) == wgpu::WaitStatus::Success) it = warming_.erase(it);
    else ++it;
  for (auto& [id, recipe] : std::exchange(depth_wanted_, {})) {
    const std::string name = id + " depth";
    ask(name, [this, id, name, recipe] {
      Described d;
      return gpu_.device.CreateRenderPipelineAsync(
          describe(recipe, d), wgpu::CallbackMode::WaitAnyOnly,
          [this, id](wgpu::CreatePipelineAsyncStatus status, wgpu::RenderPipeline ready, wgpu::StringView) {
            const auto at = pipelines_.find(id);
            if (status != wgpu::CreatePipelineAsyncStatus::Success || at == pipelines_.end() || !at->second.pipeline) return;
            at->second.depth = ready;
            for (auto& [shape, k] : kept_)
              if (k.pipeline.Get() == at->second.pipeline.Get()) k.depth = ready;
          });
    });
  }
  // those that nothing can stand in for first: a general one is many objects on the screen. The suspects last, each with
  // no other beside it; a slow one holds the others back for a time only
  const auto now = std::chrono::steady_clock::now();
  if (warming_.count(alone_) && now - alone_since_ < std::chrono::seconds(5)) return;
  // (several of those soon made at once, whatever else compiles: until they are there a phone's GPU has the general one)
  const auto quick = [](const auto& r) { return soon_made(r.id); };
  const size_t several = std::max(pipelines_at_once(), pipeline_threads(true));
  while (!queued_.empty() && warming_.size() < (std::any_of(queued_.begin(), queued_.end(), quick) ? several : pipelines_at_once())) {
    auto chosen = queued_.end();
    uint32_t most = 0; // draws that wait for it
    bool soon = false;
    for (auto it = queued_.begin(); it != queued_.end(); ++it) {
      if (alone(*it)) continue;
      if (ahead_ || first_needed(it->id)) { chosen = it; break; }
      const auto asked = compiling_.find(it->id);
      const uint32_t draws = asked == compiling_.end() ? 0 : asked->second;
      const bool one = soon_made(it->id);
      if (chosen == queued_.end() || one > soon || (one == soon && draws > most)) chosen = it, most = draws, soon = one;
    }
    const bool suspect = chosen == queued_.end();
    // the others wait for the general ones that compile, and leave a thread for the next one of these
    if (!ahead_ && !hurry && !suspect && !first_needed(chosen->id) && !soon_made(chosen->id) && !warming_.empty() &&
        (warming_.size() + 1 >= pipelines_at_once() ||
         std::any_of(warming_.begin(), warming_.end(), [](const auto& w) { return first_needed(w.first); })))
      return;
    if (suspect) {
      if (!warming_.empty()) return;
      chosen = queued_.begin();
      alone_ = chosen->id, alone_since_ = now;
    }
    Recipe next = std::move(*chosen);
    queued_.erase(chosen);
    if (!read_recipe(next)) { // the file is gone: made when a draw asks
      compiling_.erase(next.id), ++pipelines_made_;
      continue;
    }
    start_pipeline(next);
    if (suspect && !warming_.empty()) return;
  }
  if (!ahead_ && queued_.empty() && warming_.empty()) start_later();
  while (!ahead_ && queued_.empty() && warming_.empty() && !leaner_.empty()) {
    const Recipe r = std::move(leaner_.front());
    leaner_.pop_front();
    if (pipelines_.count(r.id) || compiling_.count(r.id)) continue;
    compiling_.emplace(leaning_ = r.id, 0);
    ++stats_.pipelines_leaner;
    start_pipeline(r, true);
  }
  if (!ahead_ && queued_.empty() && warming_.empty()) lighten();
  tell_left();
}

// PN_LOG_SLOW: how many shaders are still to come, every second until there are none, for the app to show
void Renderer::tell_left() {
  static const bool log = std::getenv("PN_LOG_SLOW") != nullptr;
  if (!log || ahead_) return;
  const auto waited = [&](const auto& these) { // but for the one nobody waits for: made again from the disk, or leaner (the same one, at times)
    return static_cast<size_t>(std::count_if(these.begin(), these.end(), [&](const auto& t) { return t.first != lightening_ && t.first != leaning_ && !t.first.ends_with(" depth"); }));
  };
  const size_t left = std::max(waited(compiling_), waited(warming_)) + later_.size();
  const auto now = std::chrono::steady_clock::now();
  if (left == left_told_ && (left == 0 || now - left_at_ < std::chrono::seconds(1))) return;
  if (left != 0 && now - left_at_ < std::chrono::milliseconds(250)) return;
  left_told_ = left, left_at_ = now;
  std::fprintf(stderr, "[picanative] %zu shaders left\n", left);
}

bool Renderer::wait_pipeline(const std::string& id, uint64_t nanoseconds, const std::string* other) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::nanoseconds(std::min<uint64_t>(nanoseconds, 3'600'000'000'000));
  for (;;) {
    pump_pipelines();
    if (pipelines_.count(id) || (other && pipelines_.count(*other))) return true;
    // this one next, if others keep it waiting
    if (!warming_.count(id))
      for (auto it = queued_.begin(); it != queued_.end(); ++it)
        if (it->id == id) {
          if (it != queued_.begin()) {
            Recipe wanted = std::move(*it);
            queued_.erase(it);
            queued_.push_front(std::move(wanted));
          }
          break;
        }
    const auto now = std::chrono::steady_clock::now();
    if (now >= until || warming_.empty()) return false;
    // any that finishes makes room for the next
    std::vector<wgpu::FutureWaitInfo> futures;
    for (const auto& [name, future] : warming_)
      if (future.id) futures.push_back({future, false});
    auto most = std::chrono::duration_cast<std::chrono::nanoseconds>(until - now);
    if (futures.size() < warming_.size()) { // some still being asked for: whichever comes first, looked at often
      most = std::min<std::chrono::nanoseconds>(most, std::chrono::milliseconds(1));
      if (futures.empty()) {
        std::unique_lock held(askers_lock_);
        if (asked_.empty()) answered_.wait_for(held, most);
        continue;
      }
    }
    gpu_.instance.WaitAny(futures.size(), futures.data(), static_cast<uint64_t>(most.count()));
  }
}

void put_string(std::ofstream& out, const std::string& s) {
  const uint32_t n = static_cast<uint32_t>(s.size());
  out.write(reinterpret_cast<const char*>(&n), 4);
  out.write(s.data(), n);
}

// The disk has nearly all of them, but for a game new here or after a driver's update, when they take minutes. The general
// ones draw everything: those are waited for (kGeneralWait), the others only a while and then made as the game runs
bool Renderer::warmed_enough() {
  constexpr std::chrono::seconds kOwnWait{12}, kGeneralWait{90};
  const auto waited = std::chrono::steady_clock::now() - warm_since_;
  if (waited < kOwnWait) return false;
  const bool general = std::any_of(queued_.begin(), queued_.end(), [](const Recipe& r) { return first_needed(r.id); }) ||
                       std::any_of(warming_.begin(), warming_.end(), [](const auto& w) { return first_needed(w.first); });
  if (general && waited < kGeneralWait) return false;
  // to the ones made one at a time when nothing else is, ahead of those already there
  for (auto r = queued_.rbegin(); r != queued_.rend(); ++r) compiling_.erase(r->id), ++pipelines_made_, later_.push_front(std::move(*r));
  if (std::getenv("PN_LOG_SLOW"))
    std::fprintf(stderr, "[picanative] %zu pipelines left for while the game runs, %zu under way\n", queued_.size(), warming_.size());
  queued_.clear();
  return true;
}

size_t Renderer::warm_some(size_t count) {
  static const bool only_kept = std::getenv("CTRN_WARM_ONLY") != nullptr;
  ahead_ = true;
  if (warm_since_ == decltype(warm_since_){}) warm_since_ = std::chrono::steady_clock::now();
  for (size_t made = 0; made < count && !(queued_.empty() && warming_.empty()); ++made) {
    if (!only_kept && !wait_ && warmed_enough()) break;
    const std::string id = queued_.empty() ? warming_.begin()->first : queued_.front().id;
    wait_pipeline(id, UINT64_MAX);
    ++stats_.pipelines_warmed;
    if (only_kept) { // on the disk now, nothing draws with it: gone once the GPU has some work done
      pipelines_.clear();
      const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
      const wgpu::CommandBuffer nothing = encoder.Finish();
      gpu_.queue.Submit(1, &nothing);
      gpu_.queue.alone([&] { gpu_.device.Tick(); });
    }
  }
  ahead_ = false;
  if (queued_.empty() && warming_.empty()) give_back(true); // before the game starts
  return queued_.size();
}

// a blending that puts the source in place of what was there is no blending: one pipeline for both, and the GPU reads less
void Renderer::plain_blend(std::vector<uint32_t>& s) {
  const uint32_t replaces[7] = {1, static_cast<uint32_t>(wgpu::BlendOperation::Add), static_cast<uint32_t>(wgpu::BlendFactor::One),
                                static_cast<uint32_t>(wgpu::BlendFactor::Zero), static_cast<uint32_t>(wgpu::BlendOperation::Add),
                                static_cast<uint32_t>(wgpu::BlendFactor::One), static_cast<uint32_t>(wgpu::BlendFactor::Zero)};
  if (std::equal(replaces, replaces + 7, s.begin() + 3)) std::fill(s.begin() + 3, s.begin() + 10, 0);
}

// the fixed functions of a draw's pipeline, as describe() reads them
std::vector<uint32_t> Renderer::state_words(const draw::Config& c) {
  std::vector<uint32_t> s(19, 0);
  // the PICA's culling, seen with y pointing up: 1 drops counter-clockwise, 2 clockwise
  wgpu::CullMode cull = wgpu::CullMode::None;
  if (c.cull == 1) cull = c.upside_down ? wgpu::CullMode::Back : wgpu::CullMode::Front;
  else if (c.cull == 2) cull = c.upside_down ? wgpu::CullMode::Front : wgpu::CullMode::Back;
  s[0] = static_cast<uint32_t>(cull), s[1] = static_cast<uint32_t>(wgpu::FrontFace::CCW);
  s[0] |= ((c.layered() ? kLayered : 0u) | (c.shadow_map ? kShadowMap : 0u) | (c.worked ? kWorked : 0u)) << 8; // the layout it takes (describe)
  wgpu::ColorWriteMask mask = wgpu::ColorWriteMask::None;
  if (c.color_mask & 1) mask |= wgpu::ColorWriteMask::Red;
  if (c.color_mask & 2) mask |= wgpu::ColorWriteMask::Green;
  if (c.color_mask & 4) mask |= wgpu::ColorWriteMask::Blue;
  if (c.color_mask & 8) mask |= wgpu::ColorWriteMask::Alpha;
  if (c.logic_mode == 7 || c.shadow_map) mask = wgpu::ColorWriteMask::None; // no-op: the buffer keeps its color
  s[2] = static_cast<uint32_t>(mask);
  wgpu::BlendState blend{};
  if (c.logic_mode == 0) {
    blend.color = {blend_op(c.blend), blend_factor(c.blend >> 16), blend_factor(c.blend >> 20)};
    blend.alpha = {blend_op(c.blend >> 8), blend_factor(c.blend >> 24), blend_factor(c.blend >> 28)};
    // min and max take no factors
    if (blend.color.operation == wgpu::BlendOperation::Min || blend.color.operation == wgpu::BlendOperation::Max)
      blend.color.srcFactor = blend.color.dstFactor = wgpu::BlendFactor::One;
    if (blend.alpha.operation == wgpu::BlendOperation::Min || blend.alpha.operation == wgpu::BlendOperation::Max)
      blend.alpha.srcFactor = blend.alpha.dstFactor = wgpu::BlendFactor::One;
    s[3] = 1;
    s[4] = static_cast<uint32_t>(blend.color.operation), s[5] = static_cast<uint32_t>(blend.color.srcFactor);
    s[6] = static_cast<uint32_t>(blend.color.dstFactor), s[7] = static_cast<uint32_t>(blend.alpha.operation);
    s[8] = static_cast<uint32_t>(blend.alpha.srcFactor), s[9] = static_cast<uint32_t>(blend.alpha.dstFactor);
  }
  if (c.logic_mode == 8) { // the buffer's color inverted: white times one minus it
    s[3] = 1, s[4] = s[7] = static_cast<uint32_t>(wgpu::BlendOperation::Add);
    s[5] = s[8] = static_cast<uint32_t>(wgpu::BlendFactor::OneMinusDst), s[6] = s[9] = static_cast<uint32_t>(wgpu::BlendFactor::Zero);
  }
  s[10] = c.depth_write ? 1 : 0;
  s[11] = static_cast<uint32_t>(c.depth_test ? compare(c.depth_test - 1) : wgpu::CompareFunction::Always);
  if (c.stencil) {
    s[12] = 1;
    s[13] = static_cast<uint32_t>(compare(c.stencil_test & 7));
    s[14] = static_cast<uint32_t>(stencil_op(c.stencil_op));
    s[15] = static_cast<uint32_t>(stencil_op(c.stencil_op >> 4));
    s[16] = static_cast<uint32_t>(stencil_op(c.stencil_op >> 8));
    s[17] = c.stencil_test >> 24 & 0xFF;
    s[18] = c.stencil_test >> 8 & 0xFF;
  }
  if (c.general) plain_blend(s);
  return s;
}

std::string Renderer::id_of(const draw::Config& c) {
  const std::vector<uint32_t> key = c.general ? c.general_key(state_words(c)) : c.key();
  return std::string(reinterpret_cast<const char*>(key.data()), key.size() * 4);
}

constexpr uint64_t kLongestWait = 5000; // milliseconds a draw holds the game for its pipeline, when asked to wait

// the draw's vertex program, for the processor to run
const vertex_batch::Program* Renderer::program_for(uint64_t program, const pica::ShaderUnit& vs) {
  std::shared_ptr<const vertex_batch::Program>& known = programs_[program];
  if (!known) known = vertex_batch::decode(vs);
  return known.get();
}

const vertex_batch::Straight& Renderer::written(const draw::Config& c, const pica::ShaderUnit& vs) {
  const auto [at, added] = written_.try_emplace({c.program, c.booleans, std::to_array(c.integers), c.outputs()});
  if (!added) return at->second;
  Timed translating{stats_.translating};
  vertex_batch::Decided decided;
  decided.booleans = c.booleans, std::memcpy(decided.integers, c.integers, sizeof decided.integers);
  vertex_batch::Straight& made = at->second = vertex_batch::straight(*program_for(c.program, vs), decided, c.outputs());
  // One set that leaves the text as it is without it (what it decides is not among these outputs) is not named: the same
  // pipeline was made once for each value, one in eight of a game's
  made.booleans = c.booleans;
  for (uint32_t left = c.booleans; made.there && left; left &= left - 1) {
    decided.booleans = made.booleans & ~(left & -left);
    const vertex_batch::Straight without = vertex_batch::straight(*program_for(c.program, vs), decided, c.outputs());
    if (without.there && without.text == made.text && without.inputs == made.inputs && without.leaner == made.leaner) made.booleans = decided.booleans;
  }
  return made;
}

// PN_NO_STRAIGHT=1: the whole of the vertex program in every pipeline, as before
void Renderer::go_straight(draw::Config& c, const pica::ShaderUnit& vs) {
  static const bool never = std::getenv("PN_NO_STRAIGHT") != nullptr;
  if (never) return;
  const vertex_batch::Decided decided = vertex_batch::decides(*program_for(c.program, vs), vs);
  c.booleans = decided.booleans, std::memcpy(c.integers, decided.integers, sizeof c.integers);
  const vertex_batch::Straight& s = written(c, vs);
  c.straight = s.there, c.leaner = s.leaner;
  if (s.there) c.booleans = s.booleans, c.forget_inputs(s.inputs);
  else c.booleans = 0, std::fill(std::begin(c.integers), std::end(c.integers), 0u);
}

// a whole pipeline under way that will tell how long they take here
bool Renderer::probing() const {
  return std::any_of(compiling_.begin(), compiling_.end(), [&](const auto& c) { return halved_.count(c.first) != 0; });
}

// the draw's own pipeline; until it is there its own fragment stage, or the general one (its state then goes in the
// uniforms), with the vertices made before the pass by `program`, on the processor
wgpu::RenderPipeline Renderer::pipeline_for(const draw::Config& c, const pica::ShaderUnit& vs, draw::DrawUniforms& uniforms, const vertex_batch::Program*& program) {
  // PN_GENERIC_ONLY=1: the general one only, for a driver that cannot compile the others; PN_NO_GENERIC=1: never;
  // PN_WORKED_ONLY=1: its own fragment stage, never the whole
  static const auto set = [](const char* name) { const char* v = std::getenv(name); return v && *v && *v != '0'; };
  static const bool only = set("PN_GENERIC_ONLY"), never = set("PN_NO_GENERIC"), always = set("PN_WORKED_ONLY");
  const bool general_can = c.can_be_general();
  if (never || (only && !general_can) || (!only && !always && !async_)) return pipeline(c, vs, wait_ ? kLongestWait : 20);
  if (c.plain_textures && !only)
    if (const wgpu::RenderPipeline p = leaner(c, vs, uniforms, program)) return p;
  const std::string own_id = only ? std::string() : id_of(c);
  const auto found = only ? pipelines_.end() : pipelines_.find(own_id);
  if (found != pipelines_.end() && found->second.pipeline) {
    if (weighed_ != Weighed::Halves) return use(own_id, found->second);
    // the halves drawn with though the whole is there (weigh)
    const draw::Config half = c.as_worked();
    const std::string half_id = id_of(half);
    if (const auto at = pipelines_.find(half_id); at == pipelines_.end()) pipeline(half, vs, 0);
    else if (at->second.pipeline) {
      program = program_for(c.program, vs), ++stats_.worked;
      draw::fill_general(c, uniforms);
      return use(half_id, at->second);
    }
    return use(own_id, found->second);
  }
  // two halves where the whole takes long to compile; until that is known, one whole at a time tells. With all of the vertex
  // program in it, it does anywhere
  const bool halves = always || (async_ && !only && !compiling_.count(own_id) &&
                                 (pace_ == Pace::Slow || !c.straight ? !wholes_made_.count(hash_of(own_id)) : pace_ == Pace::Unknown && probing()));
  if (!only && !halves && found == pipelines_.end() && wait_)
    if (const wgpu::RenderPipeline own = pipeline(c, vs, kLongestWait)) return own;

  const draw::Config g = general_can ? c.as_general() : draw::Config{}, w = c.as_worked();
  const std::string general_id = general_can ? id_of(g) : std::string(), worked_id = only ? std::string() : id_of(w);
  const auto there = [&](const std::string& id) -> wgpu::RenderPipeline {
    const auto at = pipelines_.find(id);
    return at != pipelines_.end() && at->second.pipeline ? use(id, at->second) : nullptr;
  };
  // the best there is, asking for nothing
  const auto stand_in = [&]() -> wgpu::RenderPipeline {
    if (const wgpu::RenderPipeline p = worked_id.empty() ? nullptr : there(worked_id)) {
      program = program_for(c.program, vs), ++stats_.worked;
      draw::fill_general(c, uniforms);
      return p;
    }
    if (const wgpu::RenderPipeline p = general_can ? there(general_id) : nullptr) {
      program = program_for(c.program, vs);
      ++stats_.general;
      draw::fill_general(c, uniforms);
      return p;
    }
    return nullptr;
  };
  const auto under_way = only ? compiling_.end() : compiling_.find(own_id);
  const bool started = under_way != compiling_.end();
  if (started) {
    ++under_way->second;
    if (const auto half = compiling_.find(worked_id); half != compiling_.end()) ++half->second;
    ++stats_.waiting;
    if (const wgpu::RenderPipeline p = stand_in()) return p;
  }
  // asked for in the order they serve: the general one, which is many draws', then its own
  if (general_can && !pipelines_.count(general_id)) pipeline(g, vs, 0);
  if (!only && found == pipelines_.end()) {
    // the half first, but where the whole is there about as soon: then only if the disk has it
    const bool half = halves || pace_ != Pace::Fast || !general_can || recipes_known_.count(worked_id) != 0;
    if (half && !pipelines_.count(worked_id)) pipeline(w, vs, 0);
    if (!halves) halved_.insert(own_id);
    if (!halves)
      if (const wgpu::RenderPipeline own = pipeline(c, vs, 0)) return own;
    // a short halt rather than an object missing, or drawn with the general one for a picture or two (a third of the
    // time at most, whatever the number of draws: a new scene has a hundred, and the game would stop)
    const bool general = general_can && there(general_id) != nullptr;
    const auto now = std::chrono::steady_clock::now();
    patience_ = std::min(50.0, patience_ + 0.33 * std::chrono::duration<double, std::milli>(now - patience_at_).count());
    patience_at_ = now;
    if (const double most = std::min(patience_, general ? 5.0 : 50.0); (!general || !started) && most >= 1.0) {
      wait_pipeline(half ? worked_id : own_id, static_cast<uint64_t>(most * 1e6), general || !general_can ? nullptr : &general_id);
      patience_at_ = std::chrono::steady_clock::now();
      patience_ -= std::chrono::duration<double, std::milli>(patience_at_ - now).count();
    }
    if (const wgpu::RenderPipeline own = there(own_id)) return own;
  }
  if (const wgpu::RenderPipeline p = stand_in()) return p;
  if (only && pipeline(g, vs, 50))
    if (const wgpu::RenderPipeline p = stand_in()) return p;
  // the general one failed, or ended an earlier run: the draw's own, whatever comes of it
  return !only && general_can && pipelines_.count(general_id) ? pipeline(c, vs, 0) : nullptr;
}

const std::string& Renderer::translated(uint64_t program, const pica::ShaderUnit& unit) {
  const auto known = translations_.find(program);
  if (known != translations_.end()) return known->second;
  Timed translating{stats_.translating};
  ++stats_.programs_translated;
  if (stats_.programs_ahead)
    std::fprintf(stderr, "[picanative] vertex program %016llx (entry %u) not translated ahead: translating it\n",
                 static_cast<unsigned long long>(program), unit.entry_point);
  return translations_.emplace(program, shadergen::vertex_function(unit, "vsu")).first->second;
}

uint32_t Renderer::inputs_of(uint64_t program, const pica::ShaderUnit& unit) {
  const auto [at, added] = inputs_.try_emplace(program, 0);
  if (!added) return at->second;
  const std::string& text = translated(program, unit);
  for (size_t i = text.find("v["); i != std::string::npos; i = text.find("v[", i + 2)) {
    char* end = nullptr;
    const unsigned long n = std::strtoul(text.c_str() + i + 2, &end, 10);
    if (end != text.c_str() + i + 2 && *end == ']' && n < 16) at->second |= 1u << n;
  }
  return at->second;
}

// kept for the next runs (warm_pipelines), once
void Renderer::keep_recipe(const Recipe& recipe) {
  if (draw::lighting_variant != 0) return; // a test's
  if (recipes_path_.empty() || !recipes_known_.insert(recipe.id).second) return;
  std::ofstream out(recipes_path_, std::ios::binary | std::ios::app);
  put_string(out, recipe.id), put_string(out, recipe.vertex), put_string(out, recipe.fragment);
  const uint32_t n = static_cast<uint32_t>(recipe.state.size());
  out.write(reinterpret_cast<const char*>(&n), 4);
  out.write(reinterpret_cast<const char*>(recipe.state.data()), n * 4);
}

Renderer::Recipe Renderer::recipe_of(const draw::Config& c, const pica::ShaderUnit& vs) {
  const vertex_batch::Straight* straight = c.straight ? &written(c, vs) : nullptr;
  return {id_of(c), straight ? draw::vertex_wgsl(c, straight->text, straight->inputs) : draw::vertex_wgsl(c, c.worked ? std::string() : translated(c.program, vs)),
          draw::fragment_wgsl(c), state_words(c)};
}

wgpu::RenderPipeline Renderer::leaner(const draw::Config& c, const pica::ShaderUnit& vs, draw::DrawUniforms& uniforms, const vertex_batch::Program*& program) {
  const auto there = [&](const draw::Config& of) {
    const auto at = pipelines_.find(id_of(of));
    return at != pipelines_.end() && at->second.pipeline;
  };
  if (there(c)) return nullptr;
  draw::Config full = c;
  full.plain_textures = 0;
  const bool whole = there(full);
  const draw::Config lean = whole ? c : c.as_worked(), now = whole ? full : full.as_worked();
  if (!whole && there(lean)) return nullptr;
  if (!whole && !there(now)) // one on its way serves as soon
    return compiling_.count(id_of(full)) || compiling_.count(id_of(now)) ? pipeline_for(full, vs, uniforms, program) : nullptr;
  if (const std::string id = id_of(lean); !compiling_.count(id) && !pipelines_.count(id) && replaces_.try_emplace(id, id_of(now)).second) {
    if (whole && pace_ != Pace::Slow) halved_.insert(id);
    leaner_.push_back(recipe_of(lean, vs));
    keep_recipe(leaner_.back());
    needed(id);
  }
  return pipeline_for(full, vs, uniforms, program);
}

// milliseconds: how long to wait for one that is compiling
wgpu::RenderPipeline Renderer::pipeline(const draw::Config& c, const pica::ShaderUnit& vs, uint64_t milliseconds) {
  const std::string id = id_of(c);
  auto found = pipelines_.find(id);
  if (found != pipelines_.end()) return use(id, found->second);
  if (given_up_.count(id)) milliseconds = 0; // waited for once, as long as it is worth
  if (compiling_.count(id)) {
    if (wait_pipeline(id, async_ ? milliseconds * 1'000'000 : UINT64_MAX)) return use(id, pipelines_[id]);
    if (milliseconds >= kLongestWait) given_up_.insert(id);
    ++stats_.waiting;
    return nullptr;
  }
  ++stats_.pipelines;
  Timed timed{stats_.pipelines_time};
  const auto program = translations_.find(c.program);
  // PN_CHECK_SHADERS=1: each program translated ahead against its translation now, and against the
  // translation of the whole unit (what the engine translated before it kept only what is reachable)
  static const bool check = std::getenv("PN_CHECK_SHADERS") != nullptr;
  if (check && program != translations_.end() && checked_.insert(c.program).second) {
    const std::string now = shadergen::vertex_function(vs, "vsu"), whole = shadergen::vertex_function(vs, "vsu", true);
    std::fprintf(stderr, "[picanative] check %016llx: ahead %s now, %s the whole unit\n",
                 static_cast<unsigned long long>(c.program), program->second == now ? "==" : "!=",
                 program->second == whole ? "==" : "!=");
    if (program->second != whole) // both, in the current folder
      for (const auto& [name, text] : {std::pair{"ahead", program->second}, std::pair{"whole", whole}})
        std::ofstream(std::to_string(c.program) + "-" + name + ".wgsl") << text;
  }
  const Recipe recipe = recipe_of(c, vs);
  const std::string source = recipe.vertex + recipe.fragment; // for error reports
  wgpu::RenderPipeline result;
  const std::string error = gpu::checked(gpu_, [&] {
    keep_recipe(recipe);
    if (!async_) {
      Described d;
      result = gpu_.device.CreateRenderPipeline(describe(recipe, d));
      return;
    }
    // compiled on Dawn's threads: the draws that need it wait (are skipped)
    // until it is ready, and the game goes on meanwhile
    compiling_.emplace(id, 0);
    queued_.push_front(recipe);
    needed(id);
  });
  if (async_ && error.empty()) {
    // one the disk cache holds is ready in a few milliseconds (about 8 measured): waiting that long spares its draws
    if (wait_pipeline(id, milliseconds * 1'000'000)) return use(id, pipelines_[id]);
    if (milliseconds >= kLongestWait) given_up_.insert(id);
    ++stats_.waiting;
    return nullptr;
  }
  if (!error.empty()) {
    ++stats_.shader_errors;
    if (errors.size() < 3) errors.push_back(error + "\n--- WGSL ---\n" + source);
    result = nullptr;
  }
  pipelines_[id] = {result};
  if (result) depth_alone(id, recipe, true);
  return use(id, pipelines_[id]);
}


// The geometry shader runs on the CPU, and the vertex shader before it: its input is whole primitives and its output has
// no fixed size, for which WebGPU has no stage; a compute pass for each such draw (they are small: particles, outlines)
// would cost a phone more than the work itself. The triangles are then drawn as vertices sent in immediate mode, by a
// program that hands its inputs on: everything past the shaders is as for any draw
static const pica::ShaderUnit& hand_on() {
  static const pica::ShaderUnit unit = [] {
    pica::ShaderUnit u;
    for (uint32_t i = 0; i < geometry::kOutputs; ++i) u.program[i] = 0x13u << 26 | i << 21 | i << 12; // mov o[i], v[i]
    u.program[geometry::kOutputs] = 0x22u << 26;                                                     // end
    u.descriptors[0] = 0x1Bu << 5 | 0xF;                                                             // .xyzw to all
    return u;
  }();
  return unit;
}

void Renderer::record_geometry(const pica::State& state, bool indexed, const std::vector<pica::CommandProcessor::Vertex>* immediate) {
  std::vector<pica::CommandProcessor::Vertex> made;
  {
    Timed timed{stats_.record};
    // what the shader leaves in its unit (its inputs among the uniforms, b15) is there for the next draw
    geometry::run(state, processor_.state().gs, geometry_, memory_, indexed, immediate, made);
    const pica::ShaderUnit& unit = hand_on();
    if (const uint64_t program = shadergen::program_key(unit); !translations_.count(program))
      translations_.emplace(program, shadergen::vertex_function(unit, "vsu"));
  }
  if (made.empty()) ++stats_.draws, ++stats_.skipped;
  else record(state, false, &made, true);
}

// a program's booleans and integers, which its pipeline is made for (go_straight)
static uint64_t decided_hash(const pica::ShaderUnit& vs) {
  uint64_t words[2];
  std::memcpy(words, vs.int_uniforms.data(), sizeof words);
  const uint64_t h = (words[0] ^ words[1] * 0xC2B2AE3D27D4EB4Full ^ vs.bool_uniforms) * 0x9E3779B97F4A7C15ull;
  return h ^ h >> 29;
}

// Whether all of a draw is outside of the picture: the box its model is in, where the vertex program puts that
// (vertex_place.hpp), is all on the far side of one of the edges. A game may leave that to the console's GPU, which had
// little to lose; and one that draws its picture in two halves (Luigi's Mansion 2) names every model for both
template <typename Arrays> bool Renderer::outside(Kept& kept, const pica::ShaderUnit& vs, const Arrays& arrays) {
  static const bool never = std::getenv("PN_KEEP_OUTSIDE") != nullptr;
  seen_shapes_.round = round_, std::fill(std::begin(seen_shapes_.known), std::end(seen_shapes_.known), false);
  placed_.there = false;
  if (never) return false;
  if (!kept.placed) {
    kept.placed = true;
    uint32_t with = 0;
    for (const vertex::Loader& loader : kept.layout.loaders)
      for (const vertex::Field& f : loader.fields) with |= 1u << f.input;
    const vertex_batch::Program& program = *program_for(kept.config.program, vs);
    int outputs[4];
    kept.config.position(outputs);
    kept.placing = vertex_batch::placing(program, vertex_batch::decides(program, vs), with, outputs);
  }
  if (!kept.placing) return false;
  std::optional<Shape::Box> model; // (a copy: they move as others are made)
  uint32_t input = 16;
  float values[vertex::kInputRegisters][4]; // those that are the same for every vertex
  std::memcpy(values, kept.layout.defaults.data(), sizeof values);
  for (size_t l = 0; l < kept.layout.loaders.size(); ++l)
    for (const vertex::Field& f : kept.layout.loaders[l].fields) {
      if (!(vertex_batch::inputs_of(*kept.placing) >> f.input & 1)) continue;
      const Vertices of = arrays(l);
      const uint32_t at = shape_at(of);
      if (l < std::size(seen_shapes_.at)) seen_shapes_.at[l] = at, seen_shapes_.known[l] = true;
      if (at == UINT32_MAX) return false;
      const Shape::Box* const box = box_of(of, f.offset, f.type, f.count);
      if (!box) return false;
      if (std::memcmp(box->low, box->high, sizeof box->low) == 0) std::memcpy(values[f.input], box->low, sizeof box->low);
      else if (model) return false;
      else model = *box, input = f.input, placed_.of = of, placed_.field = f;
    }
  if (!model) return false;
  float largest[4];
  for (int k = 0; k < 4; ++k) largest[k] = std::max(std::fabs(model->low[k]), std::fabs(model->high[k]));
  auto& at = placed_.at;
  if (!vertex_batch::place(*kept.placing, reinterpret_cast<const float(*)[4]>(vs.float_uniforms.data()), values, input, largest, at)) return false;
  placed_.there = true;
  // of `part` and so much of w, the most (or the least) that any place in the box comes to
  const auto beyond = [&](const vertex_batch::Placed& part, float w, bool most) {
    float sum = part.plus + w * at[3].plus;
    for (int k = 0; k < 4; ++k) {
      const float t = part.times[k] + w * at[3].times[k];
      sum += t * ((t > 0) == most ? model->high[k] : model->low[k]);
    }
    const float unsure = (part.size + at[3].size) * 1e-5f; // the GPU's sums are rounded otherwise
    return most ? sum < -unsure : sum > unsure;
  };
  return beyond(at[0], 1, true) || beyond(at[0], -1, false) || beyond(at[1], 1, true) || beyond(at[1], -1, false) ||
         beyond(at[2], 1, true) || beyond(at[2], 0, false);
}

void Renderer::record(const pica::State& state, bool indexed, const std::vector<pica::CommandProcessor::Vertex>* immediate, bool handed_on) {
  fitting_ = false;
  if (!handed_on && (state.regs[0x229] & 3) == 2) return record_geometry(state, indexed, immediate);
  const pica::ShaderUnit& vs = handed_on ? hand_on() : state.vs;
  ++stats_.draws;
  Timed timed{stats_.record};
  // the lookup tables' buffer could not take one more set: the draws so far sent with it, then it starts over
  // (checked here, before this draw puts anything in the submit: Koopa Cape added more sets in one submit than
  // the buffer holds, the write overflowed and the GPU device was lost)
  if (luts_held() + 2 * (24 * 256 + 3 * 128 + 5 * 256 + 3) > kLutCapacity) {
    if (!pending_.empty()) flush(false);
    restart_luts();
  }
  const auto& r = state.regs;
  // the color and depth buffers the draw renders into
  const uint32_t dims = r[0x11E], width = dims & 0x7FF, height = (dims >> 12 & 0x3FF) + 1;
  const uint32_t color_address = (r[0x11D] & 0x0FFFFFFF) << 3, depth_address = (r[0x11C] & 0x0FFFFFFF) << 3;
  const uint32_t depth_format = r[0x116] & 3;
  // what the fragments are for (0x100): a color, 1 gas, 3 a shadow map, whose buffer has 32-bit words
  // shortcut: gas is not drawn, its density would only be read by the shading left out in draw::configure
  const uint32_t operation = r[0x100] & 3;
  const bool shadow_map = operation == 3;
  const auto color_format = color_buffer_format(r[0x117] >> 16 & 7);
  if (width == 0 || color_address == 0 || (depth_format == 1 && !shadow_map) || operation == 1 || // depth 1: no such format
      (shadow_map && color_format != ColorFormat::RGBA8)) {
    ++stats_.skipped;
    return;
  }
  // immediate vertices: one array of their attributes as floats, each attribute
  // to the input the shader's permutation names, the others zero (as the reference)
  const uint32_t attributes = handed_on ? geometry::kOutputs : (r[0x242] & 0xF) + 1;
  vertex::Layout made;
  if (immediate) {
    vertex::Loader loader{0, 0, attributes * 16, attributes * 16, {}};
    const uint64_t map = handed_on ? 0xFEDCBA9876543210ull : r[pica::kRegVsBlock + 0x0B] | uint64_t{r[pica::kRegVsBlock + 0x0C]} << 32;
    for (uint32_t id = 0; id < attributes; ++id)
      loader.fields.push_back({id * 16, vertex::Float, 4, static_cast<uint32_t>(map >> (id * 4) & 0xF)});
    made.loaders.push_back(std::move(loader));
    for (auto& input : made.defaults) input = {0, 0, 0, 0};
  }
  program_keys_.find(state.vs);
  Kept* kept = nullptr;
  bool alike = false;
  if (!immediate) {
    if (kept_.size() >= kKept) kept_.clear();
    const auto [at, added] = kept_.try_emplace(processor_.shape ^ state.vs.key * 0x9E3779B97F4A7C15ull ^ decided_hash(state.vs));
    kept = &at->second, alike = !added;
    if (alike) {
      ++stats_.draws_alike;
      kept->layout.base = (r[0x200] & 0x0FFFFFFF) << 3;
      for (vertex::Loader& loader : kept->layout.loaders) loader.offset = r[0x203 + loader.index * 3] & 0x0FFFFFFF;
      for (uint32_t input = 0; input < vertex::kInputRegisters; ++input)
        if (const int id = kept->layout.fixed[input]; id >= 0) kept->layout.defaults[input] = state.fixed_attributes[static_cast<size_t>(id)];
    } else {
      kept->layout = vertex::decode(state);
      kept->config = draw::configure(state, kept->layout);
      kept->config.forget_inputs(inputs_of(kept->config.program, vs));
      go_straight(kept->config, vs);
    }
  }
  const vertex::Layout& layout = kept ? kept->layout : made;
  draw::Config fitted;
  if (!kept) fitted = draw::configure(state, layout);
  draw::Config& config = kept ? kept->config : fitted;
  if (handed_on) {
    config.program = shadergen::program_key(vs), config.entry = vs.entry_point;
    config.output_mask = (1u << geometry::kOutputs) - 1, config.topology = 0;
  }
  if (!kept) {
    config.forget_inputs(inputs_of(config.program, vs));
    go_straight(config, vs);
  }
  config.aligned = 0;
  const uint32_t count = immediate ? static_cast<uint32_t>(immediate->size()) : r[0x228];
  uint32_t corners = 0;
  if (config.topology == 1 || config.topology == 2) corners = count >= 3 ? (count - 2) * 3 : 0;
  else corners = count / 3 * 3;
  // the viewport, applied in clip space, and the scissor it gives
  const float vx = static_cast<float>(static_cast<int32_t>((r[0x068] & 0x3FF) << 22) >> 22);
  const float vy = static_cast<float>(static_cast<int32_t>((r[0x068] >> 16 & 0x3FF) << 22) >> 22);
  const float vw = f24(r[0x041]) * 2.0f, vh = f24(r[0x043]) * 2.0f;
  int left = std::max(static_cast<int>(std::lround(vx)), 0);
  int right = std::min(static_cast<int>(std::lround(vx + vw)), static_cast<int>(width));
  int bottom = std::max(static_cast<int>(std::lround(vy)), 0);
  int top = std::min(static_cast<int>(std::lround(vy + vh)), static_cast<int>(height));
  // the game's own scissor: 3 draws inside it, 1 outside, both corners being in it
  const uint32_t scissor = r[0x065] & 3;
  const int box[4] = {static_cast<int>(r[0x066] & 0x3FF), static_cast<int>(r[0x067] & 0x3FF) + 1,
                      static_cast<int>(r[0x066] >> 16 & 0x3FF), static_cast<int>(r[0x067] >> 16 & 0x3FF) + 1};
  if (scissor == 3) left = std::max(left, box[0]), right = std::min(right, box[1]), bottom = std::max(bottom, box[2]), top = std::min(top, box[3]);
  if (corners == 0 || !(vw > 0) || !(vh > 0) || left >= right || bottom >= top) {
    ++stats_.skipped;
    return;
  }

  PendingDraw d{};
  static const bool draw_clock = std::getenv("PN_DRAW_CLOCK") != nullptr;
  if (draw_clock) {
    uint32_t units = 0;
    for (int u = 0; u < 3; ++u) units += (state.regs[0x080] >> u & 1);
    d.look = (config.lighting ? config.light_count : 0) | (config.blend ? 0x10 : 0) | (config.alpha_test ? 0x20 : 0) | (config.fog ? 0x40 : 0) |
             (config.depth_write ? 0x80 : 0) | (config.depth_test ? 0x100 : 0) | units << 12;
    d.shader = static_cast<uint32_t>(std::hash<std::string>{}(id_of(config)));
  }
  const auto within = [&](int from, int to, int low, int high) {
    d.scissor[0] = from * scale_;
    d.scissor[1] = (config.upside_down ? low : height - high) * scale_;
    d.scissor[2] = (to - from) * scale_;
    d.scissor[3] = (high - low) * scale_;
  };
  within(left, right, bottom, top);
  d.vertex_count = corners;
  d.stencil_reference = r[0x105] >> 16 & 0xFF;
  unpack(r[0x103], d.blend_constant);

  draw::DrawUniforms du{};
  if (const uint32_t source = r[0x101] >> 16 & 0xF, destination = r[0x101] >> 20 & 0xF; (r[0x100] >> 8 & 1)) {
    if (config.premultiplied)
      for (int k = 0; k < 3; ++k) {
        const float factor = d.blend_constant[source < 12 ? k : 3];
        du.blend_source[k] = source & 1 ? 1.0f - factor : factor;
      }
    // the constant's alpha as a color's factor: the constant is that in every channel (alpha has no other)
    if (destination == 12 || destination == 13 || (!config.premultiplied && (source == 12 || source == 13)))
      for (int k = 0; k < 3; ++k) d.blend_constant[k] = d.blend_constant[3];
  }
  // vertices: the arrays from the lowest vertex named to the highest
  const bool named = indexed && !immediate;
  uint32_t low = 0, high = 0;
  if (named) {
    names_.resize(state.regs[0x228]), vertex::indices(state, memory_, names_.data()); // (not cleared first: all written)
    low = UINT32_MAX;
    for (const uint32_t name : names_) low = std::min(low, name), high = std::max(high, name);
    if (low > high) low = high = 0;
  } else if (!immediate) {
    low = r[0x22A], high = low + count - 1;
  }
  const auto vertices_of = [&](size_t l) {
    const auto& loader = layout.loaders[l];
    return Vertices{layout.base + loader.offset + low * loader.stride, loader.stride, loader.size, high - low + 1};
  };
  if (kept && outside(*kept, vs, vertices_of)) {
    ++stats_.outside;
    return;
  }
  // (not while pictures are made between the game's: what is outside of this one may be in those)
  if (kept && placed_.there && named && !between_ && corners >= kFitted && corners <= names_.size() && (config.topology == 0 || config.topology == 3)) {
    static const bool never = std::getenv("PN_KEEP_TRIANGLES") != nullptr;
    const uint8_t* const bytes = never ? nullptr : memory_.map(placed_.of.address, placed_.of.size());
    static const bool here = std::getenv("PN_FIT_HERE") != nullptr; // PN_FIT_HERE=1: on this thread, at once
    // a small one costs less than handing it over
    if (bytes && !here && !config.flat && high - low <= 0xFFFF && corners >= vertex_batch::kFitApart) {
      // all of them written now, as 16-bit names, and cut down to those left once the other thread is done
      const auto fitting = std::make_shared<vertex_batch::Fitting>();
      std::copy(std::begin(placed_.at), std::end(placed_.at), fitting->position);
      const auto scale = static_cast<float>(scale_);
      fitting->vertices = bytes + placed_.field.offset, fitting->stride = placed_.of.stride, fitting->count = placed_.of.count;
      fitting->type = placed_.field.type, fitting->parts = placed_.field.count, fitting->cull = config.cull;
      fitting->width = vw * scale, fitting->height = vh * scale;
      fitting->names.resize(corners);
      for (uint32_t i = 0; i < corners; ++i) fitting->names[i] = names_[i] - low;
      vertex_batch::fit_soon(fitting);
      fits_.push_back({fitting});
      fitting_ = true;
    } else if (bytes) {
      static uint32_t fit_turn = 0;
      Sampled fit_timed{stats_.fit_here, fit_turn};
      for (uint32_t i = 0; i < corners; ++i) names_[i] -= low;
      const auto scale = static_cast<float>(scale_);
      const uint32_t left_in = vertex_batch::fit({placed_.at, bytes + placed_.field.offset, placed_.of.stride, placed_.of.count, placed_.field.type, placed_.field.count,
                                                 config.cull, vw * scale, vh * scale}, names_.data(), corners);
      for (uint32_t i = 0; i < left_in; ++i) names_[i] += low;
      stats_.triangles += corners / 3, stats_.triangles_outside += (corners - left_in) / 3;
      if (!left_in) {
        ++stats_.outside;
        return;
      }
      corners = d.vertex_count = left_in;
    }
  }
  // textures first: one drawn into in this command list writes the pending
  // draws back to memory, which starts the arenas over
  d.layered = config.layered();
  for (int unit = 0; unit < 3; ++unit)
    if (unit == 0 && d.layered) d.views[0] = cube_texture(state, du.texture_size[0], du.texture_border[0], du.texture_lod[0]);
    else d.views[unit] = config.textures >> unit & 1
                        ? texture(state, unit, du.texture_size[unit], du.texture_border[unit], du.texture_lod[unit])
                        : empty_texture_;
  uint32_t plain = 0, borders = 0, read = 0;
  for (int unit = 0; unit < 3; ++unit) {
    uint32_t& bits = du.texture_size[unit][3];
    d.samplers[unit] = sampler(bits);
    const bool border = (bits >> 8 & 3) == 1 || (bits >> 12 & 3) == 1;
    if (border) bits |= 1u << 31; // for the shader (texture_functions)
    if ((config.textures >> unit & 1) && !(unit == 0 && config.texture0_type)) {
      read |= 1u << unit, borders |= border;
      plain |= !border && du.texture_size[unit][2] <= 1 ? 1u << unit : 0u;
    }
  }
  config.plain_textures = plain | (read && !borders ? 8u : 0u);
  const uint32_t fits = config.aligned | config.plain_textures << 28; // what changes of the draw's pipeline with the same state
  // the buffers drawn into next, before anything is put in the arenas, for the same reason. Blending reads the color
  // buffer at 8 bits a channel, as stored only when written back (shortcut: the console blends what the format kept)
  Surface& color = surface(color_address, width, height, false, static_cast<uint32_t>(color_format));
  Surface* const beside = shadow_map ? nullptr : &surface(depth_address, width, height, true, depth_format); // a shadow map has no depth buffer
  load(color);
  if (!color.drawn) forget_textures(color.address, color.bytes()), remember(color, beside);
  color.drawn = true;
  ++color.version;
  d.color = &color;
  if (beside) {
    Surface& depth = *beside;
    if (config.depth_test != 0 || config.depth_write || config.stencil) { // one only there is as it was
      load(depth);
      if (!depth.drawn) forget_textures(depth.address, depth.bytes()), remember(depth, &color);
      depth.drawn = true;
      ++depth.version;
    }
    d.depth = &depth;
  }
  if (immediate) {
    make_room(arena_, 4 + immediate->size() * attributes * 16);
    arena_.resize((arena_.size() + 3) & ~size_t{3}, 0);
    const uint32_t at = static_cast<uint32_t>(arena_.size());
    for (const auto& v : *immediate)
      for (uint32_t id = 0; id < attributes; ++id) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(v[id].data());
        arena_.insert(arena_.end(), bytes, bytes + 16);
      }
    du.loaders[0][0] = at;
    du.loaders[0][1] = attributes * 16;
    config.aligned = 1;
    du.loaders[0][2] = attributes * 16;
  }
  const auto array = [&](size_t l, auto&& place) {
    return (this->*place)(vertices_of(l));
  };
  // on the GPU already, or copied; all of a draw's from one buffer
  uint32_t places[12];
  d.shapes = !immediate && !layout.loaders.empty() && layout.loaders.size() <= std::size(places);
  static uint32_t shape_turn = 0;
  for (size_t l = 0; l < layout.loaders.size() && d.shapes; ++l) {
    Sampled shape_timed{stats_.shape_time, shape_turn};
    d.shapes = (places[l] = kept && seen_shapes_.round == round_ && seen_shapes_.known[l] ? seen_shapes_.at[l] : array(l, &Renderer::shape_at)) != UINT32_MAX;
  }
  for (size_t l = 0; l < layout.loaders.size() && !immediate; ++l) {
    const auto& loader = layout.loaders[l];
    const uint32_t at = d.shapes ? places[l] : array(l, &Renderer::arena_copy);
    du.loaders[l][0] = at;
    if (l < 12 && config.loader_fields[l]) config.aligned |= 1u << l;
    du.loaders[l][1] = vertices_of(l).apart();
    du.loaders[l][2] = loader.size;
  }
  // the vertices of each triangle, counted from the first one copied: a list in order needs none
  // flat shading takes the last vertex's color, WebGPU the first's: the last one put first
  if (const bool strip = config.topology == 1, fan = config.topology == 2; strip || fan || config.flat || named) {
    const auto name = [&](uint32_t i) { return !named ? i : i < names_.size() ? names_[i] - low : 0; };
    d.wide = (immediate ? count : high - low) > 0xFFFF;
    make_room(arena_, align_up(corners * (d.wide ? 4 : 2), 4));
    d.first_index = static_cast<uint32_t>(arena_.size() / 4);
    arena_.resize(arena_.size() + align_up(corners * (d.wide ? 4 : 2), 4)); // all of it written below
    uint8_t* to = arena_.data() + size_t{d.first_index} * 4;
    const auto put = [&](uint32_t corner, uint32_t i) {
      if (config.flat) corner = corner % 3 == 2 ? corner - 2 : corner + 1;
      if (const uint32_t n = name(i); d.wide) std::memcpy(to + size_t{corner} * 4, &n, 4);
      else if (const uint16_t s = static_cast<uint16_t>(n); true) std::memcpy(to + size_t{corner} * 2, &s, 2);
    };
    if (!strip && !fan && !config.flat && named && !d.wide && corners <= names_.size()) { // most of them
      const uint32_t* from = names_.data();
      auto* out = reinterpret_cast<uint16_t*>(to);
      for (uint32_t i = 0; i < corners; ++i) out[i] = static_cast<uint16_t>(from[i] - low);
      if (fitting_) fits_.back().first_index = d.first_index;
    } else if (!strip && !fan) {
      for (uint32_t i = 0; i < corners; ++i) put(i, i);
    } else {
      for (uint32_t t = 0; t < corners / 3; ++t) {
        const bool odd = strip && t % 2;
        put(t * 3, fan ? 0 : odd ? t + 1 : t);
        put(t * 3 + 1, fan ? t + 1 : odd ? t : t + 1);
        put(t * 3 + 2, t + 2);
      }
    }
  }
  for (int i = 0; i < 16; ++i) std::memcpy(du.defaults[i], layout.defaults[i].data(), 16);
  du.clip[0] = vw / static_cast<float>(width);
  du.clip[1] = (2.0f * vx + vw) / static_cast<float>(width) - 1.0f;
  du.clip[2] = vh / static_cast<float>(height);
  du.clip[3] = (2.0f * vy + vh) / static_cast<float>(height) - 1.0f;
  du.depth[0] = f24(r[0x04D]);
  du.depth[1] = f24(r[0x04E]);
  du.depth[2] = (r[0x06D] & 1) == 0 ? 1.0f : 0.0f;
  static const uint32_t stages[6] = {0x0C0, 0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8};
  for (int s = 0; s < 6; ++s) unpack(r[stages[s] + 3], du.tev_constant[s]);
  if ((r[0x0E0] & 7) == 7) for (float& k : du.tev_constant[0]) k = 0; // gas: draw::configure
  unpack(r[0x0FD], du.buffer_color);
  for (int c = 0; c < 3; ++c) du.fog_color[c] = static_cast<float>(r[0x0E1] >> (8 * c) & 0xFF);
  du.alpha_reference[0] = r[0x104] >> 8 & 0xFF;
  if (config.lighting || config.fog) {
    const uint32_t at = lookup_tables(state);
    du.lut[0] = at;
    du.lut[1] = (r[0x0E0] & 7) == 1 ? linear_fog(state) : at + 24 * 256;
  }
  if (config.features()) {
    for (int k = 0; k < 4; ++k) du.clip_plane[k] = f24(r[0x048 + k]);
    du.shadow[0] = r[0x08B] & 0xFFFFFE;
    du.shadow[1] = r[0x08B] & 1;
    du.shadow[2] = align_up(width * scale_ * 4, 256) / 4;
    du.shadow_fade[0] = pica_float(r[0x130] & 0xFFFF, 10, 5);
    du.shadow_fade[1] = pica_float(r[0x130] >> 16, 10, 5);
  }
  if (config.proctex) {
    const auto& tables = state.proctex_tables;
    std::vector<uint32_t> content;
    for (int t = 2; t < 6; ++t) content.insert(content.end(), tables[t].begin(), tables[t].end());
    const bool noise = config.proctex_mode >> 15 & 1;
    if (noise) content.insert(content.end(), tables[0].begin(), tables[0].begin() + 128), content.insert(content.end(), &r[0x0A9], &r[0x0AC]);
    uint64_t hash = 0x9E3779B97F4A7C15ull;
    for (uint32_t w : content) hash = (hash ^ w) * 0x100000001B3ull;
    if (const auto seen = luts_known_.find(hash); seen != luts_known_.end()) {
      du.lut[2] = seen->second;
    } else {
      du.lut[2] = static_cast<uint32_t>(luts_held() / 2);
      const auto map = [&](const auto& table) {
        for (int i = 0; i < 128; ++i) {
          luts_.push_back(static_cast<float>(table[i] & 0xFFF) / 4095.0f);
          luts_.push_back(static_cast<float>(static_cast<int32_t>(table[i] << 8) >> 20) / 4095.0f);
        }
      };
      map(tables[2]), map(tables[3]);
      for (int i = 0; i < 256; ++i)
        for (int k = 0; k < 4; ++k) {
          luts_.push_back(static_cast<float>(tables[4][i] >> (8 * k) & 0xFF) / 255.0f);
          luts_.push_back(static_cast<float>(static_cast<int8_t>(tables[5][i] >> (8 * k))) / 255.0f * 2.0f);
        }
      if (noise) {
        map(tables[0]);
        for (const uint32_t reg : {0x0A9u, 0x0AAu}) {
          luts_.push_back(static_cast<float>(static_cast<int16_t>(r[reg] & 0xFFFF)) / 4095.0f);
          luts_.push_back(pica_float(r[reg] >> 16, 10, 5));
        }
        luts_.push_back(pica_float(r[0x0AB] & 0xFFFF, 10, 5)), luts_.push_back(pica_float(r[0x0AB] >> 16, 10, 5));
      }
      luts_known_[hash] = du.lut[2];
    }
  }
  if (config.lighting) {
    light_color(r[0x1C0], du.global_ambient);
    const Reach& reach = reaches_[du.lut[0]];
    for (uint32_t slot = 0; slot < config.light_count; ++slot) {
      const uint32_t number = config.light_slots >> (slot * 4) & 7;
      const uint32_t* block = &r[0x140 + number * 0x10];
      float(*L)[4] = du.lights[slot];
      for (int k = 0; k < 4; ++k) light_color(block[k], L[k]);
      const float position[3] = {pica_float(block[4] & 0xFFFF, 10, 5), pica_float(block[4] >> 16, 10, 5),
                                 pica_float(block[5] & 0xFFFF, 10, 5)};
      const float length = std::sqrt(position[0] * position[0] + position[1] * position[1] + position[2] * position[2]);
      for (int k = 0; k < 3; ++k) L[4][k] = position[k], L[5][k] = position[k] / length;
      L[6][0] = fixed13(block[6]), L[6][1] = fixed13(block[6] >> 16), L[6][2] = fixed13(block[7]);
      L[7][0] = pica_float(block[10] & 0xFFFFF, 12, 7);
      L[7][1] = pica_float(block[11] & 0xFFFFF, 12, 7);
      L[8][0] = static_cast<float>(number);
      // draw::lighting_function: the square of the distance it reaches, and of its cone's cosine; a little wide, as what
      // is in reach is worked out in full
      const bool dark = std::all_of(L, L + 4, [](const float* color) { return color[0] == 0 && color[1] == 0 && color[2] == 0; });
      float most = INFINITY;
      if ((config.light_flags[slot] & 16) && reach.distance[number] == 0) most = -1;
      else if ((config.light_flags[slot] & 16) && L[7][1] > 0) most = (reach.distance[number] - L[7][0]) / L[7][1] * 1.0005f;
      L[4][3] = dark || most < 0 ? -1.0f : std::min(most * most, 3e38f);
      const float cosine = reach.cone[config.lut_absolute >> 9 & 1][number] * 0.9995f - 1e-4f;
      L[6][3] = cosine > 0 ? std::min(cosine * cosine, 1e15f) : -1e15f;
    }
  }

  d.depth_used = config.depth_test != 0 || config.depth_write || config.stencil;
  d.shadow_map = shadow_map;
  d.only_depth = shadow_map && config.only_depth(du.tev_constant, false);
  d.depth_if_dark = shadow_map && !d.only_depth && config.only_depth(du.tev_constant, true);
  const uint64_t with_general = stats_.general;
  if (kept && kept->pipeline && kept->tick + kKeptTicks > tick_ && kept->aligned == fits) {
    d.pipeline = kept->pipeline, d.depth_first = kept->depth;
  } else if (kept && kept->stand_in && kept->made == pipelines_made_ && kept->tick + kKeptTicks > tick_ && kept->aligned == fits) {
    // nothing has finished since: its own still compiles, and asking for it again costs more than the draw
    d.pipeline = kept->stand_in, d.program = kept->program;
    if (kept->asked) ++*kept->asked;
    ++(kept->stand_in_general ? stats_.general : stats_.worked), ++stats_.waiting;
    draw::fill_general(config, du);
  } else {
    const uint64_t general = stats_.general, worked = stats_.worked;
    used_ = used_depth_ = nullptr;
    { static uint32_t pipe_turn = 0; Sampled pipe_timed{stats_.pipeline_time, pipe_turn}; d.pipeline = pipeline_for(config, vs, du, d.program); }
    if (d.pipeline && used_.Get() == d.pipeline.Get()) d.depth_first = used_depth_;
    if (kept) { // (the general one goes with settings of the draw's, and until its own is there only)
      const bool own = general == stats_.general && worked == stats_.worked;
      kept->pipeline = own ? d.pipeline : nullptr, kept->depth = own ? d.depth_first : nullptr, kept->tick = tick_, kept->aligned = fits;
      kept->stand_in = nullptr;
      if (const auto under_way = own || !d.pipeline ? compiling_.end() : compiling_.find(id_of(config)); under_way != compiling_.end())
        kept->stand_in = d.pipeline, kept->program = d.program, kept->stand_in_general = general != stats_.general, kept->made = pipelines_made_, kept->asked = &under_way->second;
      else if (!own && d.pipeline && general == stats_.general) // the halves, for good
        kept->stand_in = d.pipeline, kept->program = d.program, kept->stand_in_general = false, kept->made = pipelines_made_, kept->asked = nullptr;
    }
  }
  const bool spared = d.pipeline && with_general != stats_.general && general_drawn_++ >= general_most_; // (spare_gpu)
  if (!d.pipeline || spared) {
    ++stats_.skipped, stats_.spared += spared, stats_.unready += !spared;
    return;
  }

  if (d.program) d.vertices = named ? high - low + 1 : count;
  if (d.program && d.shapes) { // the processor takes them from the arena
    for (size_t l = 0; l < layout.loaders.size(); ++l) du.loaders[l][0] = array(l, &Renderer::arena_copy);
    d.shapes = false;
  }
  if (between_) d.reads = &reads_of(config.program, vs);
  // the uniform blocks; one the same as the last draw's is that one again (consecutive draws often share
  // all their constants): less to copy and to send
  {
    constexpr uint32_t kVectors = 96 * 16;
    make_room(uniforms_, align_up(kVsUniformsSize, kUniformAlign) + align_up(sizeof du, kUniformAlign));
    uint8_t rest[align_up(kVsUniformsSize, kUniformAlign) - kVectors] = {};
    for (int i = 0; i < 4; ++i) std::memcpy(rest + i * 4, vs.int_uniforms[i].data(), 4);
    const uint32_t bools = vs.bool_uniforms;
    std::memcpy(rest + 16, &bools, 4);
    const auto* vectors = reinterpret_cast<const uint8_t*>(vs.float_uniforms.data());
    if (last_vs_offset_ != UINT32_MAX && std::memcmp(uniforms_.data() + last_vs_offset_ + kVectors, rest, sizeof rest) == 0 &&
        std::memcmp(uniforms_.data() + last_vs_offset_, vectors, kVectors) == 0) {
      d.vs_offset = last_vs_offset_;
    } else {
      d.vs_offset = last_vs_offset_ = static_cast<uint32_t>(uniforms_.size());
      uniforms_.insert(uniforms_.end(), vectors, vectors + kVectors);
      uniforms_.insert(uniforms_.end(), rest, rest + sizeof rest);
    }
  }
  if (last_draw_offset_ != UINT32_MAX && std::memcmp(uniforms_.data() + last_draw_offset_, &du, sizeof du) == 0) {
    d.draw_offset = last_draw_offset_;
  } else {
    d.draw_offset = last_draw_offset_ = static_cast<uint32_t>(uniforms_.size());
    uniforms_.resize(uniforms_.size() + align_up(sizeof du, kUniformAlign)); // past du: read by no one
    std::memcpy(uniforms_.data() + d.draw_offset, &du, sizeof du);
  }
  if (d.program) {
    if (fitting_) fits_.back().first_index = UINT32_MAX; // its vertices made from all of them
    make_vertices(d);
  }

  const size_t first_draw = pending_.size();
  if (scissor != 1) {
    pending_.push_back(d);
  } else {
    // outside the scissor: up to four draws, below it, above, and beside it between those
    const auto part = [&](int from, int to, int down, int up) {
      if (from < to && down < up) within(from, to, down, up), pending_.push_back(d);
    };
    const int under = std::clamp(box[2], bottom, top), over = std::clamp(box[3], under, top);
    part(left, right, bottom, under);
    part(left, right, over, top);
    part(left, std::min(right, box[0]), under, over);
    part(std::max(left, std::max(box[0], box[1])), right, under, over);
  }
  if (fitting_) fits_.back().first_draw = first_draw, fits_.back().draws = pending_.size() - first_draw, fitting_ = false;
}

void Renderer::fits_in() {
  // the draw being recorded (a texture's flush in the middle of it) waits for its end
  const size_t ready = fits_.size() - (fitting_ ? 1 : 0);
  if (!ready) return;
  { Timed waited{stats_.fit_wait}; vertex_batch::fits_done(); }
  std::vector<char> none; // the draws with no triangle left
  for (size_t k = 0; k < ready; ++k) {
    const Fit& f = fits_[k];
    vertex_batch::Fitting& v = *f.fitting;
    const auto corners = static_cast<uint32_t>(v.names.size());
    const uint32_t left = vertex_batch::fitted(v);
    if (f.first_index == UINT32_MAX || !f.draws) continue;
    stats_.triangles += corners / 3, stats_.triangles_outside += (corners - left) / 3;
    if (!left) {
      ++stats_.outside;
      none.resize(pending_.size(), 0);
      std::fill(none.begin() + static_cast<std::ptrdiff_t>(f.first_draw), none.begin() + static_cast<std::ptrdiff_t>(f.first_draw + f.draws), 1);
      continue;
    }
    auto* out = reinterpret_cast<uint16_t*>(arena_.data() + size_t{f.first_index} * 4);
    for (uint32_t i = 0; i < left; ++i) out[i] = static_cast<uint16_t>(v.names[i]);
    for (size_t i = f.first_draw; i < f.first_draw + f.draws; ++i) pending_[i].vertex_count = left;
  }
  fits_.erase(fits_.begin(), fits_.begin() + static_cast<std::ptrdiff_t>(ready));
  if (none.empty()) return;
  size_t to = 0; // (the draw being recorded, if any, is not in pending_ yet)
  for (size_t i = 0; i < pending_.size(); ++i)
    if (i >= none.size() || !none[i]) {
      if (to != i) pending_[to] = std::move(pending_[i]);
      ++to;
    }
  pending_.erase(pending_.begin() + static_cast<std::ptrdiff_t>(to), pending_.end());
}

void Renderer::flush(bool write_back) {
  std::vector<Surface*> back;
  if (write_back)
    for (auto& [key, s] : surfaces_)
      if (s->drawn) back.push_back(s.get());
  submit(back);
}

// draws into passes, with the buffers their offsets are in
// the next pass of a submit that is timed
const wgpu::PassTimestampWrites* Renderer::clock_pass(uint32_t width, uint32_t height) {
  if (!clock_ || !clock_->recording || clock_->passes.size() >= Clock::kPasses) return nullptr;
  Clock& c = *clock_;
  const auto n = static_cast<uint32_t>(c.passes.size());
  c.passes.push_back({width, height, 0, 0, 0, 0});
  c.writes.querySet = c.times, c.writes.beginningOfPassWriteIndex = 2 * n, c.writes.endOfPassWriteIndex = 2 * n + 1;
  return &c.writes;
}

// a compute pass, timed with the others (PN_LOG_SLOW): a transfer, a copy, a buffer stored on the GPU
wgpu::ComputePassEncoder Renderer::compute_pass(const wgpu::CommandEncoder& encoder, uint32_t kind) {
  wgpu::ComputePassDescriptor cd{};
  cd.timestampWrites = clock_pass(0, kind);
  return encoder.BeginComputePass(&cd);
}

// a submit in some seconds, one with something in it: how long each pass took the GPU, the longest told
// PN_LIGHT_CYCLE=s, test builds: every s seconds the lighting written another way (draw::lighting_variant), the GPU's
// time told for each (start_clock)
void Renderer::cycle_lighting() {
  static const char* fixed = std::getenv("PN_LIGHT_VARIANT"); // the same one throughout, for tests
  if (fixed && !draw::lighting_variant) {
    draw::lighting_f16 = gpu_.device.HasFeature(wgpu::FeatureName::ShaderF16), draw::lighting_variant = std::atoi(fixed), kept_.clear();
    return;
  }
  static const int period = std::getenv("PN_LIGHT_CYCLE") ? std::atoi(std::getenv("PN_LIGHT_CYCLE")) : 0;
  if (period <= 0) return;
  static auto next = std::chrono::steady_clock::now() + std::chrono::seconds(period);
  static int step = 0;
  const auto now = std::chrono::steady_clock::now();
  if (now < next) return;
  next = now + std::chrono::seconds(period);
  draw::lighting_f16 = gpu_.device.HasFeature(wgpu::FeatureName::ShaderF16);
  int v = 0;
  do v = ++step % 6;
  while (!draw::lighting_f16 && (v == 1 || v == 5));
  draw::lighting_variant = v, kept_.clear();
  std::fprintf(stderr, "[picanative] the lighting written as %d from here (16 bits %s)\n", v, draw::lighting_f16 ? "there" : "not there");
}

void Renderer::start_clock(size_t draws) {
  cycle_lighting();
  static const bool log = std::getenv("PN_LOG_SLOW") != nullptr;
  if (!log || !gpu_.device.HasFeature(wgpu::FeatureName::TimestampQuery)) return;
  if (clock_ && clock_->recording) return; // submits one after the other, for a tenth of a second
  const auto now = std::chrono::steady_clock::now();
  if (clock_ && clock_->mapped.id) { // the last one told first
    if (!gpu_.queue.alone([&] { return gpu_.instance.WaitAny(clock_->mapped, 0) == wgpu::WaitStatus::Success; })) return;
    Clock& c = *clock_;
    c.mapped = {};
    if (const auto* t = static_cast<const uint64_t*>(c.read.GetConstMappedRange(0, Clock::kPasses * 16))) {
      std::vector<std::pair<uint64_t, size_t>> took;
      uint64_t all = 0, from = UINT64_MAX, to = 0;
      for (size_t i = 0; i < c.passes.size(); ++i) from = std::min(from, t[2 * i]), to = std::max(to, t[2 * i + 1]);
      uint64_t computed = 0, kinds[8] = {};
      size_t computes = 0, kind_count[8] = {};
      for (size_t i = 0; i < c.passes.size(); ++i) {
        took.push_back({t[2 * i + 1] > t[2 * i] ? t[2 * i + 1] - t[2 * i] : 0, i}), all += took.back().first;
        if (!c.passes[i].width && c.passes[i].height >= 1 && c.passes[i].height < 8)
          computed += took.back().first, ++computes, kinds[c.passes[i].height] += took.back().first, ++kind_count[c.passes[i].height];
      }
      std::sort(took.rbegin(), took.rend());
      std::string said;
      for (size_t k = 0; k < took.size() && k < 4; ++k) {
        const Clock::Pass& p = c.passes[took[k].second];
        char text[160];
        std::snprintf(text, sizeof text, "%s %.1f ms %s %ux%u, %u draws (%u in halves), %u vertices (most %u)", k ? ";" : "", static_cast<double>(took[k].first) / 1e6,
                      p.width ? "drawing" : p.height ? "computing" : "vertices", p.width, p.height, p.draws, p.halves, p.vertices, p.longest);
        said += text;
      }
      std::fprintf(stderr, "[picanative] of the GPU's time below, %.1f ms in %zu compute passes: colors as in memory %.1f (%zu), depth as color %.1f (%zu) %.1f (%zu), transfers %.1f (%zu), bytes moved %.1f (%zu), depth bytes %.1f (%zu)\n",
                   static_cast<double>(computed) / 1e6, computes, kinds[1] / 1e6, kind_count[1], kinds[2] / 1e6, kind_count[2], kinds[3] / 1e6, kind_count[3],
                   kinds[4] / 1e6, kind_count[4], kinds[5] / 1e6, kind_count[5], kinds[6] / 1e6, kind_count[6]);
      { // every pass in order: d drawing (size, draws), c compute (kind), v vertices; the gap before it when there is one
        std::string all_of_them;
        uint64_t end = 0;
        for (size_t i = 0; i < c.passes.size(); ++i) {
          const Clock::Pass& p = c.passes[i];
          char text[96];
          const double gap = end && t[2 * i] > end ? static_cast<double>(t[2 * i] - end) / 1e6 : 0.0;
          const double ms = t[2 * i + 1] > t[2 * i] ? static_cast<double>(t[2 * i + 1] - t[2 * i]) / 1e6 : 0.0;
          char gap_text[24] = "";
          if (gap >= 0.05) std::snprintf(gap_text, sizeof gap_text, " +%.2f", gap);
          if (p.width) std::snprintf(text, sizeof text, "%s d%ux%u/%u %.2f", gap_text, p.width, p.height, p.draws, ms);
          else std::snprintf(text, sizeof text, "%s %c%u %.2f", gap_text, p.height ? 'c' : 'v', p.height, ms);
          all_of_them += text;
          end = std::max(end, t[2 * i + 1]);
        }
        static const bool draw_clock = std::getenv("PN_DRAW_CLOCK") != nullptr;
        if (!draw_clock) std::fprintf(stderr, "[picanative] the GPU's passes in order:%s\n", all_of_them.c_str());
        if (draw_clock) { // a pass for each draw: the longest, and by fragment stage (each time also loads and stores the buffers)
          std::vector<std::pair<double, size_t>> each;
          std::map<uint32_t, std::array<double, 3>> by_shader; // ms, draws, vertices
          for (size_t i = 0; i < c.passes.size(); ++i) {
            if (!c.passes[i].width || c.passes[i].draws != 1) continue;
            const double ms = t[2 * i + 1] > t[2 * i] ? static_cast<double>(t[2 * i + 1] - t[2 * i]) / 1e6 : 0.0;
            each.push_back({ms, i});
            auto& b = by_shader[c.passes[i].shader];
            b[0] += ms, b[1] += 1, b[2] += c.passes[i].vertices;
          }
          std::sort(each.rbegin(), each.rend());
          std::string said;
          for (size_t k = 0; k < each.size() && k < 16; ++k) {
            const Clock::Pass& p = c.passes[each[k].second];
            char text[128];
            std::snprintf(text, sizeof text, " %.2f ms %ux%u v%u look %05x shader %08x;", each[k].first, p.width, p.height, p.vertices, p.look, p.shader);
            said += text;
          }
          std::fprintf(stderr, "[picanative] draws, each on its own (%zu):%s\n", each.size(), said.c_str());
          std::vector<std::pair<double, uint32_t>> shaders;
          for (auto& [h, b] : by_shader) shaders.push_back({b[0], h});
          std::sort(shaders.rbegin(), shaders.rend());
          said.clear();
          for (size_t k = 0; k < shaders.size() && k < 12; ++k) {
            const auto& b = by_shader[shaders[k].second];
            char text[96];
            std::snprintf(text, sizeof text, " %08x %.2f ms (%d draws, %d vertices);", shaders[k].second, b[0], static_cast<int>(b[1]), static_cast<int>(b[2]));
            said += text;
          }
          std::fprintf(stderr, "[picanative] draws by fragment stage:%s\n", said.c_str());
        }
      }
      std::fprintf(stderr, "[picanative] the GPU took %.1f ms for %zu passes (lighting %d, %zu compiling):%s; from the first to the last %.1f ms; the processor so far %.1f ms for %llu thousand vertices\n", static_cast<double>(all) / 1e6, c.passes.size(), c.variant, compiling_.size(),
                   said.c_str(), to > from ? static_cast<double>(to - from) / 1e6 : 0.0, stats_.vertices_time * 1e3, static_cast<unsigned long long>(stats_.vertices_worked / 1000));
    }
    c.read.Unmap();
  }
  if (now - clocked_at_ < std::chrono::seconds(3) || draws < 20) return;
  clocked_at_ = now;
  if (!clock_) {
    clock_ = std::make_shared<Clock>();
    wgpu::QuerySetDescriptor qd{};
    qd.type = wgpu::QueryType::Timestamp, qd.count = Clock::kPasses * 2;
    clock_->times = gpu_.device.CreateQuerySet(&qd);
    wgpu::BufferDescriptor bd{};
    bd.size = Clock::kPasses * 16, bd.usage = wgpu::BufferUsage::QueryResolve | wgpu::BufferUsage::CopySrc;
    clock_->resolved = gpu_.device.CreateBuffer(&bd);
    bd.usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst;
    clock_->read = gpu_.device.CreateBuffer(&bd);
  }
  clock_->passes.clear(), clock_->recording = true, clock_->variant = draw::lighting_variant;
}

// The vertices of a draw just recorded, whose pipeline takes them from a buffer: begun on other threads while the next
// ones are recorded, there and sent before the submit's first pass
void Renderer::make_vertices(PendingDraw& d) {
  if (last_made_.program == d.program && last_made_.vs_offset == d.vs_offset && last_made_.draw_offset == d.draw_offset && last_made_.vertices == d.vertices) {
    d.made_at = last_made_.at; // an object drawn again
    return;
  }
  const uint32_t bytes = d.vertices * draw::kWorkedVectors * 16;
  d.made_at = made_bytes_, made_bytes_ += bytes;
  if (made_vertices_.size() < made_bytes_ / 4) vertices_.finish(), made_vertices_.resize(std::max<size_t>(made_bytes_ / 4, made_vertices_.size() * 3 / 2));
  vertices_.add({d.program, arena_.data(), arena_.size(), uniforms_.data() + d.draw_offset, uniforms_.data() + d.vs_offset, d.vertices, made_vertices_.data() + d.made_at / 4});
  last_made_ = {d.program, d.vs_offset, d.draw_offset, d.vertices, d.made_at};
}

// The same for kept draws, with uniforms of their own, all of them now. places: where each draw's are
void Renderer::work_vertices(const std::vector<PendingDraw>& draws, const DrawBuffers& with, std::vector<uint32_t>& places) {
  std::vector<vertex_batch::Work> work;
  std::vector<uint32_t> starts;
  uint32_t total = 0;
  const PendingDraw* last = nullptr;
  for (size_t i = 0; i < draws.size(); ++i) {
    const PendingDraw& d = draws[i];
    if (!d.program) continue;
    if (places.empty()) places.resize(draws.size());
    if (last && last->program == d.program && last->vs_offset == d.vs_offset && last->draw_offset == d.draw_offset && last->vertices == d.vertices) {
      places[i] = starts.back(); // the parts around a scissor, or an object drawn again
      continue;
    }
    last = &d;
    places[i] = total;
    starts.push_back(total), work.push_back({d.program, with.arena_data, with.arena_bytes, with.uniform_data + d.draw_offset, with.uniform_data + d.vs_offset, d.vertices, nullptr});
    total += d.vertices * draw::kWorkedVectors * 16;
  }
  if (!total) return;
  Timed timed{stats_.vertices_time};
  stats_.vertices_worked += total / (draw::kWorkedVectors * 16);
  if (again_.size() < total / 4) again_.resize(total / 4 + total / 16);
  vertex_batch::Making making;
  for (size_t i = 0; i < work.size(); ++i) work[i].out = again_.data() + starts[i] / 4, making.add(work[i]);
  making.finish();
  send_vertices(again_.data(), total);
}

void Renderer::send_vertices(const float* vertices, uint32_t total) {
  if (!worked_ || worked_.GetSize() < total) {
    wgpu::BufferDescriptor bd{};
    bd.size = align_up(total + total / 4, 1u << 16);
    bd.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::Vertex;
    worked_ = gpu_.device.CreateBuffer(&bd);
  }
  gpu_.queue.WriteBuffer(worked_, 0, vertices, total);
}

void Renderer::encode_draws(const wgpu::CommandEncoder& encoder, const std::vector<PendingDraw>& draws, const DrawBuffers& with) {
  std::vector<uint32_t> places;
  const float* made = again_.data();
  if (with.made) {
    made = with.made, places.reserve(draws.size());
    for (const PendingDraw& d : draws) places.push_back(d.made_at);
  } else {
    work_vertices(draws, with, places), made = again_.data();
  }
  wgpu::RenderPassEncoder pass;
  Surface *pass_color = nullptr, *pass_depth = nullptr;
  bool pass_depth_only = false, clocked = false;
  auto end_pass = [&] {
    if (pass) pass.End();
    pass = nullptr;
    pass_color = pass_depth = nullptr;
  };
  // a fill over a whole surface is how the next pass into it starts, with nothing to load: a GPU that draws by tiles
  // then never reads the old picture. One nothing draws into, or read as a texture first, gets a pass of its own
  std::vector<Surface*> clearing;
  auto begin_pass = [&](Surface* color, Surface* depth) {
    end_pass();
    wgpu::RenderPassColorAttachment ca{};
    wgpu::TextureView color_view;
    if (color) {
      color_view = color->texture.CreateView();
      ca.view = color_view;
      ca.loadOp = color->clearing ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
      ca.storeOp = wgpu::StoreOp::Store;
      if (color->clearing) {
        const double* c = color->clearing->clear_color;
        ca.clearValue = {c[0], c[1], c[2], c[3]};
        color->clearing = nullptr;
      }
    }
    wgpu::TextureView depth_view;
    wgpu::RenderPassDepthStencilAttachment da{};
    if (depth) {
      depth_view = depth->texture.CreateView();
      da.view = depth_view;
      da.depthLoadOp = depth->clearing ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
      da.depthStoreOp = wgpu::StoreOp::Store;
      // a format without a stencil: nothing to bring in or keep
      const bool stencil = depth->depth_format == 3;
      da.stencilLoadOp = depth->clearing || !stencil ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
      da.stencilStoreOp = stencil ? wgpu::StoreOp::Store : wgpu::StoreOp::Discard;
      if (depth->clearing) {
        da.depthClearValue = static_cast<float>(depth->clearing->clear_color[0]);
        da.stencilClearValue = depth->clearing->stencil_reference;
        depth->clearing = nullptr;
      }
    }
    wgpu::RenderPassDescriptor rp{};
    rp.colorAttachmentCount = color ? 1 : 0;
    rp.colorAttachments = color ? &ca : nullptr;
    rp.depthStencilAttachment = depth ? &da : nullptr;
    rp.timestampWrites = clock_pass((color ? color : depth)->width, (color ? color : depth)->height);
    clocked = rp.timestampWrites != nullptr;
    pass = encoder.BeginRenderPass(&rp);
    pass_color = color;
    pass_depth = depth;
    pass_depth_only = color == nullptr;
    ++stats_.passes;
  };

  // the buffers' group, the same for every draw of this submit (dynamic
  // offsets), made at the first draw (a submit of clears has no uniforms); and those with the shapes' in the arena's place
  wgpu::BindGroup groups[2];
  auto buffers = [&](bool shapes) -> const wgpu::BindGroup& {
    wgpu::BindGroup& group = groups[shapes];
    if (group) return group;
    wgpu::BindGroupEntry e[4] = {};
    e[0].binding = 0, e[0].buffer = with.uniforms, e[0].size = kVsUniformsSize;
    e[1].binding = 1, e[1].buffer = with.uniforms, e[1].size = sizeof(draw::DrawUniforms);
    e[2].binding = 2, e[2].buffer = with.arena, e[2].size = align_up(static_cast<uint32_t>(std::max<size_t>(with.arena_bytes, 16)), 16);
    if (shapes) e[2].buffer = with.shapes, e[2].size = with.shapes.GetSize();
    e[3].binding = 3, e[3].buffer = with.luts, e[3].size = align_up(static_cast<uint32_t>(std::max<size_t>(with.lut_bytes, 16)), 16);
    wgpu::BindGroupDescriptor bd{};
    bd.layout = layout_;
    bd.entryCount = 4;
    bd.entries = e;
    return group = gpu_.device.CreateBindGroup(&bd);
  };

  const auto count = [&](const PendingDraw& d) {
    Clock::Pass& p = clock_->passes.back();
    ++p.draws, p.vertices += d.vertex_count, p.halves += d.program != nullptr, p.longest = std::max(p.longest, d.vertex_count), p.look = d.look, p.shader = d.shader;
  };
  const auto puts_depth = [&](const PendingDraw& d) { // only that, into a shadow map
    if (d.only_depth || !d.depth_if_dark || !d.program) return d.only_depth;
    const float* green = made + places[static_cast<size_t>(&d - draws.data())] / 4 + 5;
    for (uint32_t v = 0; v < d.vertices; ++v, green += draw::kWorkedVectors * 4)
      if (*green != 0.0f) return false;
    return true;
  };
  Surface* shadow = nullptr; // the shadow map drawn into, its words in their buffer
  bool together = false;     // the pass open is of its draws, which only put their depth
  const PendingDraw* last = nullptr; // the last draw encoded in the current pass
  int index_format = 0;              // the index buffer set in it: none, 16-bit, 32-bit
  for (const PendingDraw& d : draws) {
    if (shadow && (!d.shadow_map || d.color != shadow)) end_pass(), together = false, close_shadow(encoder, *shadow), shadow = nullptr;
    if (d.clear) {
      Surface* s = d.color ? d.color : d.depth;
      if (pass && (pass_color == s || pass_depth == s)) end_pass();
      s->clearing = &d;
      clearing.push_back(s);
      continue;
    }
    for (Surface* s : clearing)
      if (s->clearing && s->view)
        for (const wgpu::TextureView& view : d.views)
          if (view.Get() == s->view.Get() && s->clearing) begin_pass(s->depth ? nullptr : s, s->depth ? s : nullptr), end_pass();
    if (d.op) {
      end_pass();
      (*d.op)(encoder);
      continue;
    }
    if (d.copies) {
      end_pass();
      for (const PendingDraw::Copy& c : *d.copies) {
        wgpu::TexelCopyTextureInfo source{}, to{};
        source.texture = c.from, source.origin = c.origin, to.texture = c.to, to.mipLevel = c.level;
        encoder.CopyTextureToTexture(&source, &to, &c.extent);
      }
      continue;
    }
    if (d.depth_upload) {
      begin_pass(nullptr, d.depth);
      const uint32_t size[4] = {d.depth->width * scale_, d.depth->height * scale_, 0, 0};
      const wgpu::Buffer size_buffer = constants(size, sizeof size);
      wgpu::BindGroupEntry e[2] = {};
      e[0].binding = 0, e[0].buffer = with.arena, e[0].offset = d.upload_offset,
      e[0].size = size_t{d.depth->width * scale_} * d.depth->height * scale_ * 4;
      e[1].binding = 1, e[1].buffer = size_buffer, e[1].size = 16;
      wgpu::BindGroupDescriptor bd{};
      bd.layout = depth_upload_layout_;
      bd.entryCount = 2;
      bd.entries = e;
      pass.SetPipeline(depth_upload_);
      pass.SetBindGroup(0, gpu_.device.CreateBindGroup(&bd));
      pass.Draw(3);
      end_pass();
      continue;
    }
    if (d.shadow_map) {
      // a pass each: what one leaves in the buffer is there for the next only then. But those that only put their depth
      // where it is nearer come to the same in any order
      const bool depth = puts_depth(d);
      if (!together || !depth || !shadow) end_pass(), last = nullptr;
      if (!shadow) {
        if (d.color->clearing) begin_pass(d.color, nullptr), end_pass();
        open_shadow(encoder, *(shadow = d.color));
      }
      if (!pass) {
        wgpu::RenderPassColorAttachment ca{};
        ca.view = d.color->shadow_target;
        ca.loadOp = wgpu::LoadOp::Clear, ca.storeOp = wgpu::StoreOp::Discard;
        wgpu::RenderPassDescriptor rp{};
        rp.colorAttachmentCount = 1, rp.colorAttachments = &ca;
        rp.timestampWrites = clock_pass(d.color->width, d.color->height);
        clocked = rp.timestampWrites != nullptr;
        pass = encoder.BeginRenderPass(&rp);
        ++stats_.passes;
      }
      if (clocked) count(d);
      if (d.program) pass.SetVertexBuffer(0, worked_, places[static_cast<size_t>(&d - draws.data())], d.vertices * draw::kWorkedVectors * 16);
      const uint32_t offsets[2] = {d.vs_offset, d.draw_offset};
      pass.SetPipeline(d.pipeline);
      pass.SetBindGroup(0, buffers(d.shapes), 2, offsets);
      pass.SetBindGroup(1, texture_group(d.views, d.samplers, d.layered));
      pass.SetBindGroup(2, d.color->shadow_group);
      pass.SetScissorRect(d.scissor[0], d.scissor[1], d.scissor[2], d.scissor[3]);
      if (d.first_index == UINT32_MAX) {
        pass.Draw(d.vertex_count);
      } else {
        pass.SetIndexBuffer(with.arena, d.wide ? wgpu::IndexFormat::Uint32 : wgpu::IndexFormat::Uint16);
        pass.DrawIndexed(d.vertex_count, 1, d.first_index * (d.wide ? 1 : 2));
      }
      if (!(together = depth)) end_pass();
      continue;
    }
    if (!pass || pass_depth_only || pass_color != d.color || pass_depth != d.depth) {
      begin_pass(d.color, d.depth);
      last = nullptr, index_format = 0; // a new pass has no state yet
    }
    // what changed since the last draw of this pass, and only that (Dawn checks every call)
    if (!last || last->pipeline.Get() != d.pipeline.Get()) pass.SetPipeline(d.pipeline);
    if (!last || last->shapes != d.shapes || last->vs_offset != d.vs_offset || last->draw_offset != d.draw_offset) {
      const uint32_t offsets[2] = {d.vs_offset, d.draw_offset};
      pass.SetBindGroup(0, buffers(d.shapes), 2, offsets);
    }
    bool same_textures = last != nullptr;
    for (int u = 0; u < 3 && same_textures; ++u)
      same_textures = last->views[u].Get() == d.views[u].Get() && last->samplers[u].Get() == d.samplers[u].Get();
    if (!same_textures) pass.SetBindGroup(1, texture_group(d.views, d.samplers, d.layered));
    if (!last || std::memcmp(last->scissor, d.scissor, sizeof d.scissor))
      pass.SetScissorRect(d.scissor[0], d.scissor[1], d.scissor[2], d.scissor[3]);
    if (clocked) count(d);
    if (d.program) pass.SetVertexBuffer(0, worked_, places[static_cast<size_t>(&d - draws.data())], d.vertices * draw::kWorkedVectors * 16);
    if (!last || last->stencil_reference != d.stencil_reference) pass.SetStencilReference(d.stencil_reference);
    if (!last || std::memcmp(last->blend_constant, d.blend_constant, sizeof d.blend_constant)) {
      const wgpu::Color constant{d.blend_constant[0], d.blend_constant[1], d.blend_constant[2], d.blend_constant[3]};
      pass.SetBlendConstant(&constant);
    }
    if (d.first_index != UINT32_MAX && index_format != (d.wide ? 2 : 1)) {
      index_format = d.wide ? 2 : 1;
      pass.SetIndexBuffer(with.arena, d.wide ? wgpu::IndexFormat::Uint32 : wgpu::IndexFormat::Uint16);
    }
    // its depth alone first (draw::Config::depth_first): what hides behind it then never reaches its fragment stage
    static const bool no_depth_first = std::getenv("PN_NO_DEPTH_FIRST") != nullptr;
    for (int turn = d.depth_first && !no_depth_first ? 0 : 1; turn < 2; ++turn) {
      if (turn == 0) pass.SetPipeline(d.depth_first);
      else if (d.depth_first && !no_depth_first) pass.SetPipeline(d.pipeline);
      if (d.first_index == UINT32_MAX) pass.Draw(d.vertex_count);
      else pass.DrawIndexed(d.vertex_count, 1, d.first_index * (d.wide ? 1 : 2));
    }
    if (d.depth_first && !no_depth_first) ++stats_.depth_first;
    last = &d;
    static const bool draw_clock = std::getenv("PN_DRAW_CLOCK") != nullptr;
    if (draw_clock && clocked) end_pass(); // a pass each, for a tenth of a second every three
  }
  if (shadow) end_pass(), close_shadow(encoder, *shadow);
  for (Surface* s : clearing)
    if (s->clearing) begin_pass(s->depth ? nullptr : s, s->depth ? s : nullptr);
  end_pass();
}

// the lookup tables' buffer started over (the kept draws, if any, still read the old one)
void Renderer::restart_luts() {
  luts_.clear(), luts_known_.clear(), reaches_.clear(), luts_uploaded_ = 0, last_luts_at_ = UINT32_MAX;
  if (between_) luts_buffer_ = nullptr;
}

// Before other work on these is sent, which then comes ahead of the draws still pending: those, but only where one of them
// draws into a surface of these or reads what is about to change. A picture drawn in one go rather than in pieces spares
// a GPU that draws by tiles the bringing in and out of all of them, and what hides behind what is known for the whole
void Renderer::submit_for(const std::vector<Surface*>& read, const wgpu::TextureView& written) {
  for (const PendingDraw& d : pending_) {
    bool touched = false;
    for (const Surface* s : read) touched |= s && (d.color == s || d.depth == s);
    for (const wgpu::TextureView& view : d.views) touched |= written && view.Get() == written.Get();
    if (touched) return submit({});
  }
}

void Renderer::submit(const std::vector<Surface*>& back) {
  fits_in();
  if (pending_.empty() && back.empty()) return;
  ++stats_.flushes;
  auto encode_start = std::chrono::steady_clock::now();
  // the lookup tables stay on the GPU from one submit to the next: sent again only when some were added
  const size_t added_luts = luts_.size();
  stats_.submit_bytes += arena_.size() + added_luts * 4 + uniforms_.size();
  stats_.arena_bytes += arena_.size(), stats_.lut_bytes += added_luts * 4;
  wgpu::Buffer arena, luts, uniforms;
  gpu::Held arena_bytes, uniform_bytes;
  {
    Timed t{stats_.submit_buffers};
    make_room(arena_, 16);
    if (made_bytes_) vertices_.finish(); // they read the arena, which may move now
    arena_.resize(align_up(static_cast<uint32_t>(arena_.size()), 16), 0); // the whole buffer written: Dawn clears it first otherwise
    arena = reused(arenas_free_, arena_.size(), wgpu::BufferUsage::Storage | wgpu::BufferUsage::Index);
    if (!luts_buffer_) {
      wgpu::BufferDescriptor bd{};
      bd.size = kLutCapacity * 4;
      bd.usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopyDst;
      luts_buffer_ = gpu_.device.CreateBuffer(&bd);
    }
    if (added_luts)
      gpu_.queue.WriteBuffer(luts_buffer_, luts_uploaded_ * 4, luts_.data(), added_luts * 4);
    luts_uploaded_ += added_luts;
    luts_.clear();
    luts = luts_buffer_;
    send_shapes();
    uniforms = reused(uniforms_free_, uniforms_.size(), wgpu::BufferUsage::Uniform);
    if (made_bytes_) vertices_.finish(); // it reads them
    arena_most_ = std::max(arena_most_, arena_.size());
    arena_bytes = rooms_.hold(arena_), uniform_bytes = rooms_.hold(uniforms_);
    gpu_.queue.later([arena, arena_bytes, uniforms, uniform_bytes](const wgpu::Queue& queue) {
      queue.WriteBuffer(arena, 0, arena_bytes->data(), arena_bytes->size());
      if (!uniform_bytes->empty()) queue.WriteBuffer(uniforms, 0, uniform_bytes->data(), align_up(static_cast<uint32_t>(uniform_bytes->size()), 4));
    });
  }
  const auto draws_start = std::chrono::steady_clock::now();
  const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();

  start_clock(pending_.size());
  if (made_bytes_) {
    Timed t{stats_.vertices_time};
    stats_.vertices_worked += made_bytes_ / (draw::kWorkedVectors * 16);
    vertices_.finish();
    send_vertices(made_vertices_.data(), made_bytes_);
  }
  encode_draws(encoder, pending_, {arena, luts, uniforms, arena_bytes->size(), luts_held() * 4, arena_bytes->data(), uniform_bytes->data(), made_vertices_.data(), shapes_buffer_});
  const bool timed = clock_ && clock_->recording && !clock_->passes.empty() &&
                     (clock_->passes.size() >= Clock::kPasses || std::chrono::steady_clock::now() - clocked_at_ > std::chrono::milliseconds(100));
  if (timed) clock_->recording = false;
  if (timed) {
    encoder.ResolveQuerySet(clock_->times, 0, static_cast<uint32_t>(clock_->passes.size()) * 2, clock_->resolved, 0);
    encoder.CopyBufferToBuffer(clock_->resolved, 0, clock_->read, 0, Clock::kPasses * 16);
  }
  stats_.submit_draws += std::chrono::duration<double>(std::chrono::steady_clock::now() - draws_start).count();

  // what was drawn goes back to memory
  struct Readback {
    Surface* surface;
    wgpu::Buffer buffer;
    uint64_t size;
  };
  std::vector<Readback> readbacks;
  for (Surface* s : back) {
    const uint32_t sw = s->width * scale_, sh = s->height * scale_;
    const uint32_t row = align_up(sw * 4, 256);
    uint64_t size = uint64_t{row} * sh;
    uint64_t stencil_at = 0;
    if (s->depth) {
      stencil_at = align_up(static_cast<uint32_t>(size), 256);
      size = stencil_at + uint64_t{align_up(sw, 256)} * sh;
    }
    wgpu::BufferDescriptor bdesc{};
    bdesc.size = align_up(static_cast<uint32_t>(size), 4);
    bdesc.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead;
    const wgpu::Buffer buffer = gpu_.stock.take(gpu_, bdesc);
    wgpu::TexelCopyTextureInfo src{};
    src.texture = s->texture;
    src.aspect = s->depth ? wgpu::TextureAspect::DepthOnly : wgpu::TextureAspect::All;
    wgpu::TexelCopyBufferInfo dst{};
    dst.buffer = buffer;
    dst.layout.bytesPerRow = row;
    dst.layout.rowsPerImage = sh;
    wgpu::Extent3D extent{sw, sh, 1};
    encoder.CopyTextureToBuffer(&src, &dst, &extent);
    if (s->depth && s->depth_format == 3) {
      src.aspect = wgpu::TextureAspect::StencilOnly;
      dst.layout.offset = stencil_at;
      dst.layout.bytesPerRow = align_up(sw, 256);
      encoder.CopyTextureToBuffer(&src, &dst, &extent);
    }
    readbacks.push_back({s, buffer, bdesc.size});
  }
  const wgpu::CommandBuffer commands = encoder.Finish();
  gpu_.queue.Submit(1, &commands);
  ops_pending_ = 0;
  if (!between_) { // used again from the next submit on: what that one writes into them comes after this one in the queue
    for (auto [free, buffer] : {std::pair{&arenas_free_, &arena}, std::pair{&uniforms_free_, &uniforms}})
      if (free->size() < 6) free->push_back(*buffer);
  }
  if (timed) clock_->mapped = start_reading(clock_->read, Clock::kPasses * 16);
  stats_.encode += std::chrono::duration<double>(std::chrono::steady_clock::now() - encode_start).count();
  Timed waited{stats_.wait};
  if (!readbacks.empty()) gpu_.queue.settle();
  for (Readback& rb : readbacks) {
    bool mapped = false;
    gpu::wait(gpu_, gpu_.queue.alone([&] { return rb.buffer.MapAsync(wgpu::MapMode::Read, 0, rb.size, wgpu::CallbackMode::WaitAnyOnly,
                                      [&](wgpu::MapAsyncStatus status, wgpu::StringView) {
                                        mapped = status == wgpu::MapAsyncStatus::Success;
                                      }); }));
    if (!mapped) continue;
    const auto* bytes = static_cast<const uint8_t*>(rb.buffer.GetConstMappedRange(0, rb.size));
    store(*rb.surface, std::vector<uint8_t>(bytes, bytes + rb.size));
    rb.buffer.Unmap();
    rb.surface->drawn = false;
    if (rb.surface->pending && on_pending) rb.surface->pending = false, on_pending(rb.surface->address, rb.surface->bytes(), false);
  }

  if (between_ && !pending_.empty()) keep_draws({arena, luts, uniforms, arena_bytes->size(), luts_held() * 4, nullptr, nullptr, nullptr, shapes_buffer_}, uniform_bytes, arena_bytes);
  pending_.clear();
  // the tables are kept (and their place, last_luts_at_) unless they grew large
  // full: start over (the tables are added again as draws need them)
  if (luts_held() + 2 * (24 * 256 + 3 * 128 + 5 * 256 + 3) > kLutCapacity)
    restart_luts();
  made_bytes_ = 0, last_made_.program = nullptr;
  last_vs_offset_ = last_draw_offset_ = UINT32_MAX;
  arena_known_.clear(), ++round_; // what was drawn may have gone to memory
  if (shapes_full_) restart_shapes(); // no draw waiting names a place in it
}

// A buffer for a submit's arena or uniforms: one of those given back after an earlier submit, or a new one of a size
// that later ones fit in
wgpu::Buffer Renderer::reused(std::vector<wgpu::Buffer>& free, size_t size, wgpu::BufferUsage usage) {
  const uint64_t wanted = align_up(static_cast<uint32_t>(std::max<size_t>(size, 16)), 16);
  for (auto it = free.begin(); it != free.end(); ++it)
    if (it->GetSize() >= wanted && it->GetSize() <= wanted * 4) {
      const wgpu::Buffer b = std::move(*it);
      free.erase(it);
      return b;
    }
  wgpu::BufferDescriptor d{};
  d.size = std::max<uint64_t>(4096, std::bit_ceil(wanted)), d.usage = usage | wgpu::BufferUsage::CopyDst;
  return gpu_.stock.take(gpu_, d);
}

void Renderer::waited_for(uint32_t address, double seconds) {
  static const bool log = std::getenv("PN_LOG_SLOW") != nullptr;
  if (!log) return;
  char text[120];
  std::snprintf(text, sizeof text, "%08x for a %s %08x %08x %08x %08x %08x", address, doing_.what, doing_.with[0], doing_.with[1], doing_.with[2], doing_.with[3], doing_.with[4]);
  auto& [times, all] = waits_[text];
  ++times, all += seconds;
}

void Renderer::write_back(uint32_t address, uint32_t size, bool forget, bool covered) {
  if (covered) {
    if (drop(address, size) && on_pending) on_pending(address, size, false);
    bool dropped = false;
    for (auto& [key, s] : surfaces_) {
      if (!s->drawn || s->address < address || s->address + s->bytes() > address + size) continue;
      s->drawn = s->loaded = false, dropped = true;
      ++stats_.stores_dropped;
      if (s->pending && on_pending) s->pending = false, on_pending(s->address, s->bytes(), false);
    }
    if (dropped) submit({}); // drawn before the surface is filled from memory again
    // those that go past the range, or start before it: the rest of them can come later
    if (late_can() && address % 4 == 0 && size % 4 == 0) {
      for (auto& [key, s] : surfaces_)
        if (s->drawn && s->address < address + size && address < s->address + s->bytes()) store_late(*s);
      cut(address, size);
    }
  }
  deliver(address, size);
  std::vector<Surface*> back;
  for (auto& [key, s] : surfaces_) {
    const uint32_t bytes = s->bytes();
    if (address < s->address + bytes && s->address < address + size) {
      if (s->drawn) back.push_back(s.get());
      // loaded again with other bytes later: the draws that read it as a texture go first
      else if (forget && s->loaded && s->view) submit({});
      if (forget) s->loaded = false;
    }
  }
  // nothing drawn there: the pending work can wait
  if (back.empty()) return;
  const double before = stats_.wait;
  submit(back);
  waited_for(back.front()->address, stats_.wait - before);
}

void Renderer::set_scale(uint32_t scale) {
  spared_ = eased_ = 0;
  const char* may = std::getenv("PN_SCALE_DROPS"); // =1: the scale asked for is the most, less where the GPU cannot
  scale_drops_ = may && *may == '1';
  rescale(std::max(1u, std::min(scale, 8u)));
}

void Renderer::rescale(uint32_t scale) {
  if (scale == scale_) return;
  if (!surfaces_.empty()) { // a game going: memory gets everything first, then nothing at the old scale is kept
    deliver();
    flush(true);
    deliver();
    for (auto& [key, s] : surfaces_)
      if (s->pending && on_pending) s->pending = false, on_pending(s->address, s->bytes(), false);
    surfaces_.clear(), pictures_.clear();
    if (between_) keep_frames(false), keep_frames(true);
    texture_groups_.clear(), known_.clear(), chains_.clear(); // render to texture: views of them. The others stay, under their content
  }
  scale_ = scale;
}

// the texture improvements changed during a game: samplers and textures made again as they are next used (their
// pipelines too, anisotropy being part of a pipeline's recipe)
void Renderer::set_texture_options(int anisotropy, bool mipmaps) {
  if (anisotropy == draw::texture_anisotropy && mipmaps == draw::texture_mipmaps) return;
  draw::texture_anisotropy = anisotropy, draw::texture_mipmaps = mipmaps;
  kept_.clear();
  samplers_.clear(), texture_groups_.clear(), known_.clear(), previous_.clear(), textures_.clear();
}

void Renderer::set_texture_upscale(int factor) {
  factor = factor >= 4 ? 4 : factor >= 2 ? 2 : 1;
  if (factor == upscale_) return;
  upscale_ = factor;
  texture_groups_.clear(), known_.clear(), previous_.clear(), textures_.clear();
}

void Renderer::cpu_flushed(uint32_t address, uint32_t size) {
  // where writes are told of, one that was is the reason to look again, not a flush of what is still the same
  if (on_watch && !trusted_) {
    for (auto& [key, k] : known_)
      if (address < k.address + k.bytes && k.address < address + size) k.asked = false;
  } else {
    std::erase_if(known_, [&](const auto& k) {
      return address < k.second.address + k.second.bytes && k.second.address < address + size;
    });
  }
  std::erase_if(pictures_, [&](const Picture& p) {
    if (address >= p.address + p.size || p.address >= address + size) return false;
    for (const Delivery& d : deliveries_)
      if (d.address == p.address && d.size == p.size && d.before.size() == d.size)
        if (const uint8_t* now = memory_.map(d.address, d.size); now && d.before.same(now)) return false;
    return true; // in memory already, or changed there: shown from memory
  });
}

void Renderer::state_replaced() {
  submit({}); // the draws recorded, into surfaces nothing reads any more
  for (Delivery& d : deliveries_) {
    if (d.buffer) {
      gpu_.queue.wait(gpu_.instance, d.mapped, UINT64_MAX);
      d.buffer.Unmap();
    }
    if (on_pending) on_pending(d.address, d.size, false);
  }
  deliveries_.clear(), pictures_.clear(), known_.clear(), previous_.clear();
  if (between_) keep_frames(false), keep_frames(true);
  for (auto& [key, s] : surfaces_) {
    s->loaded = s->drawn = false;
    s->before.clear();
    if (s->pending && on_pending) s->pending = false, on_pending(s->address, s->bytes(), false);
  }
}

void Renderer::forget_textures(uint32_t address, uint32_t size) {
  std::erase_if(pictures_, [&](const Picture& p) { return address < p.address + p.size && p.address < address + size; });
  // both kept in the order of their addresses: only those that start from a largest texture before the range to its end
  // (called at each transfer, fill and first draw into a buffer, with thousands of textures known)
  constexpr uint32_t kLargest = 16u << 20; // more than a 1024x1024 texture of 4 bytes a pixel, with its levels
  const std::tuple<uint32_t, uint32_t, uint32_t, uint32_t> from{address > kLargest ? address - kLargest : 0, 0, 0, 0}, to{address + size, 0, 0, 0};
  for (auto it = known_.lower_bound(from), end = known_.lower_bound(to); it != end;)
    if (address < it->second.address + it->second.bytes && it->second.address < address + size) it = known_.erase(it);
    else ++it;
  for (auto it = chains_.lower_bound(from), end = chains_.lower_bound(to); it != end; ++it)
    if (address < std::get<0>(it->first) + it->second.bytes) it->second.made_of.clear();
}

namespace {

// the ranges a transfer reads and writes, as the transfer engine lays them out
void transfer_ranges(uint32_t input_dimensions, uint32_t output_dimensions, uint32_t flags, uint32_t& input_bytes,
                     uint32_t& output_bytes) {
  const uint32_t in_bpp = bytes_per_pixel(transfer_format(flags >> 8));
  const uint32_t out_bpp = bytes_per_pixel(transfer_format(flags >> 12));
  const uint32_t downscale = flags >> 24 & 3;
  const uint32_t sx = downscale == 1 || downscale == 2 ? 2 : 1, sy = downscale == 2 ? 2 : 1;
  const uint32_t ow = (output_dimensions & 0xFFFF) / sx, oh = (output_dimensions >> 16) / sy;
  const uint32_t iw = input_dimensions & 0xFFFF;
  input_bytes = iw * (input_dimensions >> 16) * in_bpp;
  const uint32_t skew = (flags & 1) && (flags & 4) && iw > (output_dimensions & 0xFFFF)
                            ? (iw - (output_dimensions & 0xFFFF)) * (oh ? oh - 1 : 0) * out_bpp
                            : 0;
  output_bytes = skew + ow * oh * out_bpp;
}

uint32_t copy_span(uint32_t size, uint32_t gap) {
  const uint32_t width = (gap & 0xFFFF) * 16, skip = (gap >> 16) * 16;
  return width == 0 ? size : size + (size + width - 1) / width * skip;
}

} // namespace

// The draws waiting that only went into surfaces cleared whole after them, with nothing reading those in between: nobody
// can see them. A game draws the right eye's picture with the 3D off too (Super Mario 3D Land), as many draws as the
// left's; its copy to the screen is left out (the host does), and then the next picture starts with a clear over it
void Renderer::drop_unseen() {
  fits_in(); // (draws numbered as they are)
  static const bool never = std::getenv("PN_KEEP_UNSEEN") != nullptr;
  if (never) return;
  std::vector<Surface*> over; // cleared later on, not read before that
  const auto is_over = [&](const Surface* s) { return std::find(over.begin(), over.end(), s) != over.end(); };
  bool any = false;
  std::vector<char> unseen(pending_.size(), 0);
  for (size_t i = pending_.size(); i-- > 0;) {
    const PendingDraw& d = pending_[i];
    Surface* const depth = d.clear || d.depth_upload || d.depth_used ? d.depth : nullptr;
    if ((d.color || depth) && (!d.color || is_over(d.color)) && (!depth || is_over(depth))) {
      unseen[i] = 1, any = true;
      stats_.unseen += !d.clear && !d.depth_upload;
      continue;
    }
    if (d.clear) {
      over.push_back(d.color ? d.color : d.depth);
      continue;
    }
    std::erase_if(over, [&](const Surface* s) {
      return s == d.color || s == depth || (s->view && std::any_of(std::begin(d.views), std::end(d.views), [&](const wgpu::TextureView& v) { return v.Get() == s->view.Get(); }));
    });
    if (over.empty()) break;
  }
  if (!any) return;
  size_t to = 0;
  for (size_t i = 0; i < pending_.size(); ++i)
    if (!unseen[i]) {
      if (to != i) pending_[to] = std::move(pending_[i]);
      ++to;
    }
  pending_.erase(pending_.begin() + static_cast<std::ptrdiff_t>(to), pending_.end());
}

void Renderer::memory_fill(uint32_t start, uint32_t end, uint32_t value, uint32_t width) {
  if (end <= start) return;
  doing_ = {"fill", {start, end, value, width}};
  if (drop(start, end - start) && on_pending) on_pending(start, end - start, false);
  if (!cut(start, end - start)) deliver(start, end - start);
  if (cached_) {
    // a whole surface filled with pixels of its own size: cleared on the GPU, memory gets it if anything reads it
    for (auto& [key, s] : surfaces_) {
      if (s->address != start || start + s->bytes() != end || s->pixel_bytes() != width) continue;
      PendingDraw clear{};
      clear.clear = true;
      if (s->depth) {
        clear.depth = s.get();
        clear.clear_color[0] = width == 2 ? static_cast<double>(value & 0xFFFF) / 65535.0
                                          : static_cast<double>(value & 0xFFFFFF) / 16777215.0;
        clear.stencil_reference = width == 4 ? value >> 24 : 0;
      } else {
        clear.color = s.get();
        const Rgba c = decode(s->format, reinterpret_cast<const uint8_t*>(&value));
        for (int k = 0; k < 4; ++k) clear.clear_color[k] = c[k] / 255.0;
      }
      pending_.push_back(clear);
      drop_unseen();
      if (!s->drawn) remember(*s);
      s->loaded = s->drawn = true;
      s->used = tick_;
      ++s->version;
      forget_textures(start, end - start);
      return;
    }
  }
  if (cached_) write_back(start, end - start, true, true);
  picanative::memory_fill(memory_, start, end, value, width);
  wrote(start, end - start);
  forget_textures(start, end - start);
}

void Renderer::forget_old_textures() {
  uint64_t held = 0;
  for (const auto& [key, t] : textures_)
    if (t) held += t->bytes;
  if (held <= texture_budget_) return;
  // those no draw has read for longest first, down to three quarters; none of the last few seconds' ever
  std::vector<std::pair<uint64_t, uint64_t>> old; // last used, key
  for (const auto& [key, t] : textures_)
    if (t && t->used + 600 < tick_) old.push_back({t->used, key});
  std::sort(old.begin(), old.end());
  std::set<const Texture*> gone;
  for (const auto& [used, key] : old) {
    if (held <= texture_budget_ / 4 * 3) break;
    const auto it = textures_.find(key);
    held -= it->second->bytes, gone.insert(it->second.get());
    std::erase_if(previous_, [&](const auto& p) { return p.second.key == key; });
    ++stats_.textures_dropped;
  }
  if (gone.empty()) return;
  std::erase_if(known_, [&](const auto& k) { return gone.count(k.second.texture) != 0; });
  std::erase_if(textures_, [&](const auto& t) { return gone.count(t.second.get()) != 0; });
  texture_groups_.clear(); // they hold the views
}

void Renderer::display_transfer(uint32_t input, uint32_t output, uint32_t input_dimensions,
                                uint32_t output_dimensions, uint32_t flags) {
  upkeep();
  spare_gpu();
  uint32_t input_bytes, output_bytes;
  transfer_ranges(input_dimensions, output_dimensions, flags, input_bytes, output_bytes);
  doing_ = {"transfer", {input, output, input_dimensions, output_dimensions, flags}};
  const gpu::Queue::Together together{gpu_.queue};
  // tiled to tiled (a picture made smaller for an effect, then read as a texture): done on the GPU into a color
  // buffer there, its memory written only if the CPU reads it (PN_NO_TILED_TRANSFER=1: not)
  static const bool tiled_on_gpu = std::getenv("PN_NO_TILED_TRANSFER") == nullptr;
  if (cached_ && tiled_on_gpu && gpu_tiled_transfer(input, output, input_dimensions, output_dimensions, flags)) {
    forget_textures(output, output_bytes);
    return;
  }
  if (cached_) {
    if (gpu_transfer(input, output, input_dimensions, output_dimensions, flags, output_bytes)) {
      // PN_CHECK_TRANSFERS: each one also done by transfer.cpp, the bytes compared
      if (std::getenv("PN_CHECK_TRANSFERS")) {
        deliver(output, output_bytes);
        const uint8_t* now = memory_.map(output, output_bytes);
        if (!now) return;
        const std::vector<uint8_t> gpu(now, now + output_bytes);
        write_back(input, input_bytes, false);
        picanative::display_transfer(memory_, input, output, input_dimensions, output_dimensions, flags);
        for (uint32_t k = 0; k < output_bytes; ++k)
          if (gpu[k] != now[k]) {
            std::fprintf(stderr, "transfer %08x -> %08x, flags %08x: byte %u is %02x on the GPU, %02x by transfer.cpp\n",
                         input, output, flags, k, gpu[k], now[k]);
            break;
          }
      }
      return;
    }
    static const bool log = std::getenv("PN_LOG_SLOW") != nullptr;
    static std::set<std::array<uint32_t, 5>> told; // the transfers left to the processor, the first of each kind
    if (log && told.size() < 24 && told.insert({input, output, input_dimensions, output_dimensions, flags}).second)
      std::fprintf(stderr, "[picanative] transfer %08x %ux%u to %08x %ux%u, flags %08x, by the processor\n", input, input_dimensions & 0xFFFF,
                   input_dimensions >> 16, output, output_dimensions & 0xFFFF, output_dimensions >> 16, flags);
    // all of the output written, and none of it read
    const uint32_t downscale = flags >> 24 & 3, sx = downscale == 1 || downscale == 2 ? 2 : 1, sy = downscale == 2 ? 2 : 1;
    const bool covered = !((flags & 1) && (flags & 4)) && (output_dimensions & 0xFFFF) / sx <= (input_dimensions & 0xFFFF) / sx &&
                         (output_dimensions >> 16) / sy <= (input_dimensions >> 16) / sy &&
                         (output + output_bytes <= input || input + input_bytes <= output);
    if (covered && transfer_late(input, output, input_dimensions, output_dimensions, flags, input_bytes, output_bytes)) return;
    write_back(output, output_bytes, true, covered);
    forget_textures(output, output_bytes);
    write_back(input, input_bytes, false);
  }
  picanative::display_transfer(memory_, input, output, input_dimensions, output_dimensions, flags);
  wrote(output, output_bytes);
  forget_textures(output, output_bytes);
}

// a color buffer of fewer bits than the GPU keeps for it, as it would be read back from memory (color.cpp's encode, then
// decode): the same texels, without a wait for the GPU
wgpu::TextureView Renderer::color_as_memory(Surface& s) {
  if (s.as_color && s.as_color_version == s.version) return s.as_color_view;
  wgpu::ComputePipeline& pipeline = color_memory_pipelines_[static_cast<size_t>(s.format)];
  if (!pipeline) {
    static constexpr const char* kTexel[5] = {
        "c", "vec4<u32>(c.rgb, 255u)", "vec4<u32>(e5(c.r), ((c.g >> 2u) << 2u) | (c.g >> 6u), e5(c.b), 255u)",
        "vec4<u32>(e5(c.r), e5(c.g), e5(c.b), select(0u, 255u, c.a >= 128u))", "(c >> vec4<u32>(4u)) * 17u"};
    const std::string source = std::string(R"(
@group(0) @binding(0) var src: texture_2d<f32>;
@group(0) @binding(1) var dst: texture_storage_2d<rgba8unorm, write>;
fn e5(v: u32) -> u32 { return ((v >> 3u) << 3u) | (v >> 5u); }
@compute @workgroup_size(8, 8) fn main(@builtin(global_invocation_id) id: vec3<u32>) {
  let size = textureDimensions(dst);
  if (id.x >= size.x || id.y >= size.y) { return; }
  let c = vec4<u32>(round(textureLoad(src, id.xy, 0) * 255.0));
  textureStore(dst, id.xy, vec4<f32>()") + kTexel[static_cast<size_t>(s.format)] + ") / 255.0);\n}\n";
    wgpu::ComputePipelineDescriptor cd{};
    cd.compute.module = module(gpu_, source);
    cd.compute.entryPoint = "main";
    pipeline = gpu_.device.CreateComputePipeline(&cd);
  }
  if (!s.as_color) {
    wgpu::TextureDescriptor td{};
    td.size = {s.width * scale_, s.height * scale_, 1};
    td.format = wgpu::TextureFormat::RGBA8Unorm;
    td.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::StorageBinding | wgpu::TextureUsage::CopySrc;
    s.as_color = gpu_.device.CreateTexture(&td);
    s.as_color_view = s.as_color.CreateView();
  }
  submit_for({&s}, s.as_color_view); // the draws into it first, and those that read the copy as it was
  if (!s.view) s.view = s.texture.CreateView();
  wgpu::BindGroupEntry e[2] = {};
  e[0].binding = 0, e[0].textureView = s.view;
  e[1].binding = 1, e[1].textureView = s.as_color_view;
  wgpu::BindGroupDescriptor group{};
  group.layout = pipeline.GetBindGroupLayout(0);
  group.entryCount = 2, group.entries = e;
  const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
  const wgpu::ComputePassEncoder pass = compute_pass(encoder, 1);
  pass.SetPipeline(pipeline);
  pass.SetBindGroup(0, gpu_.device.CreateBindGroup(&group));
  pass.DispatchWorkgroups((s.width * scale_ + 7) / 8, (s.height * scale_ + 7) / 8);
  pass.End();
  const wgpu::CommandBuffer commands = encoder.Finish();
  send(commands);
  s.as_color_version = s.version;
  return s.as_color_view;
}

wgpu::TextureView Renderer::depth_as_color(Surface& s) {
  if (s.as_color && s.as_color_version == s.version) return s.as_color_view;
  if (!depth_color_pipeline_) {
    static const char* source = R"(
@group(0) @binding(0) var depth: texture_depth_2d;
@group(0) @binding(1) var stencil: texture_2d<u32>;
@group(0) @binding(2) var dst: texture_storage_2d<rgba8unorm, write>;
@compute @workgroup_size(8, 8) fn main(@builtin(global_invocation_id) id: vec3<u32>) {
  let size = textureDimensions(dst);
  if (id.x >= size.x || id.y >= size.y) { return; }
  let p = vec2<u32>(id.xy);
  // as Renderer::store writes it: 24 bits of depth, the stencil above; an RGBA8 texel reads that word's
  // bytes 3, 2, 1, 0 as red, green, blue, alpha
  let d = u32(clamp(textureLoad(depth, p, 0), 0.0, 1.0) * 16777215.0);
  let st = textureLoad(stencil, p, 0).r & 0xFFu;
  textureStore(dst, p, vec4<f32>(f32(st), f32((d >> 16u) & 0xFFu), f32((d >> 8u) & 0xFFu), f32(d & 0xFFu)) / 255.0);
}
)";
    wgpu::ComputePipelineDescriptor cd{};
    cd.compute.module = module(gpu_, source);
    cd.compute.entryPoint = "main";
    depth_color_pipeline_ = gpu_.device.CreateComputePipeline(&cd);
  }
  if (!s.as_color) {
    wgpu::TextureDescriptor td{};
    td.size = {s.width * scale_, s.height * scale_, 1};
    td.format = wgpu::TextureFormat::RGBA8Unorm;
    td.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::StorageBinding | wgpu::TextureUsage::CopySrc;
    s.as_color = gpu_.device.CreateTexture(&td);
    s.as_color_view = s.as_color.CreateView();
  }
  submit_for({&s}, s.as_color_view); // the draws into the depth buffer first, and those that read the copy as it was
  wgpu::TextureViewDescriptor depth_view{}, stencil_view{};
  depth_view.aspect = wgpu::TextureAspect::DepthOnly;
  stencil_view.aspect = wgpu::TextureAspect::StencilOnly;
  wgpu::BindGroupEntry e[3] = {};
  e[0].binding = 0, e[0].textureView = s.texture.CreateView(&depth_view);
  e[1].binding = 1, e[1].textureView = s.texture.CreateView(&stencil_view);
  e[2].binding = 2, e[2].textureView = s.as_color_view;
  wgpu::BindGroupDescriptor group{};
  group.layout = depth_color_pipeline_.GetBindGroupLayout(0);
  group.entryCount = 3;
  group.entries = e;
  const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
  const wgpu::ComputePassEncoder pass = compute_pass(encoder, 2);
  pass.SetPipeline(depth_color_pipeline_);
  pass.SetBindGroup(0, gpu_.device.CreateBindGroup(&group));
  pass.DispatchWorkgroups((s.width * scale_ + 7) / 8, (s.height * scale_ + 7) / 8);
  pass.End();
  const wgpu::CommandBuffer commands = encoder.Finish();
  send(commands);
  s.as_color_version = s.version;
  return s.as_color_view;
}

bool Renderer::gpu_tiled_transfer(uint32_t input, uint32_t output, uint32_t input_dimensions,
                                  uint32_t output_dimensions, uint32_t flags) {
  const uint32_t width = input_dimensions & 0xFFFF, height = input_dimensions >> 16;
  const uint32_t out_width = output_dimensions & 0xFFFF, out_height = output_dimensions >> 16;
  const bool flip = flags & 1, input_linear = flags & 2;
  const bool output_tiled = input_linear != ((flags & 0x20) != 0);
  const uint32_t downscale = flags >> 24 & 3;
  if (input_linear || !output_tiled || flip || downscale == 3) return false;
  const uint32_t sx = downscale ? 2 : 1, sy = downscale == 2 ? 2 : 1;
  const uint32_t copy_width = out_width / sx, copy_height = out_height / sy;
  if (copy_width == 0 || copy_height == 0 || copy_width * sx > width || copy_height * sy > height) return false;
  if (copy_width % 8 || copy_height % 8) return false; // whole tiles only
  const ColorFormat input_format = transfer_format(flags >> 8), output_format = transfer_format(flags >> 12);
  Surface* in = nullptr;
  for (auto& [key, c] : surfaces_)
    if (!c->depth && c->address == input && c->width == width && c->format == input_format && c->loaded &&
        c->height >= copy_height * sy) {
      in = c.get();
      break;
    }
  if (!in) return false;
  Surface& out = surface(output, copy_width, copy_height, false, static_cast<uint32_t>(output_format));
  if (&out == in) return false;
  in->used = tick_;
  if (!tiled_pipeline_) {
    static const char* source = R"(
@group(0) @binding(0) var src: texture_2d<f32>;
@group(0) @binding(1) var dst: texture_storage_2d<rgba8unorm, write>;
struct P { w: u32, h: u32, sx: u32, sy: u32 };
@group(0) @binding(2) var<uniform> p: P;
@compute @workgroup_size(8, 8) fn main(@builtin(global_invocation_id) id: vec3<u32>) {
  if (id.x >= p.w || id.y >= p.h) { return; }
  var sum = vec4<f32>(0.0);
  for (var j = 0u; j < p.sy; j++) {
    for (var i = 0u; i < p.sx; i++) {
      sum += textureLoad(src, vec2<u32>(id.x * p.sx + i, id.y * p.sy + j), 0);
    }
  }
  textureStore(dst, vec2<u32>(id.x, id.y), sum / f32(p.sx * p.sy));
}
)";
    wgpu::ComputePipelineDescriptor cd{};
    cd.compute.module = module(gpu_, source);
    cd.compute.entryPoint = "main";
    tiled_pipeline_ = gpu_.device.CreateComputePipeline(&cd);
  }
  submit({}); // the draws into the input first
  if (!out.storage) { // a texture a compute pass can write: only here, as a phone's GPU then keeps it uncompressed
    wgpu::TextureDescriptor td{};
    td.size = {copy_width * scale_, copy_height * scale_, 1};
    td.format = wgpu::TextureFormat::RGBA8Unorm;
    td.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::CopySrc | wgpu::TextureUsage::CopyDst |
               wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::StorageBinding;
    out.texture = gpu_.device.CreateTexture(&td);
    out.view = nullptr, out.storage = true;
  }
  // the output's pixels at the scale: each the average of sx by sy of the input's at the scale
  const uint32_t parameters[4] = {copy_width * scale_, copy_height * scale_, sx, sy};
  const wgpu::Buffer uniform = constants(parameters, sizeof parameters);
  if (!in->view) in->view = in->texture.CreateView();
  if (!out.view) out.view = out.texture.CreateView();
  wgpu::BindGroupEntry e[3] = {};
  e[0].binding = 0, e[0].textureView = in->view;
  e[1].binding = 1, e[1].textureView = out.view;
  e[2].binding = 2, e[2].buffer = uniform, e[2].size = sizeof parameters;
  wgpu::BindGroupDescriptor group{};
  group.layout = tiled_pipeline_.GetBindGroupLayout(0);
  group.entryCount = 3;
  group.entries = e;
  const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
  const wgpu::ComputePassEncoder pass = compute_pass(encoder, 3);
  pass.SetPipeline(tiled_pipeline_);
  pass.SetBindGroup(0, gpu_.device.CreateBindGroup(&group));
  pass.DispatchWorkgroups((copy_width * scale_ + 7) / 8, (copy_height * scale_ + 7) / 8);
  pass.End();
  const wgpu::CommandBuffer commands = encoder.Finish();
  send(commands);
  ++stats_.gpu_tiled_transfers;
  if (between_) keep_loaded(out);
  ++out.version;
  // the whole output is the GPU's now: memory gets it when read
  if (!out.drawn) remember(out);
  out.loaded = out.drawn = true;
  return true;
}

// the linear picture a display transfer makes of a surface
wgpu::Buffer Renderer::transferred_buffer(const Shown& p) {
  wgpu::BufferDescriptor bd{};
  bd.size = uint64_t{p.words} * 4;
  bd.usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopySrc;
  return gpu_.stock.take(gpu_, bd);
}

wgpu::Buffer Renderer::transferred(const wgpu::CommandEncoder& encoder, const wgpu::Texture& from, const Shown& p) {
  const wgpu::Buffer out = transferred_buffer(p);
  transferred_into(encoder, from, p, out);
  return out;
}

void Renderer::transferred_into(const wgpu::CommandEncoder& encoder, const wgpu::Texture& from, const Shown& p, const wgpu::Buffer& out) {
  const uint64_t out_size = uint64_t{p.words} * 4;
  const wgpu::Buffer uniform = constants(&p, sizeof p);
  const wgpu::TextureView view = from.CreateView();
  wgpu::BindGroupEntry e[3] = {};
  e[0].binding = 0, e[0].textureView = view;
  e[1].binding = 1, e[1].buffer = out, e[1].size = out_size;
  e[2].binding = 2, e[2].buffer = uniform, e[2].size = sizeof p;
  wgpu::BindGroupDescriptor group{};
  // by whole pixels when the picture is made of whole groups of them (PN_TRANSFER_BYTES=1: not)
  static const bool bytes = std::getenv("PN_TRANSFER_BYTES") != nullptr;
  const uint32_t format = p.how & 0xFF, tiles = p.how >> 14 & 1;
  const uint32_t gx = format == 0 ? 1 : format == 1 ? (tiles ? 2 : 4) : 2, gy = format == 1 && tiles ? 2 : 1;
  const bool by_pixels = !bytes && format <= 4 && p.width % gx == 0 && p.height % gy == 0 && (!tiles || (p.width % 8 == 0 && p.height % 8 == 0)) &&
                         uint64_t{p.width} * p.height * (format == 0 ? 4 : format == 1 ? 3 : 2) == uint64_t{p.words} * 4;
  const wgpu::ComputePipeline& pipeline = by_pixels ? transfer_pixels_pipeline_ : transfer_pipeline_;
  group.layout = pipeline.GetBindGroupLayout(0);
  group.entryCount = 3;
  group.entries = e;
  const wgpu::ComputePassEncoder pass = compute_pass(encoder, 4);
  pass.SetPipeline(pipeline);
  pass.SetBindGroup(0, gpu_.device.CreateBindGroup(&group));
  if (by_pixels) {
    pass.DispatchWorkgroups((p.width / gx + 7) / 8, (p.height / gy + 7) / 8);
  } else {
    const uint32_t groups = (p.words + 63) / 64;
    pass.DispatchWorkgroups(std::min(groups, 65535u), (groups + 65534) / 65535);
  }
  pass.End();
}

// what the window shows above the console's resolution: the pixels transferred, at the scale (its filter averages a
// downscale)
wgpu::TextureView Renderer::transferred_scaled(const wgpu::Texture& source, const Shown& p, Surface* reads) {
  wgpu::TextureDescriptor td{};
  td.size = {p.width * ((p.how >> 12 & 1) + 1) * scale_, p.height * ((p.how >> 13 & 1) + 1) * scale_, 1};
  td.format = wgpu::TextureFormat::RGBA8Unorm;
  td.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
  const wgpu::Texture copy = gpu_.device.CreateTexture(&td);
  wgpu::TexelCopyTextureInfo from{}, to{};
  from.texture = source;
  from.origin = {0, (p.how >> 16 & 1023) * scale_, 0};
  to.texture = copy;
  if (reads && !between_) { // with the draws waiting, as the transfer it goes with
    along([from, to, size = td.size](const wgpu::CommandEncoder& encoder) { encoder.CopyTextureToTexture(&from, &to, &size); }, reads);
    return copy.CreateView();
  }
  const wgpu::CommandEncoder copier = gpu_.device.CreateCommandEncoder();
  copier.CopyTextureToTexture(&from, &to, &td.size);
  const wgpu::CommandBuffer copied = copier.Finish();
  send(copied);
  return copy.CreateView();
}

bool Renderer::gpu_transfer(uint32_t input, uint32_t output, uint32_t input_dimensions,
                            uint32_t output_dimensions, uint32_t flags, uint32_t output_bytes) {
  // the case games use to show a frame: a color buffer the GPU holds, out to
  // a linear picture of the same size or cropped; the rest is transfer.cpp's
  const uint32_t width = input_dimensions & 0xFFFF, height = input_dimensions >> 16;
  const uint32_t out_width = output_dimensions & 0xFFFF, out_height = output_dimensions >> 16;
  const bool flip = flags & 1, input_linear = flags & 2;
  const bool output_tiled = input_linear != ((flags & 0x20) != 0);
  // any color format: the surface's GPU texture is RGBA8 whatever memory holds, the shader stores it as memory would
  const ColorFormat input_format = transfer_format(flags >> 8);
  const uint32_t downscale = flags >> 24 & 3;
  if (input_linear || output_tiled || downscale == 3) return false;
  // the output dimensions count input pixels: a downscale divides them (transfer.cpp)
  const uint32_t sx = downscale == 1 || downscale == 2 ? 2 : 1, sy = downscale == 2 ? 2 : 1;
  const uint32_t copy_width = out_width / sx, copy_height = out_height / sy;
  // the whole output written: a narrower output keeps the first pixels of each line (a crop), but a flipped crop
  // moves the output (transfer.cpp), and what an output larger than the input leaves alone stays transfer.cpp's
  if (copy_width == 0 || copy_height == 0 || copy_width * sx > width || copy_height * sy > height) return false;
  if (flip && (flags & 4) && width > out_width) return false;
  // a color surface as wide holding the lines read: from its start, or from a
  // line of tiles down (a game drawing both screens into one buffer)
  Surface* found = nullptr;
  uint32_t first = 0;
  for (auto& [key, candidate] : surfaces_) {
    const uint32_t tile_line = width * 8 * bytes_per_pixel(input_format);
    if (candidate->depth || candidate->format != input_format || candidate->width != width || !candidate->loaded ||
        input < candidate->address ||
        (input - candidate->address) % tile_line != 0)
      continue;
    const uint32_t line = (input - candidate->address) / tile_line * 8;
    if (line + copy_height * sy > candidate->height) continue;
    found = candidate.get(), first = line;
    break;
  }
  if (!found) {
    static int said = 0; // DEBUG-TRANSFER
    const char* debug = std::getenv("PN_DEBUG_TRANSFER");
    if (debug && said++ >= std::atoi(debug) && said < std::atoi(debug) + 6) {
      std::fprintf(stderr, "[pn] no surface for transfer %08x %ux%u fmt %d:", input, width, height, int(input_format));
      for (auto& [key, c] : surfaces_)
        if (!c->depth) std::fprintf(stderr, " [%08x %ux%u fmt %d %s]", c->address, c->width, c->height, int(c->format), c->loaded ? "loaded" : "-");
      std::fprintf(stderr, "\n");
    }
    return false;
  }
  Surface& s = *found;
  s.used = tick_;

  const ColorFormat format = transfer_format(flags >> 12);
  const uint32_t bpp = bytes_per_pixel(format), bytes = copy_width * copy_height * bpp;
  const uint32_t words = (bytes + 3) / 4;

  if (output < s.address + s.bytes() && s.address < output + output_bytes) return false; // onto itself
  // the picture before, still on the GPU and about to be written over whole: memory never gets it
  const bool kept = drop(output, bytes);
  write_back(output, output_bytes, true, output_bytes == bytes);
  forget_textures(output, output_bytes);

  if (kept && on_ahead) on_ahead();
  const Shown shown{copy_width, copy_height,
                    static_cast<uint32_t>(format) | (flip ? 1u : 0u) << 8 | static_cast<uint32_t>(input_format) << 9 |
                        (sx - 1) << 12 | (sy - 1) << 13 | first << 16 | scale_ << 26,
                    words};
  // copied where the CPU can read it only when something reads it; at once where the picture before was read
  const bool wanted = pictures_read_.count(output) != 0;
  wgpu::Buffer out, back;
  // PN_TRANSFER_APART=1: each in a submit of its own, after one of the draws waiting (two of the few a frame has)
  static const bool apart = std::getenv("PN_TRANSFER_APART") != nullptr;
  const bool along_draws = !wanted && !between_ && !apart;
  if (along_draws) { // with the draws waiting: the next submit has it after the draws into the surface
    out = transferred_buffer(shown);
    along([this, from = s.texture, shown, out](const wgpu::CommandEncoder& encoder) { transferred_into(encoder, from, shown, out); }, &s);
  } else {
    submit({}); // the draws into the surface first
    const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
    out = transferred(encoder, s.texture, shown);
    if (wanted) back = read_back_buffer(encoder, out, uint64_t{words} * 4);
    const wgpu::CommandBuffer commands = encoder.Finish();
    send(commands);
  }
  ++stats_.gpu_transfers;

  // write_back(output) delivered what overlapped: deliveries never overlap
  wgpu::TextureView scaled;
  if (scale_ > 1) scaled = transferred_scaled(s.texture, shown, along_draws ? &s : nullptr);
  pictures_.push_back({output, bytes, out, scaled, flip});
  if (between_ && copy_width == 240 && copy_height == 400) keep_frame(output, bytes, &s, shown); // the top screen's
  else if (between_) keep_stored(s, shown, out);
  if (on_pending && !kept) on_pending(output, bytes, true);
  Delivery delivery{output, bytes, out, 0, back, {}, as_it_is(output, bytes)};
  if (back) delivery.mapped = start_reading(back, uint64_t{words} * 4);
  deliveries_.push_back(std::move(delivery));
  // shortcut: a host that never reads its pictures back keeps so many on the way
  if (deliveries_.size() > kDeliveries) deliver(deliveries_.front().address, 1);
  return true;
}

wgpu::TextureView Renderer::picture_view(uint32_t address, bool& flip) const {
  if (stand_in_.address == address && stand_in_.view) return flip = stand_in_.flip, stand_in_.view;
  for (const Picture& p : pictures_)
    if (p.address == address && p.view) {
      flip = p.flip;
      return p.view;
    }
  return nullptr;
}

wgpu::Buffer Renderer::picture(uint32_t address, uint32_t size) const {
  if (stand_in_.address == address && size <= stand_in_.size) return stand_in_.buffer;
  for (const Picture& p : pictures_)
    if (p.address == address && size <= p.size) return p.buffer;
  return nullptr;
}

wgpu::Buffer Renderer::read_back_buffer(const wgpu::CommandEncoder& encoder, const wgpu::Buffer& from, uint64_t size, uint64_t at) {
  wgpu::BufferDescriptor bd{};
  bd.size = size;
  bd.usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst;
  const wgpu::Buffer to = gpu_.stock.take(gpu_, bd);
  encoder.CopyBufferToBuffer(from, at, to, 0, size);
  return to;
}

wgpu::Future Renderer::start_reading(const wgpu::Buffer& buffer, uint64_t size) {
  gpu_.queue.settle(); // mapped when what is with the driver is done, which has to be all that writes it
  return gpu_.queue.alone([&] { return buffer.MapAsync(wgpu::MapMode::Read, 0, size, wgpu::CallbackMode::WaitAnyOnly,
                                                     [](wgpu::MapAsyncStatus, wgpu::StringView) {}); });
}

bool Renderer::drop(uint32_t address, uint32_t size) {
  bool same = false;
  for (size_t i = 0; i < deliveries_.size();) {
    const Delivery& d = deliveries_[i];
    if (d.address < address || d.address + d.size > address + size) {
      ++i;
      continue;
    }
    pictures_read_.erase(d.address);
    if (d.address == address && d.size == size) same = true;
    else if (on_pending) on_pending(d.address, d.size, false);
    deliveries_.erase(deliveries_.begin() + static_cast<std::ptrdiff_t>(i));
  }
  return same;
}

void Renderer::deliver(uint32_t address, uint32_t size) {
  for (size_t i = 0; i < deliveries_.size();) {
    Delivery& d = deliveries_[i];
    if (!(address < d.address + d.size && d.address < address + size)) {
      ++i;
      continue;
    }
    const double before = stats_.wait;
    std::optional<Timed> waited{std::in_place, stats_.wait};
    if (!d.buffer) {
      flush_ops(); // what makes it first
      pictures_read_.insert(d.address);
      ++stats_.pictures_fetched;
      const uint64_t whole = (d.size + 3) & ~3u;
      const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
      d.buffer = read_back_buffer(encoder, d.picture, whole, d.at);
      const wgpu::CommandBuffer commands = encoder.Finish();
      send(commands);
      d.mapped = start_reading(d.buffer, whole);
    }
    gpu_.queue.wait(gpu_.instance, d.mapped, UINT64_MAX);
    waited.reset();
    waited_for(d.address, stats_.wait - before);
    if (const auto* bytes = static_cast<const uint8_t*>(d.buffer.GetConstMappedRange(0, (d.size + 3) & ~3u))) {
      if (uint8_t* to = memory_.map(d.address, d.size)) {
        // the console's engine wrote when the transfer ran: what the game wrote there since is newer, kept
        if (d.before.size() != d.size || d.before.same(to)) std::memcpy(to, bytes, d.size);
        else {
          ++stats_.stores_merged;
          for (uint32_t k = 0; k < d.size; ++k)
            if (to[k] == d.before[k]) to[k] = bytes[k];
        }
      } else
        for (uint32_t k = 0; k < d.size; ++k)
          if (uint8_t* b = memory_.map(d.address + k, 1)) *b = bytes[k];
    }
    d.buffer.Unmap();
    wrote(d.address, d.size);
    const uint32_t done_address = d.address, done_size = d.size;
    deliveries_.erase(deliveries_.begin() + static_cast<std::ptrdiff_t>(i));
    if (on_pending) on_pending(done_address, done_size, false);
  }
}

// Whole lines of tiles of a color buffer the GPU holds, or a part of each, to a place of their own: a color buffer there
// too, of the same pixels
bool Renderer::gpu_texture_copy(uint32_t input, uint32_t output, uint32_t size, uint32_t input_gap, uint32_t output_gap) {
  const uint32_t in_line = (input_gap & 0xFFFF) * 16, in_skip = (input_gap >> 16) * 16;
  const uint32_t out_line = (output_gap & 0xFFFF) * 16, out_skip = (output_gap >> 16) * 16;
  const bool parts = in_line && out_line && in_skip;
  if (in_line && out_line && out_skip) return false; // into a part of something
  for (auto& [key, s] : surfaces_) {
    if (s->depth || !s->drawn || input < s->address || input >= s->address + s->bytes()) continue;
    const uint32_t bpp = s->pixel_bytes(), tile = 64 * bpp, line = s->width * 8 * bpp, from = input - s->address;
    const uint32_t run = parts ? in_line : line;
    if (parts ? in_line + in_skip != line : from % line != 0) continue;
    if (run % tile || from % tile || size % run || from % line + run > line) continue;
    const uint32_t rows = size / run, first = from / line;
    if (!rows || (first + rows) * 8 > s->height) continue;
    if (output < s->address + s->bytes() && s->address < output + size) return false;
    const uint32_t width = run / (8 * bpp), height = rows * 8, left = from % line / (8 * bpp);
    Surface& in = *s;
    write_back(output, size, true, true);
    if (!between_) {
      // in order with the draws, as one of them: the draws into it before, those that read the copy after (a submit of
      // its own first was a third of the drawing worker's time in Luigi's Mansion 2, a copy for each command list)
      Surface& out = surface(output, width, height, false, static_cast<uint32_t>(in.format));
      in.used = tick_;
      if (!in.view) in.view = in.texture.CreateView();
      PendingDraw op{};
      op.views[0] = in.view;
      op.copies = std::make_shared<const std::vector<PendingDraw::Copy>>(std::vector<PendingDraw::Copy>{
          {in.texture, out.texture, 0, {width * scale_, height * scale_, 1}, {left * scale_, first * 8 * scale_, 0}}});
      pending_.push_back(std::move(op));
      ++stats_.gpu_texture_copies;
      ++out.version;
      if (!out.drawn) remember(out);
      out.loaded = out.drawn = true;
      return true;
    }
    submit({}); // the draws into it first
    Surface& out = surface(output, width, height, false, static_cast<uint32_t>(in.format));
    in.used = tick_;
    wgpu::TexelCopyTextureInfo src{}, dst{};
    src.texture = in.texture, src.origin = {left * scale_, first * 8 * scale_, 0};
    dst.texture = out.texture;
    const wgpu::Extent3D extent{width * scale_, height * scale_, 1};
    const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
    encoder.CopyTextureToTexture(&src, &dst, &extent);
    const wgpu::CommandBuffer commands = encoder.Finish();
    send(commands);
    ++stats_.gpu_texture_copies;
    ++out.version;
    if (between_) keep_loaded(out);
    if (!out.drawn) remember(out);
    out.loaded = out.drawn = true;
    return true;
  }
  return false;
}

void Renderer::texture_copy(uint32_t input, uint32_t output, uint32_t size, uint32_t input_gap, uint32_t output_gap) {
  doing_ = {"copy", {input, output, size, input_gap, output_gap}};
  if (cached_ && size) {
    if (gpu_texture_copy(input, output, size, input_gap, output_gap)) return forget_textures(output, size);
    if (copy_late(input, output, size, input_gap, output_gap)) return;
    write_back(input, copy_span(size, input_gap), false);
    write_back(output, copy_span(size, output_gap), true);
  }
  picanative::texture_copy(memory_, input, output, size, input_gap, output_gap);
  wrote(output, copy_span(size, output_gap));
  forget_textures(output, copy_span(size, output_gap));
}

void Renderer::sync(uint32_t address, uint32_t size) {
  doing_ = {"read", {address, size}};
  // PN_LOG_SLOW: the first ranges the processor read while the GPU still had them, as a problem report shows them
  static const bool told = std::getenv("PN_LOG_SLOW") != nullptr;
  if (told && cached_) {
    static std::set<std::pair<uint32_t, uint32_t>> kinds;
    if (kinds.size() < 40 && late_in(address, size) && kinds.insert({address, size}).second)
      std::fprintf(stderr, "[picanative] read %08x, %u bytes, by the processor while the GPU had it\n", address, size);
  }
  if (cached_) write_back(address, size, false);
}

void Renderer::before_cpu_write(uint32_t address, uint32_t size) {
  if (!cached_ || listing_) return; // (by a host's own operation, in the middle of a list: nothing can be sent there)
  doing_ = {"write", {address, size}};
  write_back(address, size, true);
  forget_textures(address, size);
}

} // namespace picanative
