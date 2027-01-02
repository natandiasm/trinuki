// What the GPU made and memory does not have yet, moved about without a wait. A game that puts a picture through copies
// and transfers of its own (an effect over the screen) would have the processor wait for the GPU at each of them; here
// the GPU does them too, on the bytes as memory would hold them, each result a delivery that memory gets if the
// processor ever reads there. PN_NO_LATE=1: they wait.
#include "renderer_parts.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <set>
#include <tuple>

namespace picanative {
namespace {

bool overlap(uint32_t a, uint32_t a_size, uint32_t b, uint32_t b_size) { return a < b + b_size && b < a + a_size; }

// the bytes of memory, as color.cpp and transfer.cpp read and write them
constexpr const char* kBytesWgsl = R"(
@group(0) @binding(0) var<storage, read> src: array<u32>;
@group(0) @binding(1) var<storage, read_write> dst: array<u32>;
struct Parameters { a: vec4u, b: vec4u, c: vec4u };
@group(0) @binding(2) var<uniform> p: Parameters;
fn half_word(at: u32) -> u32 { return (src[at >> 2u] >> ((at & 2u) * 8u)) & 0xFFFFu; }
fn byte_at(at: u32) -> u32 { return (src[at >> 2u] >> ((at & 3u) * 8u)) & 0xFFu; }
fn e4(v: u32) -> u32 { return (v & 15u) * 17u; }
fn e5(v: u32) -> u32 { let q = v & 31u; return (q << 3u) | (q >> 2u); }
fn e6(v: u32) -> u32 { let q = v & 63u; return (q << 2u) | (q >> 4u); }
fn size_of(format: u32) -> u32 { return select(2u, 4u - format, format <= 1u); }
fn decoded(format: u32, at: u32) -> vec4u {
  switch format {
    case 0u: { let v = src[at >> 2u]; return vec4u(v >> 24u, (v >> 16u) & 255u, (v >> 8u) & 255u, v & 255u); }
    case 1u: { return vec4u(byte_at(at + 2u), byte_at(at + 1u), byte_at(at), 255u); }
    case 2u: { let v = half_word(at); return vec4u(e5(v >> 11u), e6(v >> 5u), e5(v), 255u); }
    case 3u: { let v = half_word(at); return vec4u(e5(v >> 11u), e5(v >> 6u), e5(v >> 1u), (v & 1u) * 255u); }
    default: { let v = half_word(at); return vec4u(e4(v >> 12u), e4(v >> 8u), e4(v >> 4u), e4(v)); }
  }
}
fn encoded(c: vec4u, format: u32) -> u32 {
  switch format {
    case 0u: { return c.a | (c.b << 8u) | (c.g << 16u) | (c.r << 24u); }
    case 1u: { return c.b | (c.g << 8u) | (c.r << 16u); }
    case 2u: { return ((c.r >> 3u) << 11u) | ((c.g >> 2u) << 5u) | (c.b >> 3u); }
    case 3u: { return ((c.r >> 3u) << 11u) | ((c.g >> 3u) << 6u) | ((c.b >> 3u) << 1u) | (c.a >> 7u); }
    default: { return ((c.r >> 4u) << 12u) | ((c.g >> 4u) << 8u) | ((c.b >> 4u) << 4u) | (c.a >> 4u); }
  }
}
// where a pixel is among the others of a picture of tiles, and which one is there
fn in_tiles(x: u32, y: u32, width: u32) -> u32 {
  let m = (x & 1u) | ((y & 1u) << 1u) | ((x & 2u) << 1u) | ((y & 2u) << 2u) | ((x & 4u) << 2u) | ((y & 4u) << 3u);
  return ((y >> 3u) * (width >> 3u) + (x >> 3u)) * 64u + m;
}
fn of_tiles(i: u32, width: u32) -> vec2u {
  let tile = i >> 6u;
  return vec2u((tile % (width >> 3u)) * 8u + ((i & 1u) | ((i >> 1u) & 2u) | ((i >> 2u) & 4u)),
               (tile / (width >> 3u)) * 8u + (((i >> 1u) & 1u) | ((i >> 2u) & 2u) | ((i >> 3u) & 4u)));
}
// a surface's texels, from its memory. a: where it starts, its width, its height, its format; b: words a line, scale
@compute @workgroup_size(8, 8) fn load(@builtin(global_invocation_id) id: vec3u) {
  if (id.x >= p.a.y * p.b.y || id.y >= p.a.z * p.b.y) { return; }
  let at = p.a.x + in_tiles(id.x / p.b.y, id.y / p.b.y, p.a.y) * size_of(p.a.w);
  let c = decoded(p.a.w, at);
  dst[id.y * p.b.x + id.x] = c.r | (c.g << 8u) | (c.b << 16u) | (c.a << 24u);
}
// a depth buffer's, 24 bits a word, or (b.z) its stencil, a byte each. a: where it starts, its width, its height, its
// bytes a pixel; b: words a line, scale
@compute @workgroup_size(8, 8) fn load_depth(@builtin(global_invocation_id) id: vec3u) {
  let line = p.a.y * p.b.y;
  let each = select(1u, 4u, p.b.z != 0u);
  if (id.x * each >= line || id.y >= p.a.z * p.b.y) { return; }
  var word = 0u;
  for (var k = 0u; k < each; k++) {
    let at = p.a.x + in_tiles((id.x * each + k) / p.b.y, id.y / p.b.y, p.a.y) * p.a.w;
    if (p.b.z != 0u) { word |= byte_at(at + 3u) << (k * 8u); }
    else if (p.a.w == 2u) { let v = half_word(at); word = (v << 8u) | (v >> 8u); }
    else { word = byte_at(at) | (byte_at(at + 1u) << 8u) | (byte_at(at + 2u) << 16u); }
  }
  dst[id.y * p.b.x + id.x] = word;
}
// a display transfer. a: where the input starts, its width, its format, in tiles or not; b: the output's width, height,
// format, in tiles or not; c: input pixels across and down for each, upside down, words
@compute @workgroup_size(64) fn move_picture(@builtin(global_invocation_id) id: vec3u) {
  let i = id.y * 65535u * 64u + id.x;
  if (i >= p.c.w) { return; }
  let size = size_of(p.b.z);
  let origin = size_of(p.a.z);
  var word = 0u;
  var last = 0xFFFFFFFFu;
  var value = 0u;
  for (var k = 0u; k < 4u; k++) {
    let at = i * 4u + k;
    let pixel = at / size;
    if (pixel >= p.b.x * p.b.y) { break; }
    if (pixel != last) {
      last = pixel;
      var place = vec2u(pixel % p.b.x, pixel / p.b.x);
      if (p.b.w != 0u) { place = of_tiles(pixel, p.b.x); }
      if (p.c.z != 0u) { place.y = p.b.y - 1u - place.y; }
      var sum = vec4u(0u);
      for (var dy = 0u; dy < p.c.y; dy++) {
        for (var dx = 0u; dx < p.c.x; dx++) {
          let x = place.x * p.c.x + dx;
          let y = place.y * p.c.y + dy;
          var n = y * p.a.y + x;
          if (p.a.w != 0u) { n = in_tiles(x, y, p.a.y); }
          sum += decoded(p.a.z, p.a.x + n * origin);
        }
      }
      let count = p.c.x * p.c.y;
      value = encoded((sum + vec4u(count / 2u)) / vec4u(count), p.b.z);
    }
    word |= ((value >> ((at % size) * 8u)) & 0xFFu) << (k * 8u);
  }
  dst[i] = word;
}
// move_picture by whole pixels, with shifts for divisions: a thread for each group of output pixels whose bytes fill words
// (Renderer::transfer_late: the output's sides a multiple of the group's)
fn moved(x: u32, y: u32) -> u32 {
  let origin = size_of(p.a.z);
  let line = select(y, p.b.y - 1u - y, p.c.z != 0u);
  var sum = vec4u(0u);
  for (var dy = 0u; dy < p.c.y; dy++) {
    for (var dx = 0u; dx < p.c.x; dx++) {
      let sx = x * p.c.x + dx;
      let sy = line * p.c.y + dy;
      var n = sy * p.a.y + sx;
      if (p.a.w != 0u) { n = in_tiles(sx, sy, p.a.y); }
      sum += decoded(p.a.z, p.a.x + n * origin);
    }
  }
  let shift = (p.c.x >> 1u) + (p.c.y >> 1u);
  return encoded((sum + vec4u((1u << shift) >> 1u)) >> vec4u(shift), p.b.z);
}
fn out_place(x: u32, y: u32) -> u32 {
  if (p.b.w == 0u) { return y * p.b.x + x; }
  return in_tiles(x, y, p.b.x);
}
@compute @workgroup_size(8, 8) fn move_pixels(@builtin(global_invocation_id) id: vec3u) {
  let format = p.b.z;
  let tiles = p.b.w != 0u;
  if (format == 0u) {
    if (id.x >= p.b.x || id.y >= p.b.y) { return; }
    dst[out_place(id.x, id.y)] = moved(id.x, id.y);
  } else if (format == 1u) {
    let x = id.x * select(4u, 2u, tiles);
    let y = id.y * select(1u, 2u, tiles);
    if (x >= p.b.x || y >= p.b.y) { return; }
    let x2 = select(x + 2u, x, tiles);
    let y2 = select(y, y + 1u, tiles);
    let x3 = select(x + 3u, x + 1u, tiles);
    let v0 = moved(x, y);
    let v1 = moved(x + 1u, y);
    let v2 = moved(x2, y2);
    let v3 = moved(x3, y2);
    let at = out_place(x, y) / 4u * 3u;
    dst[at] = v0 | (v1 << 24u);
    dst[at + 1u] = (v1 >> 8u) | (v2 << 16u);
    dst[at + 2u] = (v2 >> 16u) | (v3 << 8u);
  } else {
    let x = id.x * 2u;
    if (x >= p.b.x || id.y >= p.b.y) { return; }
    dst[out_place(x, id.y) >> 1u] = (moved(x, id.y) & 0xFFFFu) | (moved(x + 1u, id.y) << 16u);
  }
}
// a texture copy. a: where the input starts, its line, what it skips after each, words; b: the output's line and skip
@compute @workgroup_size(64) fn move_lines(@builtin(global_invocation_id) id: vec3u) {
  let i = id.y * 65535u * 64u + id.x;
  if (i >= p.a.w) { return; }
  let at = i * 4u;
  let origin = p.a.x + at + at / p.a.y * p.a.z;
  let to = at + at / p.b.x * p.b.y;
  dst[to >> 2u] = src[origin >> 2u];
}
)";

// a depth buffer, as Renderer::store writes it to memory. p: its width, its words, bytes a pixel, the scale
constexpr const char* kDepthWgsl = R"(
@group(0) @binding(0) var depth: texture_depth_2d;
@group(0) @binding(1) var stencil: texture_2d<u32>;
@group(0) @binding(2) var<storage, read_write> dst: array<u32>;
@group(0) @binding(3) var<uniform> p: vec4u;
@compute @workgroup_size(64) fn main(@builtin(global_invocation_id) id: vec3u) {
  let i = id.y * 65535u * 64u + id.x;
  if (i >= p.y) { return; }
  var word = 0u;
  var last = 0xFFFFFFFFu; // each pixel looked at once
  var value = 0u;
  for (var k = 0u; k < 4u; k++) {
    let at = i * 4u + k;
    let n = at / p.z;
    if (n != last) {
    last = n;
    let tile = n >> 6u;
    let place = vec2u((tile % (p.x >> 3u)) * 8u + ((n & 1u) | ((n >> 1u) & 2u) | ((n >> 2u) & 4u)),
                      (tile / (p.x >> 3u)) * 8u + (((n >> 1u) & 1u) | ((n >> 2u) & 2u) | ((n >> 3u) & 4u))) * p.w;
    let d = clamp(textureLoad(depth, place, 0), 0.0, 1.0);
    if (p.z == 2u) { value = u32(round(d * 65535.0)); }
    else { value = u32(d * 16777215.0) | ((textureLoad(stencil, place, 0).r & 0xFFu) << 24u); }
    }
    word |= ((value >> ((at % p.z) * 8u)) & 0xFFu) << (k * 8u);
  }
  dst[i] = word;
}
// the same by whole pixels, with shifts for divisions: a word of D24S8, two pixels of D16, four of D24 (a square of two
// by two, as tiles lie) in three words
fn value_at(x: u32, y: u32) -> u32 {
  let place = vec2u(x, y) * p.w;
  let d = clamp(textureLoad(depth, place, 0), 0.0, 1.0);
  if (p.z == 2u) { return u32(round(d * 65535.0)); }
  if (p.z == 3u) { return u32(d * 16777215.0); }
  return u32(d * 16777215.0) | ((textureLoad(stencil, place, 0).r & 0xFFu) << 24u);
}
fn tiled(x: u32, y: u32) -> u32 {
  let m = (x & 1u) | ((y & 1u) << 1u) | ((x & 2u) << 1u) | ((y & 2u) << 2u) | ((x & 4u) << 2u) | ((y & 4u) << 3u);
  return ((y >> 3u) * (p.x >> 3u) + (x >> 3u)) * 64u + m;
}
@compute @workgroup_size(8, 8) fn by_pixels(@builtin(global_invocation_id) id: vec3u) {
  let height = p.y * 4u / (p.x * p.z);
  if (p.z == 4u) {
    if (id.x >= p.x || id.y >= height) { return; }
    dst[tiled(id.x, id.y)] = value_at(id.x, id.y);
  } else if (p.z == 2u) {
    let x = id.x * 2u;
    if (x >= p.x || id.y >= height) { return; }
    dst[tiled(x, id.y) >> 1u] = value_at(x, id.y) | (value_at(x + 1u, id.y) << 16u);
  } else {
    let x = id.x * 2u;
    let y = id.y * 2u;
    if (x >= p.x || y >= height) { return; }
    let v0 = value_at(x, y);
    let v1 = value_at(x + 1u, y);
    let v2 = value_at(x, y + 1u);
    let v3 = value_at(x + 1u, y + 1u);
    let at = tiled(x, y) / 4u * 3u;
    dst[at] = v0 | (v1 << 24u);
    dst[at + 1u] = (v1 >> 8u) | (v2 << 16u);
    dst[at + 2u] = (v2 >> 16u) | (v3 << 8u);
  }
}
)";

