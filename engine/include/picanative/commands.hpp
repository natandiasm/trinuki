#pragma once

#include <webgpu/webgpu_cpp.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

// Commands for the GPU, written down and given to Dawn later, by the thread that hands the work over (gpu::Queue). Dawn
// takes the device's lock at nearly every call, a command's too, and that thread holds it for as long as a submit takes
// the driver: a third of the time on a phone. The thread that runs the game's lists then waited for it at each pass, and
// the game for that thread. What is written down takes no lock. The same calls as Dawn's encoders have.
namespace picanative::gpu {

struct List {
  enum Kind : uint32_t {
    kRenderPass, kComputePass, kEnd, kRenderPipeline, kComputePipeline, kGroup, kMadeGroup, kVertexBuffer, kIndexBuffer,
    kViewport, kScissor, kStencil, kBlend, kDraw, kDrawIndexed, kDispatch, kBufferToBuffer, kTextureToTexture,
    kBufferToTexture, kTextureToBuffer, kResolve
  };
  struct Begin {
    std::optional<wgpu::RenderPassColorAttachment> color;
    std::optional<wgpu::RenderPassDepthStencilAttachment> depth;
    std::optional<wgpu::PassTimestampWrites> times;
    wgpu::Texture whole; // drawn into instead of color's view: its view made when the pass begins
  };
  struct Made { // a bind group, made the first time it is set
    wgpu::BindGroupLayout layout;
    uint32_t first = 0, count = 0;
    wgpu::BindGroup group;
  };
  struct Copy {
    wgpu::TexelCopyTextureInfo from, to;
    wgpu::TexelCopyBufferInfo buffer;
    wgpu::Extent3D extent;
  };
  std::vector<uint32_t> words;
  std::vector<wgpu::Buffer> buffers;
  std::vector<wgpu::RenderPipeline> render;
  std::vector<wgpu::ComputePipeline> compute;
  std::vector<wgpu::BindGroup> groups;
  std::vector<Made> made;
  std::vector<wgpu::BindGroupEntry> entries;
  std::vector<Begin> passes;
  std::vector<Copy> copies;
  std::vector<wgpu::QuerySet> queries;

  void put(Kind kind) { words.push_back(kind); }
  void put64(uint64_t v) { words.push_back(static_cast<uint32_t>(v)), words.push_back(static_cast<uint32_t>(v >> 32)); }
  void putf(float v);
  uint32_t keep(const wgpu::Buffer& b) { return buffers.push_back(b), static_cast<uint32_t>(buffers.size() - 1); }
  void replay(const wgpu::Device& device, const wgpu::CommandEncoder& encoder);
  // what it holds let go of, by the thread that gave it to Dawn: a window's texture let go of by two at once was freed twice
  void clear() { *this = {}; }
  // every buffer its commands read or write
  void uses(std::unordered_set<void*>& out) const;
};
using Commands = std::shared_ptr<List>;

struct Group { uint32_t at; }; // one of the list's own

class Pass {
public:
  Pass() = default;
  Pass(std::nullptr_t) {}
  explicit Pass(Commands list) : list_(std::move(list)) {}
  explicit operator bool() const { return list_ != nullptr; }
  Group group(const wgpu::BindGroupDescriptor& d) const;
  void SetPipeline(const wgpu::RenderPipeline& p) const;
  void SetPipeline(const wgpu::ComputePipeline& p) const;
  void SetBindGroup(uint32_t index, const wgpu::BindGroup& g, size_t count = 0, const uint32_t* offsets = nullptr) const;
  void SetBindGroup(uint32_t index, Group g, size_t count = 0, const uint32_t* offsets = nullptr) const;
  void SetVertexBuffer(uint32_t slot, const wgpu::Buffer& b, uint64_t offset = 0, uint64_t size = wgpu::kWholeSize) const;
  void SetIndexBuffer(const wgpu::Buffer& b, wgpu::IndexFormat format) const;
  void SetViewport(float x, float y, float w, float h, float from, float to) const;
  void SetScissorRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) const;
  void SetStencilReference(uint32_t reference) const;
  void SetBlendConstant(const wgpu::Color* c) const;
  void Draw(uint32_t vertices, uint32_t instances = 1) const;
  void DrawIndexed(uint32_t indices, uint32_t instances = 1, uint32_t first = 0) const;
  void DispatchWorkgroups(uint32_t x, uint32_t y = 1) const;
  void End() const;

private:
  Commands list_;
};

class Encoder {
public:
  Encoder() : list_(std::make_shared<List>()) {}
  Group group(const wgpu::BindGroupDescriptor& d) const { return Pass(list_).group(d); }
  // one color at most; `whole`: a texture drawn into whole, in place of the color's view
  Pass BeginRenderPass(const wgpu::RenderPassDescriptor* d, const wgpu::Texture& whole = nullptr) const;
  Pass BeginComputePass(const wgpu::ComputePassDescriptor* d) const;
  void CopyBufferToBuffer(const wgpu::Buffer& from, uint64_t at, const wgpu::Buffer& to, uint64_t to_at, uint64_t size) const;
  void CopyTextureToTexture(const wgpu::TexelCopyTextureInfo* from, const wgpu::TexelCopyTextureInfo* to, const wgpu::Extent3D* extent) const;
  void CopyBufferToTexture(const wgpu::TexelCopyBufferInfo* from, const wgpu::TexelCopyTextureInfo* to, const wgpu::Extent3D* extent) const;
  void CopyTextureToBuffer(const wgpu::TexelCopyTextureInfo* from, const wgpu::TexelCopyBufferInfo* to, const wgpu::Extent3D* extent) const;
  void ResolveQuerySet(const wgpu::QuerySet& q, uint32_t first, uint32_t count, const wgpu::Buffer& to, uint64_t at) const;
  Commands Finish() const { return list_; } // (nothing is written after)

private:
  Commands list_;
};

} // namespace picanative::gpu
