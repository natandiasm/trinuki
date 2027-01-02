#include "picanative/commands.hpp"

#include <bit>

namespace picanative::gpu {

void List::putf(float v) { words.push_back(std::bit_cast<uint32_t>(v)); }

Group Pass::group(const wgpu::BindGroupDescriptor& d) const {
  List& l = *list_;
  l.made.push_back({d.layout, static_cast<uint32_t>(l.entries.size()), static_cast<uint32_t>(d.entryCount), nullptr});
  l.entries.insert(l.entries.end(), d.entries, d.entries + d.entryCount);
  return {static_cast<uint32_t>(l.made.size() - 1)};
}

void Pass::SetPipeline(const wgpu::RenderPipeline& p) const {
  list_->put(List::kRenderPipeline), list_->words.push_back(static_cast<uint32_t>(list_->render.size())), list_->render.push_back(p);
}
void Pass::SetPipeline(const wgpu::ComputePipeline& p) const {
  list_->put(List::kComputePipeline), list_->words.push_back(static_cast<uint32_t>(list_->compute.size())), list_->compute.push_back(p);
}
void Pass::SetBindGroup(uint32_t index, const wgpu::BindGroup& g, size_t count, const uint32_t* offsets) const {
  auto& w = list_->words;
  w.insert(w.end(), {List::kGroup, static_cast<uint32_t>(list_->groups.size()), index, static_cast<uint32_t>(count)});
  w.insert(w.end(), offsets, offsets + count);
  list_->groups.push_back(g);
}
void Pass::SetBindGroup(uint32_t index, Group g, size_t count, const uint32_t* offsets) const {
  auto& w = list_->words;
  w.insert(w.end(), {List::kMadeGroup, g.at, index, static_cast<uint32_t>(count)});
  w.insert(w.end(), offsets, offsets + count);
}
void Pass::SetVertexBuffer(uint32_t slot, const wgpu::Buffer& b, uint64_t offset, uint64_t size) const {
  list_->put(List::kVertexBuffer), list_->words.push_back(list_->keep(b)), list_->words.push_back(slot), list_->put64(offset), list_->put64(size);
}
void Pass::SetIndexBuffer(const wgpu::Buffer& b, wgpu::IndexFormat format) const {
  list_->put(List::kIndexBuffer), list_->words.push_back(list_->keep(b)), list_->words.push_back(static_cast<uint32_t>(format));
}
void Pass::SetViewport(float x, float y, float w, float h, float from, float to) const {
  list_->put(List::kViewport);
  for (const float v : {x, y, w, h, from, to}) list_->putf(v);
}
void Pass::SetScissorRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) const { list_->words.insert(list_->words.end(), {List::kScissor, x, y, w, h}); }
void Pass::SetStencilReference(uint32_t reference) const { list_->words.insert(list_->words.end(), {List::kStencil, reference}); }
void Pass::SetBlendConstant(const wgpu::Color* c) const {
  list_->put(List::kBlend);
  for (const double v : {c->r, c->g, c->b, c->a}) list_->put64(std::bit_cast<uint64_t>(v));
}
void Pass::Draw(uint32_t vertices, uint32_t instances) const { list_->words.insert(list_->words.end(), {List::kDraw, vertices, instances}); }
void Pass::DrawIndexed(uint32_t indices, uint32_t instances, uint32_t first) const {
  list_->words.insert(list_->words.end(), {List::kDrawIndexed, indices, instances, first});
}
void Pass::DispatchWorkgroups(uint32_t x, uint32_t y) const { list_->words.insert(list_->words.end(), {List::kDispatch, x, y}); }
void Pass::End() const { list_->put(List::kEnd); }

Pass Encoder::BeginRenderPass(const wgpu::RenderPassDescriptor* d, const wgpu::Texture& whole) const {
  List::Begin b;
  if (d->colorAttachmentCount) b.color = d->colorAttachments[0];
  if (d->depthStencilAttachment) b.depth = *d->depthStencilAttachment;
  if (d->timestampWrites) b.times = *d->timestampWrites;
  b.whole = whole;
  list_->put(List::kRenderPass), list_->words.push_back(static_cast<uint32_t>(list_->passes.size())), list_->passes.push_back(std::move(b));
  return Pass(list_);
}
Pass Encoder::BeginComputePass(const wgpu::ComputePassDescriptor* d) const {
  List::Begin b;
  if (d && d->timestampWrites) b.times = *d->timestampWrites;
  list_->put(List::kComputePass), list_->words.push_back(static_cast<uint32_t>(list_->passes.size())), list_->passes.push_back(std::move(b));
  return Pass(list_);
}
void Encoder::CopyBufferToBuffer(const wgpu::Buffer& from, uint64_t at, const wgpu::Buffer& to, uint64_t to_at, uint64_t size) const {
  list_->put(List::kBufferToBuffer), list_->words.push_back(list_->keep(from)), list_->words.push_back(list_->keep(to));
  list_->put64(at), list_->put64(to_at), list_->put64(size);
}
void Encoder::CopyTextureToTexture(const wgpu::TexelCopyTextureInfo* from, const wgpu::TexelCopyTextureInfo* to, const wgpu::Extent3D* extent) const {
  list_->put(List::kTextureToTexture), list_->words.push_back(static_cast<uint32_t>(list_->copies.size()));
  list_->copies.push_back({*from, *to, {}, *extent});
}
void Encoder::CopyBufferToTexture(const wgpu::TexelCopyBufferInfo* from, const wgpu::TexelCopyTextureInfo* to, const wgpu::Extent3D* extent) const {
  list_->put(List::kBufferToTexture), list_->words.push_back(static_cast<uint32_t>(list_->copies.size()));
  list_->copies.push_back({{}, *to, *from, *extent});
}
void Encoder::CopyTextureToBuffer(const wgpu::TexelCopyTextureInfo* from, const wgpu::TexelCopyBufferInfo* to, const wgpu::Extent3D* extent) const {
  list_->put(List::kTextureToBuffer), list_->words.push_back(static_cast<uint32_t>(list_->copies.size()));
  list_->copies.push_back({*from, {}, *to, *extent});
}
void Encoder::ResolveQuerySet(const wgpu::QuerySet& q, uint32_t first, uint32_t count, const wgpu::Buffer& to, uint64_t at) const {
  list_->words.insert(list_->words.end(), {List::kResolve, static_cast<uint32_t>(list_->queries.size()), first, count, list_->keep(to)});
  list_->put64(at), list_->queries.push_back(q);
}