wgpu::Buffer room(gpu::Context& gpu, uint64_t bytes) {
  wgpu::BufferDescriptor bd{};
  bd.size = bytes, bd.usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopySrc | wgpu::BufferUsage::CopyDst;
  return gpu.stock.take(gpu, bd);
}

} // namespace

bool Was::checked() {
  static const bool on = std::getenv("PN_CHECK_WATCH") != nullptr;
  return on;
}
void Was::missed(const char* what) {
  static int told = 0;
  if (told++ < 50) std::fprintf(stderr, "[picanative] a write the host did not tell of: %s\n", what);
}

Was Renderer::as_it_is(uint32_t address, uint32_t size) {
  const uint8_t* now = memory_.map(address, size);
  if (now && on_watch && on_watch(address, size)) return Was::watched(now, size);
  return now ? Was(now, size) : Was();
}

// memory's pages, FCRAM's (256 MB at most) then VRAM's; none past the end
static uint32_t page_of(uint32_t address) {
  constexpr uint32_t kFcram = 0x20000000, kFcramSize = 0x10000000, kVram = 0x18000000, kVramSize = 0x600000;
  if (address - kFcram < kFcramSize) return (address - kFcram) >> 12;
  if (address - kVram < kVramSize) return (kFcramSize + address - kVram) >> 12;
  return UINT32_MAX;
}

