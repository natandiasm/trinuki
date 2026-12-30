// Pictures between the game's, for a display faster than the game: the game keeps its own pace, and the last frame's
// draws are run again with their vertex uniforms (cameras, objects, bones) part of the way from the frame before.
// picanative's author describes the idea in ctrnative's docs/PLAN-ZERO-EMULATION.md; its code was not published.
//
// A frame is what the GPU was sent between two transfers to the top screen, less what that screen does not show. It is
// drawn again into surfaces of its own, never the game's. A game that puts its picture together from parts (drawn twice as
// wide in two halves, passed through effects) has what moved them kept as well, and its frame ends with the last part. One that starts from what a surface held before, rather than
// from a clear, cannot be, nor one whose draws are mostly not found in the frame before (another scene): the game's own
// picture is shown then. What the game moves by writing vertices rather than uniforms (2D, particles) moves at its pace.
#include "renderer_parts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <set>

namespace picanative {

void Renderer::keep_frames(bool on) {
  if (on == (between_ != nullptr)) return;
  if (on) submit({}), between_ = std::make_unique<Between>(), between_->cut = true; // the first one is in part unseen
  else between_ = nullptr;
  stand_down();
}

void Renderer::keep_draws(const DrawBuffers& buffers) {
  Between& b = *between_;
  if (b.now.size() >= 64) b.now.clear(), b.cut = true; // nothing shown on the top screen for long
  const size_t draws = pending_.size(), bytes = uniforms_.size();
  const bool made = std::any_of(pending_.begin(), pending_.end(), [](const PendingDraw& d) { return d.program != nullptr; });
  b.now.emplace_back(std::move(pending_), buffers, std::move(uniforms_), made ? arena_ : std::vector<uint8_t>());
  // given away with their room: as much again at once, or each grows from nothing, copied every time
  pending_ = {}, uniforms_ = {};
  pending_.reserve(draws + draws / 8), uniforms_.reserve(bytes + bytes / 8);
}

void Renderer::keep_loaded(Surface& s) { between_->loaded.insert(&s); }

void Renderer::keep_move(void* what) {
  Between& b = *between_;
  if (b.now.empty()) b.now.emplace_back(std::vector<PendingDraw>(), DrawBuffers{}, std::vector<uint8_t>(), std::vector<uint8_t>());
  auto& moves = b.now.back().moves;
  if (moves.size() >= 256) moves.clear(), b.cut = true; // nothing shown on the top screen for long
  moves.push_back(std::move(*static_cast<Between::Move*>(what)));
}

void Renderer::keep_stored(Surface& s, const Shown& shown, const wgpu::Buffer& to) {
  Between::Move m{Between::Move::Stored};
  m.surface = &s, m.shown = shown, m.to = to;
  keep_move(&m);
}

void Renderer::keep_bytes(int what, const wgpu::Buffer& from, const wgpu::Buffer& to, const uint32_t (&parameters)[12], uint32_t across, uint32_t down) {
  Between::Move m{Between::Move::Bytes};
  m.from = from, m.to = to, m.what = what, m.across = across, m.down = down;
  std::copy(parameters, parameters + 12, m.parameters.begin());
  keep_move(&m);
}

void Renderer::keep_copied(const wgpu::Buffer& from, uint64_t from_at, const wgpu::Buffer& to, uint64_t to_at, uint64_t size) {
  Between::Move m{Between::Move::Copied};
  m.from = from, m.to = to, m.from_at = from_at, m.to_at = to_at, m.size = size;
  keep_move(&m);
}

void Renderer::keep_loaded_late(Surface& s, const wgpu::Buffer& from, uint32_t at) {
  Between::Move m{Between::Move::Loaded};
  m.surface = &s, m.from = from, m.from_at = at;
  keep_move(&m);
}

void Renderer::shows(uint32_t address, uint32_t stride, uint32_t format) {
  if (!between_) return;
  auto& tops = between_->tops;
  const uint32_t line = 240 * (format == 0 ? 4 : format == 1 ? 3 : 2);
  const auto known = std::find_if(tops.begin(), tops.end(), [&](const Between::Top& t) { return t.address == address && t.stride == stride && t.line == line; });
  if (known != tops.end()) return std::rotate(known, known + 1, tops.end()), void();
  std::erase_if(tops, [&](const Between::Top& t) { return t.address == address; });
  if (tops.size() >= 4) tops.erase(tops.begin());
  tops.push_back({address, stride, line, {}, 0});
}

void Renderer::keep_written(uint32_t address, uint32_t span, uint32_t bytes) {
  for (Between::Top& t : between_->tops) {
    const uint32_t size = t.stride * 400, from = std::max(address, t.address), to = std::min(address + span, t.address + size);
    if (from >= to) continue;
    if (!t.parts.insert({address, span, bytes}).second) t.parts = {{address, span, bytes}}, t.written = 0; // the next picture already
    t.written += uint64_t{bytes} * (to - from) / span;
    if (t.written * 16 < uint64_t{t.line} * 400 * 15) continue; // more of it is to come
    t.parts.clear(), t.written = 0;
    const uint32_t at = t.address;
    if (const wgpu::Buffer made = picture_late(at, size)) {
      std::erase_if(pictures_, [&](const Picture& p) { return p.address == at; });
      pictures_.push_back({at, size, made, nullptr, false}); // to be shown from there
      keep_frame(at, size, nullptr, {}, made);
    }
    return;
  }
}

void Renderer::keep_frame(uint32_t address, uint32_t bytes, Surface* from, const Shown& shown, const wgpu::Buffer& made) {
  Between& b = *between_;
  Between::Frame f;
  f.address = address, f.bytes = bytes, f.shown = shown, f.made = made;
  f.batches = std::move(b.now);
  f.whole = !b.cut;
  b.now.clear(), b.cut = false;
  const std::set<Surface*> loaded = std::move(b.loaded);
  b.loaded.clear();
  f.number = ++stats_.frames_kept;

  std::unordered_map<void*, Surface*> views, converted; // a surface read as a texture, a depth one read as colors
  for (auto& [key, s] : surfaces_) {
    if (s->view) views[s->view.Get()] = s.get();
    if (s->as_color_view) converted[s->as_color_view.Get()] = s.get();
  }
  std::set<Surface*> written;
  for (const Between::Batch& batch : f.batches)
    for (const PendingDraw& d : batch.draws) {
      if (d.color) written.insert(d.color);
      if (d.depth && (d.depth_used || d.clear)) written.insert(d.depth);
    }
  for (const Between::Batch& batch : f.batches)
    for (const Between::Move& m : batch.moves)
      if (m.kind == Between::Move::Loaded) written.insert(m.surface);
  // from the picture back to the clears it starts from: what does not lead to it is left out
  std::set<Surface*> needed;
  std::set<void*> bytes_needed; // buffers: each is made once, so that one of an earlier frame is as it was
  if (from) needed.insert(from);
  else bytes_needed.insert(made.Get());
  size_t draws = 0;
  for (auto batch = f.batches.rbegin(); batch != f.batches.rend(); ++batch) {
    std::vector<Between::Move> moved;
    for (auto m = batch->moves.rbegin(); m != batch->moves.rend(); ++m) {
      if (m->kind == Between::Move::Loaded ? !needed.erase(m->surface) : !bytes_needed.count(m->to.Get())) continue;
      if (m->kind == Between::Move::Stored) needed.insert(m->surface);
      else bytes_needed.insert(m->from.Get());
      moved.push_back(std::move(*m));
    }
    std::reverse(moved.begin(), moved.end());
    batch->moves = std::move(moved);
    std::vector<PendingDraw> kept;
    for (auto d = batch->draws.rbegin(); d != batch->draws.rend(); ++d) {
      if (d->clear) {
        if (needed.erase(d->color ? d->color : d->depth)) kept.push_back(std::move(*d));
        continue;
      }
      if (!needed.count(d->color) && !(d->depth_used && needed.count(d->depth))) continue;
      if (d->depth_upload) f.whole = false; // from memory
      if (d->color) needed.insert(d->color);
      if (d->depth_used && d->depth) needed.insert(d->depth);
      for (const wgpu::TextureView& view : d->views) {
        if (const auto s = views.find(view.Get()); s != views.end()) needed.insert(s->second);
        if (const auto s = converted.find(view.Get()); s != converted.end() && written.count(s->second)) f.whole = false;
      }
      kept.push_back(std::move(*d)), ++draws;
    }
    std::reverse(kept.begin(), kept.end());
    batch->draws = std::move(kept);
  }
  std::erase_if(f.batches, [](const Between::Batch& batch) { return batch.draws.empty() && batch.moves.empty(); });
  for (Surface* s : needed)
    if (written.count(s)) f.whole = false; // not cleared first (one only read, drawn by an earlier frame, is as it was)
  for (Surface* s : written)
    if (loaded.count(s)) f.whole = false;
  if (draws == 0) f.whole = false;

  if (f.whole) {
    ++stats_.frames_whole;
    const auto shadow = [&](Surface* s) {
      auto& slot = b.shadows[s];
      if (!slot) {
        slot = std::make_unique<Surface>();
        slot->address = s->address, slot->width = s->width, slot->height = s->height, slot->depth = s->depth;
        slot->format = s->format, slot->depth_format = s->depth_format;
        wgpu::TextureDescriptor td{};
        td.size = {s->width * scale_, s->height * scale_, 1};
        td.format = s->texture.GetFormat();
        td.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopySrc;
        if (!s->depth) td.usage |= wgpu::TextureUsage::CopyDst; // a shadow map (close_shadow)
        slot->texture = gpu_.device.CreateTexture(&td);
        slot->view = slot->texture.CreateView();
      }
      slot->used = tick_;
      return slot.get();
    };
    if (from) f.from = shadow(from);
    // each draw's counterpart: the same pipeline, vertex count and target, in the same order
    using Key = std::tuple<void*, uint32_t, Surface*>;
    std::map<Key, std::vector<int64_t>> places;
    std::map<Key, size_t> taken;
    const Between::Frame* before = b.frames.empty() || !b.frames.back().whole ? nullptr : &b.frames.back();
    if (before)
      for (size_t i = 0; i < before->batches.size(); ++i)
        for (const PendingDraw& d : before->batches[i].draws)
          if (!d.clear) places[{d.pipeline.Get(), d.vertex_count, d.color}].push_back(static_cast<int64_t>(i) << 32 | d.vs_offset);
    size_t found = 0;
    for (Between::Batch& batch : f.batches) {
      for (Between::Move& m : batch.moves)
        if (m.surface) m.surface = shadow(m.surface);
      for (PendingDraw& d : batch.draws) {
        if (d.color) d.color = shadow(d.color);
        if (d.depth) d.depth = shadow(d.depth);
        for (wgpu::TextureView& view : d.views)
          if (const auto s = views.find(view.Get()); s != views.end() && written.count(s->second)) view = shadow(s->second)->view;
        int64_t place = -1;
        if (!d.clear && before) {
          const Key key{d.pipeline.Get(), d.vertex_count, d.color};
          if (const auto p = places.find(key); p != places.end())
            if (const size_t n = taken[key]++; n < p->second.size()) place = p->second[n], ++found;
        }
        batch.before.push_back(place);
      }
    }
    f.moves = before && before->from == f.from && std::memcmp(&before->shown, &shown, sizeof shown) == 0 && found * 2 >= draws;
  }
  b.frames.push_back(std::move(f));
  if (b.frames.size() > 4) b.frames.pop_front();
}

// Which of its 96 vectors a program reads, from its translation: cu(5) one of them, cu(25 + a.x) those from 25 on, by
// groups of as many as there are such places in a row (a bone's three or four). 0: not read; else its group, those read
// by number all of group 1
const Renderer::Reads& Renderer::reads_of(uint64_t program, const pica::ShaderUnit& unit) {
  const auto [at, added] = reads_.try_emplace(program);
  Reads& out = at->second;
  if (!added) return out;
  const auto known = translations_.find(program);
  const std::string text = known != translations_.end() ? known->second : shadergen::vertex_function(unit, "vsu");
  std::set<int> single, indexed;
  for (size_t i = text.find("cu("); i != std::string::npos; i = text.find("cu(", i + 3)) {
    char* end = nullptr;
    const long n = std::strtol(text.c_str() + i + 3, &end, 10);
    if (end == text.c_str() + i + 3 || n < 0 || n > 95) continue; // (its definition)
    (*end == ')' ? single : indexed).insert(static_cast<int>(n));
  }
  int group = 2;
  for (auto n = indexed.begin(); n != indexed.end();) {
    const int first = *n;
    int size = 0;
    for (; n != indexed.end() && *n == first + size && size < 4; ++n) ++size;
    for (int i = first; i < 96; ++i) out[i] = static_cast<uint8_t>(group + (i - first) / size);
    group += (95 - first) / size + 1;
  }
  for (int n : single) out[n] = 1;
  return out;
}

// A vertex shader's uniforms part of the way from `a` to `b`. Mixed so, a vertex goes straight from where one matrix
// puts it to where the other does. One that jumps (an object put elsewhere, a texture's coordinates starting over, a
// flag) is b's, and so is the rest of its matrix: its group, or the changing ones around it
static void mix(const float* a, const float* b, float part, const std::array<uint8_t, 96>& reads, float* out) {
  enum { Same, Moves, Jumps } how[96];
  for (int i = 0; i < 96; ++i) {
    const float *u = a + i * 4, *v = b + i * 4;
    how[i] = Same;
    if (!reads[i] || std::memcmp(u, v, 16) == 0) continue;
    const auto flag = [](const float* x) {
      return std::all_of(x, x + 4, [](float c) { return c == 0.0f || c == 1.0f; });
    };
    float turned = 0, size = 0;
    for (int k = 0; k < 3; ++k) turned += (v[k] - u[k]) * (v[k] - u[k]), size += std::max(u[k] * u[k], v[k] * v[k]);
    const float moved = std::fabs(v[3] - u[3]), far = std::fabs(u[3]) + std::fabs(v[3]);
    // over about 75 degrees, or its place mostly another
    const bool jumps = !(turned <= 1.5f * size) || !(moved <= 0.5f * far + 8.0f * std::sqrt(size)) || (flag(u) && flag(v));
    how[i] = jumps ? Jumps : Moves;
  }
  const auto follow = [&](int i, int other) {
    if (how[i] == Moves && how[other] == Jumps && reads[i] == reads[other]) how[i] = Jumps;
  };
  for (int i = 1; i < 96; ++i) follow(i, i - 1);
  for (int i = 94; i >= 0; --i) follow(i, i + 1);
  for (int i = 0; i < 96; ++i)
    for (int k = i * 4; k < i * 4 + 4; ++k) out[k] = how[i] == Moves ? a[k] + (b[k] - a[k]) * part : b[k];
}

uint64_t Renderer::frame_at(uint32_t address) const {
  if (between_)
    for (auto f = between_->frames.rbegin(); f != between_->frames.rend(); ++f)
      if (f->address == address) return f->number;
  return 0;
}

bool Renderer::stand_in(uint32_t address, float part) {
  stand_down();
  if (!between_) return false;
  auto& frames = between_->frames;
  size_t at = frames.size();
  while (at > 0 && frames[at - 1].address != address) --at;
  if (at < 2 || !frames[at - 1].moves) return false;
  const Between::Frame &f = frames[at - 1], &before = frames[at - 2];

  const wgpu::CommandEncoder encoder = gpu_.device.CreateCommandEncoder();
  std::unordered_map<void*, wgpu::Buffer> again; // this picture's own of each buffer the frame made
  const auto read = [&](const wgpu::Buffer& b) {
    const auto own = again.find(b.Get());
    return own == again.end() ? b : own->second;
  };
  const auto write = [&](const wgpu::Buffer& b) {
    wgpu::Buffer& own = again[b.Get()];
    if (!own) {
      wgpu::BufferDescriptor bd{};
      bd.size = b.GetSize(), bd.usage = b.GetUsage();
      own = gpu_.device.CreateBuffer(&bd);
    }
    return own;
  };
  const auto move = [&](const Between::Move& m) {
    switch (m.kind) {
      case Between::Move::Stored: again[m.to.Get()] = m.surface->depth ? depth_bytes(encoder, *m.surface) : transferred(encoder, m.surface->texture, m.shown); break;
      case Between::Move::Bytes: {
        uint32_t parameters[12];
        std::copy(m.parameters.begin(), m.parameters.end(), parameters);
        move_bytes(encoder, m.what, read(m.from), write(m.to), parameters, m.across, m.down);
        break;
      }
      case Between::Move::Copied: encoder.CopyBufferToBuffer(read(m.from), m.from_at, write(m.to), m.to_at, m.size); break;
      case Between::Move::Loaded: color_from(encoder, *m.surface, read(m.from), static_cast<uint32_t>(m.from_at)); break;
    }
  };
  for (const Between::Batch& batch : f.batches) {
    if (batch.draws.empty()) {
      for (const Between::Move& m : batch.moves) move(m);
      continue;
    }
    std::vector<PendingDraw> draws = batch.draws;
    std::vector<uint8_t> uniforms = batch.uniforms;
    std::map<std::pair<uint32_t, int64_t>, uint32_t> mixed; // draws that share both blocks share theirs
    for (size_t i = 0; i < draws.size(); ++i) {
      if (batch.before[i] < 0 || !draws[i].reads) continue;
      const auto [place, added] = mixed.try_emplace({draws[i].vs_offset, batch.before[i]}, static_cast<uint32_t>(uniforms.size()));
      if (added) {
        const uint8_t* a = before.batches[static_cast<size_t>(batch.before[i] >> 32)].uniforms.data() + (batch.before[i] & 0xFFFFFFFF);
        const uint8_t* b = batch.uniforms.data() + draws[i].vs_offset;
        float from[96 * 4], to[96 * 4], out[96 * 4];
        std::memcpy(from, a, sizeof from), std::memcpy(to, b, sizeof to);
        mix(from, to, part, *draws[i].reads, out);
        uniforms.resize(uniforms.size() + align_up(kVsUniformsSize, kUniformAlign), 0);
        std::memcpy(uniforms.data() + place->second, batch.uniforms.data() + draws[i].vs_offset, kVsUniformsSize);
        std::memcpy(uniforms.data() + place->second, out, sizeof out);
      }
      draws[i].vs_offset = place->second;
    }
    DrawBuffers buffers = batch.buffers;
    buffers.uniforms = make_buffer(gpu_, uniforms.data(), uniforms.size(), wgpu::BufferUsage::Uniform);
    buffers.arena_data = batch.arena.data(), buffers.uniform_data = uniforms.data();
    encode_draws(encoder, draws, buffers);
    for (const Between::Move& m : batch.moves) move(m);
  }
  const wgpu::Buffer out = f.from ? transferred(encoder, f.from->texture, f.shown) : read(f.made);
  const wgpu::CommandBuffer commands = encoder.Finish();
  gpu_.queue.Submit(1, &commands);
  stand_in_ = {f.address, f.bytes, out, scale_ > 1 && f.from ? transferred_scaled(f.from->texture, f.shown) : nullptr, (f.shown.how >> 8 & 1) != 0};
  ++stats_.between;
  return true;
}

} // namespace picanative