void List::uses(std::unordered_set<void*>& out) const {
  for (const wgpu::Buffer& b : buffers) out.insert(b.Get());
  for (const wgpu::BindGroupEntry& e : entries)
    if (e.buffer) out.insert(e.buffer.Get());
  for (const Copy& c : copies)
    if (c.buffer.buffer) out.insert(c.buffer.buffer.Get());
}

void List::replay(const wgpu::Device& device, const wgpu::CommandEncoder& encoder) {
  wgpu::RenderPassEncoder draw;
  wgpu::ComputePassEncoder work;
  const uint32_t* w = words.data();
  const uint32_t* const end = w + words.size();
  const auto next = [&] { return *w++; };
  const auto next64 = [&] { const uint64_t low = next(); return low | uint64_t{next()} << 32; };
  const auto nextf = [&] { return std::bit_cast<float>(next()); };
  const auto set = [&](const wgpu::BindGroup& g) {
    const uint32_t index = next(), count = next();
    if (draw) draw.SetBindGroup(index, g, count, w);
    else work.SetBindGroup(index, g, count, w);
    w += count;
  };
  while (w < end) switch (next()) {
    case kRenderPass: {
      Begin& b = passes[next()];
      wgpu::RenderPassDescriptor d{};
      if (b.color && b.whole) b.color->view = b.whole.CreateView();
      d.colorAttachmentCount = b.color ? 1 : 0, d.colorAttachments = b.color ? &*b.color : nullptr;
      d.depthStencilAttachment = b.depth ? &*b.depth : nullptr;
      d.timestampWrites = b.times ? &*b.times : nullptr;
      draw = encoder.BeginRenderPass(&d);
      break;
    }
    case kComputePass: {
      const Begin& b = passes[next()];
      wgpu::ComputePassDescriptor d{};
      d.timestampWrites = b.times ? &*b.times : nullptr;
      work = encoder.BeginComputePass(&d);
      break;
    }
    case kEnd:
      if (draw) draw.End(), draw = nullptr;
      else work.End(), work = nullptr;
      break;
    case kRenderPipeline: draw.SetPipeline(render[next()]); break;
    case kComputePipeline: work.SetPipeline(compute[next()]); break;
    case kGroup: set(groups[next()]); break;
    case kMadeGroup: {
      Made& m = made[next()];
      if (!m.group) {
        wgpu::BindGroupDescriptor d{};
        d.layout = m.layout, d.entryCount = m.count, d.entries = entries.data() + m.first;
        m.group = device.CreateBindGroup(&d);
      }
      set(m.group);
      break;
    }
    case kVertexBuffer: {
      const wgpu::Buffer& b = buffers[next()];
      const uint32_t slot = next();
      const uint64_t offset = next64(), size = next64();
      draw.SetVertexBuffer(slot, b, offset, size);
      break;
    }
    case kIndexBuffer: {
      const wgpu::Buffer& b = buffers[next()];
      draw.SetIndexBuffer(b, static_cast<wgpu::IndexFormat>(next()));
      break;
    }
    case kViewport: {
      float v[6];
      for (float& x : v) x = nextf();
      draw.SetViewport(v[0], v[1], v[2], v[3], v[4], v[5]);
      break;
    }
    case kScissor: draw.SetScissorRect(w[0], w[1], w[2], w[3]), w += 4; break;
    case kStencil: draw.SetStencilReference(next()); break;
    case kBlend: {
      double v[4];
      for (double& x : v) x = std::bit_cast<double>(next64());
      const wgpu::Color c{v[0], v[1], v[2], v[3]};
      draw.SetBlendConstant(&c);
      break;
    }
    case kDraw: draw.Draw(w[0], w[1]), w += 2; break;
    case kDrawIndexed: draw.DrawIndexed(w[0], w[1], w[2]), w += 3; break;
    case kDispatch: work.DispatchWorkgroups(w[0], w[1]), w += 2; break;
    case kBufferToBuffer: {
      const wgpu::Buffer &from = buffers[w[0]], &to = buffers[w[1]];
      w += 2;
      const uint64_t at = next64(), to_at = next64(), size = next64();
      encoder.CopyBufferToBuffer(from, at, to, to_at, size);
      break;
    }
    case kTextureToTexture: {
      const Copy& c = copies[next()];
      encoder.CopyTextureToTexture(&c.from, &c.to, &c.extent);
      break;
    }
    case kBufferToTexture: {
      const Copy& c = copies[next()];
      encoder.CopyBufferToTexture(&c.buffer, &c.to, &c.extent);
      break;
    }
    case kTextureToBuffer: {
      const Copy& c = copies[next()];
      encoder.CopyTextureToBuffer(&c.from, &c.buffer, &c.extent);
      break;
    }
    case kResolve: {
      const wgpu::QuerySet& q = queries[next()];
      const uint32_t first = next(), count = next();
      const wgpu::Buffer& to = buffers[next()];
      encoder.ResolveQuerySet(q, first, count, to, next64());
      break;
    }
  }
}

} // namespace picanative::gpu