void Renderer::wrote(uint32_t address, uint32_t size) {
  if (!on_watch || !size) return;
  const uint32_t first = page_of(address), last = page_of(address + size - 1);
  if (first == UINT32_MAX || last == UINT32_MAX) return; // (not asked about: stamp)
  if (own_writes_.empty()) own_writes_.resize((0x10000000 + 0x600000) >> 12);
  ++own_write_;
  std::fill(own_writes_.begin() + first, own_writes_.begin() + last + 1, own_write_);
}

Renderer::Stamp Renderer::stamp(uint32_t address, uint32_t size) {
  Stamp s;
  if (!on_watch || !size) return s;
  const uint32_t first = page_of(address), last = page_of(address + size - 1);
  if (first == UINT32_MAX || last == UINT32_MAX) return s;
  s.host = on_watch(address, size);
  if (s.host && !own_writes_.empty()) s.own = *std::max_element(own_writes_.begin() + first, own_writes_.begin() + last + 1);
  return s;
}

bool Renderer::late_can() const {
  static const bool never = std::getenv("PN_NO_LATE") != nullptr;
  return cached_ && !never;
}

// something the GPU made is what a range holds, and memory does not have it
bool Renderer::late_in(uint32_t address, uint32_t size) const {
  for (const Delivery& d : deliveries_)
    if (overlap(address, size, d.address, d.size)) return true;
  for (const auto& [key, s] : surfaces_)
    if (s->drawn && overlap(address, size, s->address, s->bytes())) return true;
  return false;
}

