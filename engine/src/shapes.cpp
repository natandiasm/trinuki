// The vertex arrays that stay on the GPU from one picture to the next.
//
// A game keeps its models in memory and names them again in every picture. Copied into each submit they were most of what
// went to the GPU, 6 to 8 MB a picture in a game with rich scenes, 98 % of it the same as the time before. An array seen
// twice with the same content is put in a buffer here and only looked at (hashed) from then on. One that changes is copied
// as ever, and not looked at for a while when it keeps changing. The buffer is only added to: what is in it is never
// written over, so draws waiting, on their way or kept (between.cpp) can go on reading it; full, a new one takes its place.
#include "renderer_parts.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace picanative {

namespace {

constexpr uint32_t kFirst = 4u << 20;

// Not the textures' hash: there two words with only their highest bit flipped can undo each other, and in vertices that
// bit is a sign
uint64_t hash_shape(const uint8_t* data, size_t size) {
  constexpr uint64_t kTimes = 0x9E3779B185EBCA87ull;
  uint64_t lane[4] = {size, 0x9E3779B97F4A7C15ull, 0xBF58476D1CE4E5B9ull, 0x94D049BB133111EBull};
  size_t i = 0;
  for (; i + 32 <= size; i += 32) {
    uint64_t w[4];
    std::memcpy(w, data + i, 32);
    for (int k = 0; k < 4; ++k) lane[k] = std::rotl(lane[k] ^ w[k], 29) * kTimes;
  }
  for (int k = 0; i < size; i += 4, k = (k + 1) & 3) { // whole words: arena_copy's rounding
    uint32_t w;
    std::memcpy(&w, data + i, 4);
    lane[k] = std::rotl(lane[k] ^ w, 29) * kTimes;
  }
  uint64_t hash = 0;
  for (const uint64_t l : lane) hash = std::rotl(hash ^ l ^ (l >> 32), 27) * kTimes;
  return hash ^ (hash >> 29);
}

} // namespace

// An array's vertices one after the other, each on 4 bytes: a game packs them (22 bytes, 70), and the vertex stage then
// read two words and shifted them for each it needed, a fifth of its work
uint32_t Vertices::apart() const { return stride % 4 == 0 ? stride : align_up(each, 4); }
uint32_t Vertices::spread_size() const { return align_up((count - 1) * apart() + each, 4); }
void Vertices::spread(const uint8_t* from, uint8_t* to) const {
  if (stride % 4 == 0) { std::memcpy(to, from, size()); return; }
  for (uint32_t i = 0; i < count; ++i, from += stride, to += apart()) std::memcpy(to, from, each);
}

// where an array is in the shapes' buffer, or UINT32_MAX: to be copied into the arena
uint32_t Renderer::shape_at(const Vertices& of) {
  static const bool off = std::getenv("PN_NO_SHAPES") != nullptr;
  if (off) return UINT32_MAX;
  const uint32_t aligned = of.address & ~3u, lead = of.address - aligned, total = align_up(of.size() + lead, 4);
  Shape& s = shapes_[of];
  shape_found_ = &s;
  if (s.round == round_) return s.at; // memory does not change while a list runs
  if (s.wait > round_) return UINT32_MAX;
  const uint8_t* bytes = memory_.map(aligned, total);
  if (!bytes) return UINT32_MAX;
  const bool first = s.round == 0;
  // the memory of one that stays the same is watched, not read again
  const Stamp now = first || s.changes ? Stamp{} : stamp(aligned, total);
  if (now && now == s.stamp && s.at != UINT32_MAX) {
    if (Was::checked() && hash_shape(bytes, total) != s.hash) Was::missed("vertices");
    return s.round = round_, s.at;
  }
  s.stamp = now;
  s.round = round_;
  const uint64_t hash = hash_shape(bytes, total);
  if (first || hash != s.hash) {
    s.stamp = {}, s.hash = hash, s.at = UINT32_MAX, s.boxes.clear();
    if (!first && ++s.changes >= 4) s.changes = 3, s.wait = round_ + 200;
    return UINT32_MAX;
  }
  s.changes = 0;
  if (s.at != UINT32_MAX) return s.at;
  const uint32_t at = shapes_sent_ + static_cast<uint32_t>(shapes_added_.size()), room = align_up(of.spread_size(), 16);
  if (!shapes_size_) shapes_size_ = kFirst, shapes_since_ = round_;
  if (at + room > shapes_size_ || shapes_.size() > 1u << 15) return shapes_full_ = true, UINT32_MAX;
  shapes_added_.resize(shapes_added_.size() + room, 0);
  of.spread(bytes + lead, shapes_added_.data() + shapes_added_.size() - room);
  return s.at = at;
}

// of the array shape_at was just asked for, one of the kept ones
const Renderer::Shape::Box* Renderer::box_of(const Vertices& of, uint32_t offset, uint32_t type, uint32_t count) {
  Shape& s = *shape_found_;
  const uint32_t field = offset << 8 | type << 4 | count;
  for (const Shape::Box& b : s.boxes)
    if (b.field == field) return b.there ? &b : nullptr;
  Shape::Box& box = s.boxes.emplace_back();
  box.field = field;
  const uint8_t* from = memory_.map(of.address, of.size());
  if (!from || !of.count) return nullptr;
  for (uint32_t k = 0; k < 4; ++k) box.low[k] = box.high[k] = k == 3 ? 1.0f : 0.0f; // the parts it does not have
  from += offset;
  for (uint32_t i = 0; i < of.count; ++i, from += of.stride)
    for (uint32_t k = 0; k < count; ++k) {
      float v = 0;
      if (int16_t w; type == vertex::Float) std::memcpy(&v, from + k * 4, 4);
      else if (type == vertex::Short) std::memcpy(&w, from + k * 2, 2), v = w;
      else v = type == vertex::Byte ? static_cast<int8_t>(from[k]) : from[k];
      if (!std::isfinite(v)) return nullptr;
      if (i == 0) box.low[k] = box.high[k] = v;
      else box.low[k] = std::min(box.low[k], v), box.high[k] = std::max(box.high[k], v);
    }
  box.there = true;
  return &box;
}

void Renderer::send_shapes() {
  if (shapes_added_.empty()) return;
  if (!shapes_buffer_) {
    wgpu::BufferDescriptor bd{};
    bd.size = shapes_size_;
    bd.usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopyDst;
    shapes_buffer_ = gpu_.device.CreateBuffer(&bd);
  }
  gpu_.queue.unused().WriteBuffer(shapes_buffer_, shapes_sent_, shapes_added_.data(), shapes_added_.size());
  shapes_sent_ += static_cast<uint32_t>(shapes_added_.size());
  shapes_added_.clear();
}

// full: a new buffer, larger if this one filled soon (what the game draws with does not fit), up to a share of the memory
void Renderer::restart_shapes() {
  const uint32_t most = static_cast<uint32_t>(std::clamp<uint64_t>(device_memory() / 128, 16u << 20, 64u << 20));
  if (round_ - shapes_since_ < 20000) shapes_size_ = std::min(shapes_size_ * 2, std::bit_floor(most));
  shapes_.clear(), shapes_added_.clear();
  shapes_buffer_ = nullptr;
  shapes_sent_ = 0, shapes_since_ = round_, shapes_full_ = false;
}

} // namespace picanative