// The deliveries over a range that is about to be written whole, less that range: what is left of each still to come.
// False, and nothing done, when one cannot be cut there
bool Renderer::cut(uint32_t address, uint32_t size) {
  if (address % 4 || size % 4) return false;
  for (const Delivery& d : deliveries_)
    if (overlap(address, size, d.address, d.size) && (d.address % 4 || d.before.size() != d.size)) return false;
  std::vector<Delivery> left;
  for (size_t i = 0; i < deliveries_.size();) {
    Delivery& d = deliveries_[i];
    if (!overlap(address, size, d.address, d.size)) {
      ++i;
      continue;
    }
    const uint32_t end = d.address + d.size;
    const size_t told = left.size();
    const auto keep = [&](uint32_t from, uint32_t to) {
      const uint32_t skip = from - d.address;
      left.push_back({from, to - from, d.picture, d.at + skip, {}, {}, d.before.part(skip, to - from)});
    };
    if (d.address < address) keep(d.address, address);
    if (address + size < end) keep(address + size, end);
    if (d.buffer) gpu_.queue.alone([&] { return gpu_.instance.WaitAny(d.mapped, 0); });
    if (on_pending) {
      for (size_t k = told; k < left.size(); ++k) on_pending(left[k].address, left[k].size, true); // first: never without
      on_pending(d.address, d.size, false);
    }
    deliveries_.erase(deliveries_.begin() + static_cast<std::ptrdiff_t>(i));
  }
  for (Delivery& d : left) deliveries_.push_back(std::move(d));
  return true;
}

void Renderer::deliver_later(uint32_t address, uint32_t size, const wgpu::Buffer& buffer, Was* before) {
  if (!cut(address, size)) deliver(address, size);
  if (on_pending) on_pending(address, size, true); // before its memory is taken as known: no write in between goes untold
  deliveries_.push_back({address, size, buffer, 0, {}, {}, before ? std::move(*before) : as_it_is(address, size)});
  if (deliveries_.size() > kDeliveries) deliver(deliveries_.front().address, 1);
}

void Renderer::along(std::function<void(const wgpu::CommandEncoder&)> commands, Surface* reads, bool draws_first) {
  static const bool never = std::getenv("PN_NO_ALONG") != nullptr;
  if (never || between_) {
    if (draws_first) submit({});
    const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
    commands(encoder);
    const wgpu::CommandBuffer finished = encoder.Finish();
    send(finished);
    return;
  }
  PendingDraw op{};
  if (reads) {
    if (!reads->view) reads->view = reads->texture.CreateView();
    op.views[0] = reads->view; // read as a draw reads a texture: what makes it kept, what writes it afterwards waits
  }
  op.op = std::make_shared<const std::function<void(const wgpu::CommandEncoder&)>>(std::move(commands));
  pending_.push_back(std::move(op));
  ++ops_pending_;
}

// what was drawn into a buffer, as its memory will hold it: a delivery. False when only the processor can tell
bool Renderer::store_late(Surface& s) {
  const uint32_t bytes = s.bytes();
  if (s.address % 4 || bytes % 4 || s.width % 8 || s.height % 8 || s.before.size() != bytes) return false;
  const uint8_t* now = memory_.map(s.address, bytes);
  if (!now || !s.before.same(now)) return false; // the game wrote there meanwhile
  wgpu::Buffer out;
  const auto format = static_cast<uint32_t>(s.format);
  const Shown shown{s.width, s.height, format | format << 9 | 1u << 14 | scale_ << 26, bytes / 4};
  static const bool apart = std::getenv("PN_TRANSFER_APART") != nullptr;
  if (s.depth && !between_ && !apart) { // with the draws waiting, as a color buffer's below
    out = room(gpu_, bytes);
    along([this, texture = s.texture, width = s.width, height = s.height, pixel = s.pixel_bytes(), bytes, out](const wgpu::CommandEncoder& encoder) {
      depth_bytes_into(encoder, texture, width, height, pixel, bytes, out);
    }, &s);
  } else if (s.depth) {
    submit({}); // the draws into it first
    const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
    out = depth_bytes(encoder, s);
    if (between_) keep_stored(s, shown, out);
    const wgpu::CommandBuffer commands = encoder.Finish();
    send(commands);
  } else {
    out = transferred_buffer(shown);
    if (between_) keep_stored(s, shown, out);
    along([this, from = s.texture, shown, out](const wgpu::CommandEncoder& encoder) { transferred_into(encoder, from, shown, out); }, &s);
  }
  s.drawn = false;
  deliver_later(s.address, bytes, out, &s.before);
  if (s.pending && on_pending) on_pending(s.address, bytes, false); // the delivery is, by now
  s.pending = false;
  s.before.clear();
  ++stats_.stores_late;
  return true;
}

// The bytes a range holds now, on the GPU, from `at` on in the buffer returned; own: one nothing else reads, to write
// into. Null when only the processor can tell
wgpu::Buffer Renderer::gathered(uint32_t address, uint32_t size, uint32_t& at, bool own) {
  at = 0;
  const uint8_t* now = memory_.map(address, size);
  if (!now || address % 4 || size % 4 || size == 0) return nullptr;
  std::vector<Surface*> drawn;
  for (auto& [key, s] : surfaces_)
    if (s->drawn && overlap(address, size, s->address, s->bytes())) drawn.push_back(s.get());
  for (size_t i = 0; i < drawn.size(); ++i)
    for (size_t j = 0; j < i; ++j)
      if (overlap(drawn[i]->address, drawn[i]->bytes(), drawn[j]->address, drawn[j]->bytes())) return nullptr;
  for (Surface* s : drawn)
    if (!store_late(*s)) return nullptr;
  bool all = true;     // memory has some of it
  uint32_t still = 0;  // what it does not have yet, in bytes: no two deliveries are over the same ones (cut)
  for (const Delivery& d : deliveries_) {
    if (!overlap(address, size, d.address, d.size)) continue;
    const uint32_t from = std::max(address, d.address), to = std::min(address + size, d.address + d.size);
    if (d.address % 4 || d.size % 4 || d.before.size() != d.size || !d.before.same(now + (from - address), from - d.address, to - from)) return nullptr;
    still += to - from;
    if (from == address && to == address + size) all = false, at = d.at + (address - d.address);
    if (!all && !own) return d.picture;
  }
  if (still == size) all = false; // nothing of memory's to send: a screen put together from two parts
  at = 0;
  struct Part { wgpu::Buffer from; uint64_t at, to, size; };
  std::vector<Part> parts; // copied into it, in this order
  wgpu::Buffer out;
  if (all && !between_) {
    out = make_buffer(gpu_, now, size, wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopySrc);
  } else {
    out = room(gpu_, size);
    if (all) { // memory's part kept as it was, for the same to be done again
      const wgpu::Buffer first = make_buffer(gpu_, now, size, wgpu::BufferUsage::CopySrc);
      parts.push_back({first, 0, 0, size});
      keep_copied(first, 0, out, 0, size);
    }
  }
  for (const Delivery& d : deliveries_) {
    if (!overlap(address, size, d.address, d.size)) continue;
    const uint32_t from = std::max(address, d.address), to = std::min(address + size, d.address + d.size);
    parts.push_back({d.picture, d.at + (from - d.address), from - address, (to - from + 3) & ~3u});
    if (between_) keep_copied(d.picture, d.at + (from - d.address), out, from - address, (to - from + 3) & ~3u);
  }
  if (!parts.empty())
    along([parts = std::move(parts), out](const wgpu::CommandEncoder& encoder) {
      for (const Part& p : parts) encoder.CopyBufferToBuffer(p.from, p.at, out, p.to, p.size);
    }, nullptr, false);
  return out;
}

void Renderer::move_bytes(const wgpu::CommandEncoder& encoder, int what, const wgpu::Buffer& from, const wgpu::Buffer& to, const uint32_t (&parameters)[12], uint32_t across, uint32_t down) {
  static constexpr const char* kEntries[5] = {"load", "move_picture", "move_lines", "load_depth", "move_pixels"};
  if (!bytes_pipelines_[what]) {
    if (!bytes_module_) bytes_module_ = shader_module(gpu_, kBytesWgsl);
    wgpu::ComputePipelineDescriptor cd{};
    cd.compute.module = bytes_module_, cd.compute.entryPoint = kEntries[what];
    bytes_pipelines_[what] = gpu_.device.CreateComputePipeline(&cd);
  }
  wgpu::BindGroupEntry e[3] = {};
  e[0].binding = 0, e[0].buffer = from;
  e[1].binding = 1, e[1].buffer = to;
  e[2].binding = 2, e[2].buffer = constants(parameters, sizeof parameters), e[2].size = sizeof parameters;
  wgpu::BindGroupDescriptor group{};
  group.layout = bytes_pipelines_[what].GetBindGroupLayout(0);
  group.entryCount = 3, group.entries = e;
  const wgpu::ComputePassEncoder pass = compute_pass(encoder, 5);
  pass.SetPipeline(bytes_pipelines_[what]);
  pass.SetBindGroup(0, gpu_.device.CreateBindGroup(&group));
  pass.DispatchWorkgroups(across, down);
  pass.End();
}

wgpu::Buffer Renderer::depth_bytes(const wgpu::CommandEncoder& encoder, Surface& s) {
  const wgpu::Buffer out = room(gpu_, s.bytes());
  depth_bytes_into(encoder, s.texture, s.width, s.height, s.pixel_bytes(), s.bytes(), out);
  return out;
}

void Renderer::depth_bytes_into(const wgpu::CommandEncoder& encoder, const wgpu::Texture& texture, uint32_t width, uint32_t height, uint32_t pixel,
                                uint32_t size, const wgpu::Buffer& out) {
  if (!depth_pipeline_) {
    wgpu::ComputePipelineDescriptor cd{};
    cd.compute.module = shader_module(gpu_, kDepthWgsl), cd.compute.entryPoint = "main";
    depth_pipeline_ = gpu_.device.CreateComputePipeline(&cd);
    cd.compute.entryPoint = "by_pixels";
    depth_pixels_pipeline_ = gpu_.device.CreateComputePipeline(&cd);
  }
  static const bool bytes = std::getenv("PN_TRANSFER_BYTES") != nullptr;
  const bool by_pixels = !bytes && width % 8 == 0 && height % 8 == 0 && size == width * height * pixel;
  const wgpu::ComputePipeline& pipeline = by_pixels ? depth_pixels_pipeline_ : depth_pipeline_;
  const uint32_t words = size / 4, groups = (words + 63) / 64, p[4] = {width, words, pixel, scale_};
  wgpu::TextureViewDescriptor depth{}, stencil{};
  depth.aspect = wgpu::TextureAspect::DepthOnly, stencil.aspect = wgpu::TextureAspect::StencilOnly;
  wgpu::BindGroupEntry e[4] = {};
  e[0].binding = 0, e[0].textureView = texture.CreateView(&depth);
  e[1].binding = 1, e[1].textureView = texture.CreateView(&stencil);
  e[2].binding = 2, e[2].buffer = out;
  e[3].binding = 3, e[3].buffer = constants(p, sizeof p), e[3].size = sizeof p;
  wgpu::BindGroupDescriptor group{};
  group.layout = pipeline.GetBindGroupLayout(0);
  group.entryCount = 4, group.entries = e;
  const wgpu::ComputePassEncoder pass = compute_pass(encoder, 6);
  pass.SetPipeline(pipeline);
  pass.SetBindGroup(0, gpu_.device.CreateBindGroup(&group));
  if (by_pixels) pass.DispatchWorkgroups((width / (pixel == 4 ? 1 : 2) + 7) / 8, (height / (pixel == 3 ? 2 : 1) + 7) / 8);
  else pass.DispatchWorkgroups(std::min(groups, 65535u), (groups + 65534) / 65535);
  pass.End();
}

// what the screen shows, when memory does not have it yet and no one transfer made it: put together on the GPU
wgpu::Buffer Renderer::picture_late(uint32_t address, uint32_t size) {
  size = (size + 3) & ~3u;
  if (!late_can() || !late_in(address, size)) return nullptr;
  uint32_t at = 0;
  const wgpu::Buffer out = gathered(address, size, at, true);
  if (out) ++stats_.pictures_late;
  flush_ops(); // read by the window at once
  return out;
}

void Renderer::depth_from(Surface& s, const wgpu::Buffer& from, uint32_t at) {
  submit({}); // the draws that read or make it as it was
  const uint32_t w = s.width * scale_, h = s.height * scale_, row = align_up(w, 256), bpp = s.pixel_bytes();
  const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
  const wgpu::Buffer words = room(gpu_, uint64_t{w} * h * 4), stencil = room(gpu_, uint64_t{row} * h);
  move_bytes(encoder, 3, from, words, {at, s.width, s.height, bpp, w, scale_}, (w + 7) / 8, (h + 7) / 8);
  if (bpp == 4) move_bytes(encoder, 3, from, stencil, {at, s.width, s.height, bpp, row / 4, scale_, 1}, (w / 4 + 7) / 8, (h + 7) / 8);
  wgpu::TexelCopyBufferInfo source{};
  source.buffer = stencil, source.layout.bytesPerRow = row, source.layout.rowsPerImage = h;
  wgpu::TexelCopyTextureInfo to{};
  to.texture = s.texture, to.aspect = wgpu::TextureAspect::StencilOnly;
  const wgpu::Extent3D extent{w, h, 1};
  encoder.CopyBufferToTexture(&source, &to, &extent); // without one: zero, as a new buffer is
  const uint32_t size[4] = {w, h, 0, 0};
  wgpu::BindGroupEntry e[2] = {};
  e[0].binding = 0, e[0].buffer = words;
  e[1].binding = 1, e[1].buffer = constants(size, sizeof size), e[1].size = sizeof size;
  wgpu::BindGroupDescriptor group{};
  group.layout = depth_upload_layout_, group.entryCount = 2, group.entries = e;
  wgpu::RenderPassDepthStencilAttachment da{};
  da.view = s.texture.CreateView();
  da.depthLoadOp = wgpu::LoadOp::Clear, da.depthStoreOp = wgpu::StoreOp::Store, da.depthClearValue = 0;
  da.stencilLoadOp = wgpu::LoadOp::Load, da.stencilStoreOp = wgpu::StoreOp::Store;
  wgpu::RenderPassDescriptor rp{};
  rp.depthStencilAttachment = &da;
  const wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&rp);
  pass.SetPipeline(depth_upload_);
  pass.SetBindGroup(0, gpu_.device.CreateBindGroup(&group));
  pass.Draw(3);
  pass.End();
  const wgpu::CommandBuffer commands = encoder.Finish();
  send(commands);
}

void Renderer::color_from(const wgpu::CommandEncoder& encoder, Surface& s, const wgpu::Buffer& from, uint32_t at) {
  const uint32_t w = s.width * scale_, h = s.height * scale_, row = align_up(w * 4, 256);
  const wgpu::Buffer texels = room(gpu_, uint64_t{row} * h);
  move_bytes(encoder, 0, from, texels, {at, s.width, s.height, static_cast<uint32_t>(s.format), row / 4, scale_}, (w + 7) / 8, (h + 7) / 8);
  wgpu::TexelCopyBufferInfo source{};
  source.buffer = texels, source.layout.bytesPerRow = row, source.layout.rowsPerImage = h;
  wgpu::TexelCopyTextureInfo to{};
  to.texture = s.texture;
  const wgpu::Extent3D extent{w, h, 1};
  encoder.CopyBufferToTexture(&source, &to, &extent);
}

// a buffer from what its memory will hold
bool Renderer::load_late(Surface& s) {
  if (!late_can() || s.width % 8 || s.height % 8 || !late_in(s.address, s.bytes())) return false;
  uint32_t at = 0;
  const wgpu::Buffer from = gathered(s.address, s.bytes(), at, false);
  if (!from) return false;
  if (s.depth) {
    depth_from(s, from, at);
    s.loaded = true;
    if (between_) keep_loaded(s);
    ++s.version;
    ++stats_.loads_late;
    return true;
  }
  const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
  color_from(encoder, s, from, at);
  const wgpu::CommandBuffer commands = encoder.Finish();
  send(commands);
  s.loaded = true;
  if (between_) keep_loaded_late(s, from, at);
  ++s.version;
  ++stats_.loads_late;
  return true;
}

// a display transfer whose input memory does not have yet, all of its output written
bool Renderer::transfer_late(uint32_t input, uint32_t output, uint32_t input_dimensions, uint32_t output_dimensions, uint32_t flags, uint32_t input_bytes, uint32_t output_bytes) {
  if (!late_can() || output % 4 || output_bytes % 4 || !late_in(input, input_bytes)) return false;
  const uint32_t downscale = flags >> 24 & 3, sx = downscale == 1 || downscale == 2 ? 2 : 1, sy = downscale == 2 ? 2 : 1;
  const uint32_t in_width = input_dimensions & 0xFFFF, in_height = input_dimensions >> 16;
  const uint32_t width = (output_dimensions & 0xFFFF) / sx, height = (output_dimensions >> 16) / sy;
  const bool in_tiles = !(flags & 2), out_tiles = !in_tiles != ((flags & 0x20) != 0);
  if ((in_tiles && (in_width % 8 || in_height % 8)) || (out_tiles && (width % 8 || height % 8))) return false;
  const uint8_t* now = memory_.map(output, output_bytes);
  uint32_t at = 0;
  const wgpu::Buffer from = now ? gathered(input, input_bytes, at, false) : nullptr;
  if (!from) return false;
  write_back(output, output_bytes, true, true);
  forget_textures(output, output_bytes);
  const wgpu::Buffer out = room(gpu_, output_bytes);
  const uint32_t words = output_bytes / 4, groups = (words + 63) / 64;
  const std::array<uint32_t, 12> parameters{at, in_width, static_cast<uint32_t>(transfer_format(flags >> 8)), in_tiles, width, height, static_cast<uint32_t>(transfer_format(flags >> 12)), out_tiles, sx, sy, flags & 1, words};
  // by whole pixels when the output is made of whole groups of them (PN_TRANSFER_BYTES=1: not)
  static const bool bytes = std::getenv("PN_TRANSFER_BYTES") != nullptr;
  const uint32_t out_format = parameters[6], gx = out_format == 0 ? 1 : out_format == 1 ? (out_tiles ? 2 : 4) : 2, gy = out_format == 1 && out_tiles ? 2 : 1;
  const uint32_t out_bpp = out_format == 0 ? 4 : out_format == 1 ? 3 : 2;
  const bool by_pixels = !bytes && out_format <= 4 && width % gx == 0 && height % gy == 0 && uint64_t{width} * height * out_bpp == output_bytes;
  const int what = by_pixels ? 4 : 1;
  const uint32_t across = by_pixels ? (width / gx + 7) / 8 : std::min(groups, 65535u), down = by_pixels ? (height / gy + 7) / 8 : (groups + 65534) / 65535;
  along([this, from, out, parameters, what, across, down](const wgpu::CommandEncoder& encoder) {
    uint32_t p[12];
    std::copy(parameters.begin(), parameters.end(), p);
    move_bytes(encoder, what, from, out, p, across, down);
  }, nullptr, false);
  if (between_) {
    uint32_t p[12];
    std::copy(parameters.begin(), parameters.end(), p);
    keep_bytes(what, from, out, p, across, down);
  }
  deliver_later(output, output_bytes, out);
  if (!out_tiles) pictures_.push_back({output, output_bytes, out, nullptr, false}); // to be shown from there
  if (between_) keep_written(output, output_bytes, output_bytes);
  ++stats_.transfers_late;
  return true;
}

// a texture copy from, or into the lines of, what memory does not have yet
bool Renderer::copy_late(uint32_t input, uint32_t output, uint32_t size, uint32_t input_gap, uint32_t output_gap) {
  if (!late_can() || size % 4 || input % 4 || output % 4) return false;
  uint32_t in_line = (input_gap & 0xFFFF) * 16, in_skip = (input_gap >> 16) * 16;
  uint32_t out_line = (output_gap & 0xFFFF) * 16, out_skip = (output_gap >> 16) * 16;
  if (!in_line || !out_line) in_line = out_line = size, in_skip = out_skip = 0;
  const auto span = [&](uint32_t line, uint32_t skip) { return size + (size - 1) / line * skip; };
  const uint32_t in_span = span(in_line, in_skip), out_span = span(out_line, out_skip);
  if (overlap(input, in_span, output, out_span) || !(late_in(input, in_span) || (out_span != size && late_in(output, out_span)))) return false;
  const uint8_t* now = memory_.map(output, out_span);
  uint32_t at = 0, start = 0;
  const wgpu::Buffer from = now ? gathered(input, in_span, at, false) : nullptr;
  if (!from) return false;
  const wgpu::Buffer out = out_span == size ? room(gpu_, size) : gathered(output, out_span, start, true);
  if (!out) return false;
  write_back(output, out_span, true, true);
  forget_textures(output, out_span);
  const uint32_t words = size / 4, groups = (words + 63) / 64;
  const std::array<uint32_t, 12> parameters{at, in_line, in_skip, words, out_line, out_skip};
  along([this, from, out, parameters, groups](const wgpu::CommandEncoder& encoder) {
    uint32_t p[12];
    std::copy(parameters.begin(), parameters.end(), p);
    move_bytes(encoder, 2, from, out, p, std::min(groups, 65535u), (groups + 65534) / 65535);
  }, nullptr, false);
  if (between_) {
    uint32_t p[12];
    std::copy(parameters.begin(), parameters.end(), p);
    keep_bytes(2, from, out, p, std::min(groups, 65535u), (groups + 65534) / 65535);
  }
  deliver_later(output, out_span, out);
  if (between_) keep_written(output, out_span, size);
  ++stats_.copies_late;
  // PN_LOG_SLOW: the first kinds of copy done this way, as a problem report shows them
  static const bool told = std::getenv("PN_LOG_SLOW") != nullptr;
  if (told) {
    static std::set<std::tuple<uint32_t, uint32_t, uint32_t>> kinds;
    if (kinds.size() < 40 && kinds.insert({input, output, size}).second)
      std::fprintf(stderr, "[picanative] copy %08x to %08x, %u bytes, gaps %08x %08x, without a wait (copy %llu)\n", input, output, size, input_gap,
                   output_gap, static_cast<unsigned long long>(stats_.copies_late));
  }
  return true;
}

} // namespace picanative
