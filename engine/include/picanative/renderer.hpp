#pragma once

#include "picanative/draw.hpp"
#include "picanative/geometry.hpp"
#include "picanative/gpu.hpp"
#include "picanative/memory.hpp"
#include "picanative/pica.hpp"
#include "picanative/program_keys.hpp"
#include "picanative/shadergen.hpp"
#include "picanative/vertex_batch.hpp"

#include <chrono>
#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Draws what the command lists describe with WebGPU.
//
// The buffers a command list draws into are surfaces on the GPU. Two modes:
//
// - safe (the host does not report the CPU's writes): each command list
//   loads its surfaces from memory and writes them back when it ends, and
//   textures are told apart by hashing their memory;
// - cached surfaces (the fills, transfers and copies all go through the
//   renderer, and the host calls sync or before_cpu_write when the CPU
//   touches what the GPU drew): surfaces stay on the GPU from
//   one command list to the next and go back to memory only when something
//   reads them (a transfer, a texture, the CPU through sync); a fill that
//   covers a whole surface clears it on the GPU; decoded textures stay until
//   their memory is written.
//
// The memory operations go through the renderer, which keeps memory and the
// surfaces in step around them.
namespace picanative {

// an array of vertices in the console's memory, and as the vertex stage gets it (shapes.cpp)
struct Vertices {
  uint32_t address, stride, each, count; // `each`: the bytes of one, more or fewer than from one to the next
  uint32_t size() const { return (count - 1) * stride + each; }
  uint32_t apart() const; // from one to the next, on the GPU
  uint32_t spread_size() const;
  void spread(const uint8_t* from, uint8_t* to) const;
  bool operator==(const Vertices&) const = default;
  struct Hash {
    size_t operator()(const Vertices& v) const {
      const uint64_t h = (uint64_t{v.address} << 32 | v.count) * 0x9E3779B185EBCA87ull ^ (uint64_t{v.stride} << 32 | v.each) * 0xC2B2AE3D27D4EB4Full;
      return static_cast<size_t>(h ^ h >> 29);
    }
  };
};

// What a range of memory held at some moment: a copy, or the word of a host that tells before anything is written there
class Was {
public:
  Was() = default;
  Was(const uint8_t* bytes, uint32_t size) : bytes_(bytes, bytes + size), size_(size) {}
  // PN_CHECK_WATCH=1: a copy all the same, and each time it would have been compared with, told of when it differs
  static bool checked();
  static void missed(const char* what);
  static Was watched(const uint8_t* bytes, uint32_t size) { Was w; return (checked() && bytes ? w = Was(bytes, size) : w).size_ = size, w.watched_ = true, w; }
  uint32_t size() const { return size_; } // 0: not known
  void clear() { *this = {}; }
  // the bytes from `at` on are still these
  bool same(const uint8_t* now, uint32_t at, uint32_t size) const {
    if (watched_ && bytes_.empty()) return true;
    const bool same = std::memcmp(now, bytes_.data() + at, size) == 0;
    if (watched_ && !same) missed("a picture's memory");
    return same;
  }
  bool same(const uint8_t* now) const { return same(now, 0, size_); }
  uint8_t operator[](size_t i) const { return bytes_[i]; } // where they are not all the same
  Was part(uint32_t from, uint32_t size) const { return watched_ ? watched(bytes_.empty() ? nullptr : bytes_.data() + from, size) : Was(bytes_.data() + from, size); }

private:
  std::vector<uint8_t> bytes_;
  uint32_t size_ = 0;
  bool watched_ = false;
};

class Renderer {
public:
  Renderer(gpu::Context& gpu, Memory& memory, bool cache_surfaces = false, bool trust_cpu_writes = false);
  // memory the GPU has drawn into and not yet written (pending true), then written (false): a host that can watch
  // the CPU's writes there calls cpu_wrote first, as the console's GPU would have written already
  std::function<void(uint32_t address, uint32_t size, bool pending)> on_pending;
  // pn_set_watch_hook
  std::function<uint64_t(uint32_t address, uint32_t size)> on_watch;
  std::function<void()> on_ahead; // api.h, pn_set_ahead_hook
  ~Renderer();

  // Runs a command list and its draws.
  void command_list(uint32_t address, uint32_t size);

  // The memory operations, with physical addresses.
  void memory_fill(uint32_t start, uint32_t end, uint32_t value, uint32_t width);
  void display_transfer(uint32_t input, uint32_t output, uint32_t input_dimensions, uint32_t output_dimensions,
                        uint32_t flags);
  void texture_copy(uint32_t input, uint32_t output, uint32_t size, uint32_t input_gap, uint32_t output_gap);

  // Memory gets what the GPU drew in a range, for the CPU to read it.
  void sync(uint32_t address, uint32_t size);
  // The CPU is about to write a range (cached mode).
  void before_cpu_write(uint32_t address, uint32_t size);

  pica::CommandProcessor& processor() { return processor_; }

  // The GPU buffer holding what memory holds at [address, address + size),
  // when a display transfer done on the GPU wrote it and nothing has written
  // there since (as far as the renderer is told); null otherwise. A window
  // shows a screen from it without reading anything back.
  wgpu::Buffer picture(uint32_t address, uint32_t size) const;
  wgpu::Buffer picture_late(uint32_t address, uint32_t size);
  // the small operations waiting among the draws (along) handed to the GPU: before anything outside reads what they made
  void flush_ops() { if (ops_pending_) submit({}); }
  // with a resolution scale: the picture at that resolution, as the surface
  // it came from had it (flipped when the transfer flipped), or null
  wgpu::TextureView picture_view(uint32_t address, bool& flip) const;

  // Pictures between the game's (between.cpp). While frames are kept, stand_in makes the top screen's picture at
  // `part` of the way from the frame before to the one shown from this address, and picture and picture_view give
  // that one until stand_down; false when it cannot be made: the game's own is shown
  void keep_frames(bool on);
  bool stand_in(uint32_t address, float part);
  void stand_down() { stand_in_ = {}; }
  void shows(uint32_t address, uint32_t stride, uint32_t format); // the top screen's picture, told at each one shown
  uint64_t frame_at(uint32_t address) const; // the number of the last frame kept that went there, 0: none

  // draws at this many times the console's resolution (1, the default:
  // exactly the console's pixels).
  // Memory always gets the console's pixels (one sample per block).
  // during a game too: what the GPU holds goes back to memory, the surfaces are made again at the new scale as the
  // game draws (a short reload)
  void set_scale(uint32_t scale);
  uint32_t scale() const { return scale_; }
  void set_texture_options(int anisotropy, bool mipmaps);
  // textures with no smaller levels decoded at 1, 2 or 4 times their size (texture::enlarge)
  void set_texture_upscale(int factor);
  // the CPU's caches written back over a range: textures decoded from it are looked at again, a picture whose bytes
  // the CPU changed is no longer the GPU's. Surfaces stay: the host reports the CPU's writes there (before_cpu_write)
  void cpu_flushed(uint32_t address, uint32_t size);
  // memory and the registers replaced as a whole (a save state): nothing the GPU holds counts any more
  void state_replaced();
  gpu::Context& gpu() { return gpu_; }

  struct Stats {
    double lists = 0; // seconds in command_list(), all in
    uint64_t lists_run = 0;
    uint64_t depth_first = 0; // draws drawn twice, their depth alone first
    uint64_t draws = 0, skipped = 0, passes = 0, pipelines = 0, textures_decoded = 0, textures_compressed = 0, flushes = 0;
    uint64_t shader_errors = 0, waiting = 0, gpu_transfers = 0, pictures_fetched = 0, textures_dropped = 0, general = 0; // general: draws done with the general pipeline // waiting: draws skipped while their pipeline compiles
    uint64_t unready = 0; // of the skipped, those with no shader yet, nor one to stand in for it: objects missing
    uint64_t spared = 0; // of the skipped, those left out for the GPU's sake (spare_gpu)
    uint64_t worked = 0; // draws whose vertices were made before the pass, with their own fragment stage
    // vertex programs: translations loaded (load_translations), programs translated while running
    uint64_t programs_ahead = 0, programs_translated = 0;
    double translating = 0; // seconds, part of pipelines_time
    // where the time goes, in seconds
    double record = 0, textures = 0, pipelines_time = 0, encode = 0, wait = 0, load = 0, store = 0;
    // of textures: making memory current (write_back), finding a known one, hashing, decoding; texture() calls
    double tex_writeback = 0, tex_known = 0, tex_hash = 0, tex_decode = 0;
    uint64_t tex_calls = 0, textures_updated = 0; // updated: in part, in place
    double vertices_time = 0;     // of those: the vertices made on the processor
    double fit_here = 0, fit_wait = 0, chain_time = 0, shape_time = 0, pipeline_time = 0, place_time = 0; // PN_LOG_SLOW: of the draws (sampled where marked)
    uint64_t chains_remade = 0;
    uint64_t vertices_worked = 0;
    uint64_t stores_dropped = 0, gpu_texture_copies = 0, chains_made = 0, unseen = 0, outside = 0, triangles = 0, triangles_outside = 0, stores_late = 0, loads_late = 0, transfers_late = 0, copies_late = 0, pictures_late = 0; // waits for the GPU spared
    double submit_buffers = 0, submit_draws = 0; // of encoding: the buffers made, the draws encoded
    uint64_t submit_bytes = 0, arena_bytes = 0, lut_bytes = 0;
    uint64_t pipelines_warmed = 0;
    uint64_t textures_replaced = 0; // from a pack (PN_TEXTURE_PACK)
    uint64_t gpu_tiled_transfers = 0;
    uint64_t textures_from_depth = 0; // depth buffers read as color textures, converted on the GPU // tiled to tiled transfers done on the GPU, into a color buffer
    uint64_t textures_from_buffers = 0, rtt_seen[5] = {}; // render to texture, read from the GPU (seen: by format) // made again at the start from the game's earlier runs
    uint64_t frames_kept = 0, frames_whole = 0, between = 0; // between.cpp: seen, those that can be drawn again, pictures made
    uint64_t draws_alike = 0; // set up as an earlier one
    uint64_t surfaces_dropped = 0, pipelines_dropped = 0; // upkeep.cpp: unused for long
    uint64_t pipelines_lightened = 0; // made again from the disk (Renderer::lighten)
    uint64_t pipelines_leaner = 0;    // in the place of one whose text allows for more (Renderer::leaner)
    uint64_t stores_merged = 0; // write-backs over bytes the game had changed since (kept)
  };
  const Stats& stats() const { return stats_; }

  // Pipelines compile on other threads, and draws needing one that is not
  // ready yet are skipped (for a game: no stall; tools comparing pictures
  // keep the default, compiling as it goes).
  void set_async_pipelines(bool on, bool wait = false);
  // the run ends: pipelines still compiling are not taken for ones that ended it
  void ending();

  // Vertex programs translated ahead of time (shadergen::save_translations):
  // those are not translated again; any other the game runs is, and logged.
  bool load_translations(const std::string& path, std::string& error);
  // the pipelines a game made in its earlier runs (their recipes in this file), made again now on Dawn's threads
  // (from its disk cache: milliseconds each), and the new ones added to the file: a pipeline is never made in the
  // middle of the game twice. Returns how many are wanted before the first picture; warm_some makes them, and the
  // others that recent runs drew with are made as the game runs (upkeep.cpp).
  size_t warm_pipelines(const std::string& path);
  // up to count of them made now, a few at a time (pipeline_threads); returns how many are left
  size_t warm_some(size_t count);

  // the first WGSL compile errors, for diagnosis
  std::vector<std::string> errors;

  void dropped() { settled_ = false; } // something large: what the allocators keep of it is given back in a while
  void gpu_took(double seconds); // the window waited that long for it
private:
  bool behind() const; // the GPU, over the general shader
  std::chrono::steady_clock::time_point behind_at_{};
  uint64_t general_told_ = 0, general_seen_ = 0;
  double wait_told_ = 0;
  size_t left_told_ = 0; // shaders still to compile, as last said, and when
  std::chrono::steady_clock::time_point left_at_{};
  void tell_left();
  void spare_gpu();
  void rescale(uint32_t scale);
  std::chrono::steady_clock::time_point general_at_{}, spared_at_{}; // drawn with last, the scale last changed for it
  int very_late_ = 0, in_time_ = 0; // pictures in a row
  uint32_t general_drawn_ = 0, general_peak_ = 0, general_most_ = UINT32_MAX; // draws up to the next picture
  uint32_t spared_ = 0;  // the scale to go back to, or 0
  void ease(std::chrono::steady_clock::time_point now);
  bool scale_drops_ = false;
  uint32_t eased_ = 0; // as spared_, for a scene too heavy at it
  std::chrono::steady_clock::time_point eased_at_{}, watched_since_{};
  std::chrono::seconds ease_for_{20};
  double waited_ = 0; // for the GPU, since watched_since_
  uint64_t watched_general_ = 0;
  struct Surface;
  struct Texture;
  struct PendingDraw;

  // a draw; with immediate, of those vertices rather than the arrays; with handed_on, they are a geometry shader's
  void record(const pica::State& state, bool indexed, const std::vector<pica::CommandProcessor::Vertex>* immediate = nullptr,
              bool handed_on = false);
  // one with a geometry shader: that and the vertex shader on the CPU, then the triangles they made
  void record_geometry(const pica::State& state, bool indexed, const std::vector<pica::CommandProcessor::Vertex>* immediate);
  geometry::Unit geometry_;
  // runs the pending work; with write_back, every surface drawn goes back to memory
  void flush(bool write_back);
  // runs the pending work, and writes back the surfaces listed
  void submit(const std::vector<Surface*>& back);
  void submit_for(const std::vector<Surface*>& read, const wgpu::TextureView& written);
  // A small operation's commands, in order with the draws waiting: encoded along with them at the next submit, rather
  // than handed to the GPU by a submit of their own (the draws first). `reads`: a color buffer it reads, as a draw reads
  // a texture. At once where pictures are made between the game's, or with PN_NO_ALONG=1
  void along(std::function<void(const wgpu::CommandEncoder&)> commands, Surface* reads = nullptr, bool draws_first = true);
  // commands of their own handed to the GPU, after the operations waiting among the draws
  void send(const wgpu::CommandBuffer& commands) { flush_ops(); gpu_.queue.Submit(1, &commands); }
  size_t ops_pending_ = 0;
  // the buffers the offsets of some draws are in
  struct DrawBuffers {
    wgpu::Buffer arena, luts, uniforms;
    size_t arena_bytes, lut_bytes;
    const uint8_t *arena_data, *uniform_data; // the same, for the processor
    const float* made;                        // the draws' vertices, sent already; null: to be made
    wgpu::Buffer shapes;                      // instead of the arena, for the arrays of the draws marked so
  };
  void encode_draws(const wgpu::CommandEncoder& encoder, const std::vector<PendingDraw>& draws, const DrawBuffers& with);
  // what the GPU drew over a range goes to memory; with forget, the surfaces
  // over it also stop holding it (memory is about to change there)
  // covered: all of the range is about to be written, so what lies wholly in it need not go to memory at all
  void write_back(uint32_t address, uint32_t size, bool forget, bool covered = false);
  bool gpu_texture_copy(uint32_t input, uint32_t output, uint32_t size, uint32_t input_gap, uint32_t output_gap);
  // a texture whose larger or smaller levels are color buffers the GPU holds; null: from memory
  wgpu::TextureView chain_texture(const pica::State& state, uint32_t address, uint32_t width, uint32_t height, uint32_t format, uint32_t levels);
  struct Chain {
    wgpu::Texture texture;
    wgpu::TextureView view;
    std::vector<std::pair<const Surface*, uint64_t>> made_of; // each level's buffer and its version, or memory (null)
    std::vector<std::vector<uint8_t>> in_memory; // the bytes each level from memory was last made of, in the texture still
    uint32_t bytes = 0;
    uint64_t used = 0;
  };
  std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>, Chain> chains_;
  void forget_textures(uint32_t address, uint32_t size);
  // a display transfer done on the GPU, when its input is a surface it holds
  bool gpu_tiled_transfer(uint32_t input, uint32_t output, uint32_t input_dimensions, uint32_t output_dimensions,
                          uint32_t flags);
  wgpu::ComputePipeline tiled_pipeline_;
  wgpu::ComputePipeline depth_color_pipeline_;
  wgpu::TextureView depth_as_color(Surface& s);
  wgpu::ComputePipeline color_memory_pipelines_[5]; // by ColorFormat
  wgpu::TextureView color_as_memory(Surface& s);
  // a display transfer's shader's parameters (kTransferWgsl): the picture's size, its formats and flips, its words
  struct Shown {
    uint32_t width, height, how, words;
  };
  wgpu::Buffer transferred(const wgpu::CommandEncoder& encoder, const wgpu::Texture& from, const Shown& shown);
  wgpu::ComputePassEncoder compute_pass(const wgpu::CommandEncoder& encoder, uint32_t kind);
  wgpu::Buffer constants(const void* data, size_t size);
  wgpu::Buffer transferred_buffer(const Shown& shown); // the buffer it makes, and into one made before
  void transferred_into(const wgpu::CommandEncoder& encoder, const wgpu::Texture& from, const Shown& shown, const wgpu::Buffer& out);
  wgpu::TextureView transferred_scaled(const wgpu::Texture& from, const Shown& shown, Surface* reads = nullptr);
  // output_bytes: what it writes there, in all
  bool gpu_transfer(uint32_t input, uint32_t output, uint32_t input_dimensions, uint32_t output_dimensions,
                    uint32_t flags, uint32_t output_bytes);
  // memory gets the GPU transfers on their way into a range (all of them with
  // the defaults), the oldest first
  void deliver(uint32_t address = 0, uint32_t size = UINT32_MAX);
  // those wholly inside a range about to be written over, forgotten; whether one was that very range (on_pending
  // still holds for it)
  bool drop(uint32_t address, uint32_t size);
  // a copy of a buffer the CPU can map, once the encoder's commands have run
  wgpu::Buffer read_back_buffer(const wgpu::CommandEncoder& encoder, const wgpu::Buffer& from, uint64_t size, uint64_t at = 0);
  wgpu::Future start_reading(const wgpu::Buffer& buffer, uint64_t size);
  // a color surface (in a color buffer format) or a depth one (D24S8)
  Surface& surface(uint32_t address, uint32_t width, uint32_t height, bool depth, uint32_t format = 0);
  void load(Surface& surface);
  void store(Surface& surface, const std::vector<uint8_t>& data);
  void remember(Surface& surface, const Surface* beside = nullptr); // memory under a surface as drawing into it begins
  wgpu::TextureView texture(const pica::State& state, int unit, uint32_t uniforms[4], float border[4], float lod[4]);
  wgpu::TextureView cube_texture(const pica::State& state, uint32_t uniforms[4], float border[4], float lod[4]);
  wgpu::TextureView empty_cube_;
  // what a pipeline's layout has beside the usual one's: unit 0's texture in layers, a shadow map's buffer
  enum : uint32_t { kLayered = 1, kShadowMap = 2, kWorked = 4 }; // (or its vertices in a buffer: Config::worked)
  // what makes a pipeline, as kept in the recipes' file: its sources and its fixed-function state
  struct Recipe {
    std::string id, vertex, fragment;
    std::vector<uint32_t> state; // cull, front, mask, blending (on, 6), depth (write, compare), stencil (on, 6)
    uint64_t at = 0;             // where in the file, while the sources and the state are left there: 0, they are here
  };
  static std::vector<uint32_t> state_words(const draw::Config& c);
  static void plain_blend(std::vector<uint32_t>& state);
  static std::string id_of(const draw::Config& c);
  const wgpu::PipelineLayout& pipeline_layout(uint32_t kind);
  const wgpu::BindGroupLayout& texture_layout(bool layered);
  const wgpu::BindGroupLayout& shadow_layout();
  wgpu::PipelineLayout pipeline_layouts_[4];
  wgpu::BindGroupLayout layered_layout_, shadow_layout_;
  void open_shadow(const wgpu::CommandEncoder& encoder, Surface& s);
  void close_shadow(const wgpu::CommandEncoder& encoder, Surface& s);
  uint32_t linear_fog(const pica::State& state);
  wgpu::Sampler sampler(uint32_t config);
  wgpu::BindGroup texture_group(const wgpu::TextureView views[3], const wgpu::Sampler samplers[3], bool layered = false);
  wgpu::RenderPipeline pipeline_for(const draw::Config& config, const pica::ShaderUnit& vs, draw::DrawUniforms& uniforms, const vertex_batch::Program*& program);
  // what makes the vertices of the draws whose pipelines take them from a buffer (Config::worked)
  std::unordered_map<uint64_t, std::shared_ptr<const vertex_batch::Program>> programs_;
  const vertex_batch::Program* program_for(uint64_t program, const pica::ShaderUnit& vs);
  void work_vertices(const std::vector<PendingDraw>& draws, const DrawBuffers& with, std::vector<uint32_t>& places);
  void keep_recipe(const Recipe& recipe);
  enum class Pace { Unknown, Fast, Slow } pace_ = Pace::Unknown; // whole pipelines on this device (learn_pace)
  std::unordered_set<uint64_t> wholes_made_; // on the disk, as far as is known
  std::unordered_set<std::string> halved_;   // whole ones asked for by draws whose halves are as well
  static bool can_be_halved(const std::string& id);
  void learn_pace(const std::string& id, double seconds);
  uint32_t slow_wholes_ = 0, quick_wholes_ = 0; // in this run
  void read_pace();
  bool probing() const;
  enum class Weighed { Not, Halves, Again, Done } weighed_ = Weighed::Not; // which draws faster (weigh)
  bool weighed_kept_ = false;                                       // the halves, found out
  std::chrono::steady_clock::time_point weighed_until_{};
  std::chrono::steady_clock::time_point weighed_at_{};
  double weighed_wait_ = 0, weighed_rate_ = 0, weighed_halves_ = 0;
  uint64_t weighed_draws_ = 0;
  uint64_t weighed_made_ = 0;
  void weigh();
  // PN_LOG_SLOW: who waited for the GPU's pixels, and for how long
  struct Asked { const char* what; uint32_t with[5]; } doing_{"start", {}}; // what the game asked for last
  std::map<std::string, std::pair<uint32_t, double>> waits_;
  void waited_for(uint32_t address, double seconds);
  // PN_LOG_SLOW: what the GPU takes for each pass of a submit now and then
  struct Clock;
  const wgpu::PassTimestampWrites* clock_pass(uint32_t width, uint32_t height);
  void start_clock(size_t draws);
  void cycle_lighting();
  std::shared_ptr<Clock> clock_;
  std::chrono::steady_clock::time_point clocked_at_{};
  // the programs written out for the kinds of draws met, and which a draw is (draw::Config::straight)
  std::map<std::tuple<uint64_t, uint32_t, std::array<uint32_t, 4>, uint64_t>, vertex_batch::Straight> written_;
  void go_straight(draw::Config& config, const pica::ShaderUnit& vs);
  struct Kept;
  // where the arrays asked for there are, for the rest of the draw
  struct { uint32_t round = 0, at[12]; bool known[12]; } seen_shapes_;
  template <typename Arrays> bool outside(Kept& kept, const pica::ShaderUnit& vs, const Arrays& arrays);
  // of the draw outside() last looked at, if not outside: where its model's vertices are, and what places them
  struct { bool there = false; vertex_batch::Placed at[4]; Vertices of; vertex::Field field; } placed_;
  // the draws whose triangles another thread leaves out (vertex_batch::fit_soon): their names, written whole in the
  // arena, and the pending draws to cut down once it is done (fits_in), before the list is over (memory may change then)
  struct Fit {
    std::shared_ptr<vertex_batch::Fitting> fitting;
    uint32_t first_index = UINT32_MAX; // in the arena's words; none: left as they are
    size_t first_draw = 0, draws = 0;
  };
  std::vector<Fit> fits_;
  bool fitting_ = false; // the last of those is the draw being recorded's
  void fits_in();
  const vertex_batch::Straight& written(const draw::Config& config, const pica::ShaderUnit& vs);
  void make_vertices(PendingDraw& d);
  void send_vertices(const float* vertices, uint32_t bytes);
  wgpu::Buffer worked_; // the vertices they made for the submit under way
  wgpu::RenderPipeline pipeline(const draw::Config& config, const pica::ShaderUnit& vs, uint64_t milliseconds);
  uint32_t arena_copy(const Vertices& of);
  uint32_t lookup_tables(const pica::State& state);

  gpu::Context& gpu_;
  std::vector<wgpu::Buffer> arenas_free_, uniforms_free_; // (reused)
  wgpu::Buffer reused(std::vector<wgpu::Buffer>& free, size_t size, wgpu::BufferUsage usage);
  Memory& memory_;
  bool cached_, trusted_;
  bool async_ = false;
  bool wait_ = false; // the draws wait for their pipelines
  std::set<std::string> given_up_; // those waited for in vain
  uint32_t scale_ = 1;
  int upscale_ = 1;
  std::map<std::string, uint32_t> compiling_; // and the draws that a general one did meanwhile
  std::unordered_map<std::string, wgpu::Future> warming_; // pipelines on Dawn's threads, by key; 0: still with askers_
  // Asking Dawn for a pipeline reads its shaders' texts there and then: tens of milliseconds for a large one, hundreds on
  // a phone, when the game has 33 for a picture. These threads ask instead; the answers are taken on the renderer's own
  std::vector<std::thread> askers_;
  std::deque<std::pair<std::string, std::function<wgpu::Future()>>> to_ask_;
  std::vector<std::pair<std::string, wgpu::Future>> asked_;
  std::mutex askers_lock_; // of the three above, and modules_
  std::condition_variable asking_, answered_;
  bool askers_end_ = false;
  void ask(const std::string& id, std::function<wgpu::Future()> how);
  void take_asked(); // warming_ gets the futures
  // Compiled in this run, not read from the disk: a phone's driver keeps close to a megabyte of its compiler's work with
  // each for as long as it lives, a tenth of that with one read back. Those are made again, from the disk, one at a time
  // when nothing else is to be made, and take the first one's place
  std::deque<std::pair<Recipe, double>> heavy_; // and the milliseconds it took
  std::string lightening_;                      // the one under way
  bool lighten_ = true;                         // until one takes as long as the first time: this disk has none of them
  void lighten();
  wgpu::ShaderModule shared_module(const std::string& text);
  void forget_modules();
  struct Described;
  wgpu::RenderPipelineDescriptor* describe(const Recipe& recipe, Described& out);
  void start_pipeline(const Recipe& recipe, bool quiet = false); // quiet: nothing waits for it
  // Dawn makes one thread for each pipeline compiling and keeps it: at most this many at once, the others queued.
  // ahead: before the game starts, when nothing else needs the processor
  static size_t pipeline_threads(bool ahead);
  size_t pipelines_at_once() const; // the same, as measured on this device
  bool warmed_enough();
  std::chrono::steady_clock::time_point warm_since_{};
  size_t warm_known(const std::vector<Recipe>& older = {}); // the general pipelines known for the game's programs, and those of older ones
  bool ahead_ = false;
  std::deque<Recipe> queued_; // the next one first
  bool wait_pipeline(const std::string& id, uint64_t nanoseconds, const std::string* other = nullptr); // whether it (or the other) is there
  std::filesystem::path making_file(const Recipe& recipe) const;
  std::set<std::string> refused_;
  bool alone(const Recipe& recipe) const;
  std::set<std::string> suspects_; // those compiling when an earlier run died: one of them is why, or none
  // how long the draws may still hold the game for their pipelines, given back a little at a time
  double patience_ = 0;
  std::chrono::steady_clock::time_point patience_at_{};
  std::set<std::filesystem::path> making_; // the files of those compiling now
  std::string alone_;                       // the last that compiled with no other beside it, and since when
  std::chrono::steady_clock::time_point alone_since_{};
  bool ended_ = false;
  void pump_pipelines(); // finished ones taken in, queued ones started
  std::string recipes_path_;
  std::set<std::string> recipes_known_;
  // upkeep.cpp: what the game has stopped using given back
  static uint64_t device_memory(); // bytes
  void upkeep();                   // at each transfer
  void forget_old_surfaces();
  void forget_old_pipelines();
  void give_back(bool now); // what the allocators keep for later
  void tell_memory();       // PN_LOG_SLOW: where it is, about every ten seconds
  bool read_recipe(Recipe& recipe) const;
  void start_later();
  uint64_t patience() const; // transfers after which what is unused counts as old
  // where a pipeline draws whose text allows for more than the draw needs (Config::plain_textures), the one that does not:
  // made when nothing else is, the other draws until then and goes after
  wgpu::RenderPipeline leaner(const draw::Config& c, const pica::ShaderUnit& vs, draw::DrawUniforms& uniforms, const vertex_batch::Program*& program);
  Recipe recipe_of(const draw::Config& c, const pica::ShaderUnit& vs);
  std::deque<Recipe> leaner_;
  std::string leaning_; // the one under way: nobody waits for it
  std::unordered_map<std::string, std::string> replaces_; // by its id, the other's
  std::deque<Recipe> later_; // of earlier runs, made one at a time when nothing else is: only their place in the file
  // the pipelines drawn with, by run, beside the recipes: 16 bytes each, the pipeline (a hash), the run, the second
  struct Use {
    uint64_t pipeline;
    uint32_t run, second;
  };
  void read_uses(std::unordered_map<uint64_t, Use>& last);
  void write_uses();
  std::vector<Use> uses_; // not written yet
  uint32_t run_ = 1;
  std::chrono::steady_clock::time_point first_use_{}, told_{}, given_back_{};
  Stats told_stats_; // as they were then
  bool settled_ = true; // nothing compiled or dropped since the last give_back
  pica::CommandProcessor processor_;
  shadergen::ProgramKeys program_keys_;
  Stats stats_;

  wgpu::BindGroupLayout layout_, texture_layout_;
  std::map<std::array<void*, 6>, wgpu::BindGroup> texture_groups_;
  wgpu::PipelineLayout pipeline_layout_;
  wgpu::RenderPipeline depth_upload_;
  wgpu::BindGroupLayout depth_upload_layout_;
  wgpu::TextureView empty_texture_;
  wgpu::ComputePipeline transfer_pipeline_, transfer_pixels_pipeline_;
  std::unordered_map<std::string, wgpu::Buffer> constants_; // Renderer::constants
  // GPU transfers whose bytes memory does not have yet: read back when something reaches their range. A picture only
  // shown never leaves the GPU; one the CPU read last time (pictures_read_) is on its way at once, not waited for
  struct Delivery {
    uint32_t address, size;
    wgpu::Buffer picture;
    uint32_t at; // where in it, in bytes
    wgpu::Buffer buffer; // the CPU's copy, null until asked for
    wgpu::Future mapped;
    Was before; // memory when the transfer ran: bytes the game changed since are left to it
  };
  std::vector<Delivery> deliveries_;
  static constexpr size_t kDeliveries = 32;
  // late.cpp
  // when a range was last written, by the game or its host (their number) and by the engine: the same stamp, the same bytes
  struct Stamp {
    uint64_t host = 0, own = 0;
    explicit operator bool() const { return host != 0; }
    bool operator==(const Stamp&) const = default;
  };
  Stamp stamp(uint32_t address, uint32_t size);
  void wrote(uint32_t address, uint32_t size); // the engine did
  std::vector<uint32_t> own_writes_;           // by page, FCRAM then VRAM
  uint32_t own_write_ = 0;
  bool listing_ = false;                       // a command list is run
  bool late_can() const;
  bool late_in(uint32_t address, uint32_t size) const;
  bool cut(uint32_t address, uint32_t size);
  void deliver_later(uint32_t address, uint32_t size, const wgpu::Buffer& buffer, Was* before = nullptr); // before: null, as it is now
  Was as_it_is(uint32_t address, uint32_t size);
  bool store_late(Surface& s);
  bool load_late(Surface& s);
  void depth_from(Surface& s, const wgpu::Buffer& from, uint32_t at);
  void color_from(const wgpu::CommandEncoder& encoder, Surface& s, const wgpu::Buffer& from, uint32_t at);
  wgpu::Buffer depth_bytes(const wgpu::CommandEncoder& encoder, Surface& s);
  void depth_bytes_into(const wgpu::CommandEncoder& encoder, const wgpu::Texture& texture, uint32_t width, uint32_t height, uint32_t pixel, uint32_t size,
                        const wgpu::Buffer& out);
  wgpu::ComputePipeline depth_pixels_pipeline_, depth_pipeline_;
  wgpu::Buffer gathered(uint32_t address, uint32_t size, uint32_t& at, bool own);
  bool transfer_late(uint32_t input, uint32_t output, uint32_t input_dimensions, uint32_t output_dimensions, uint32_t flags,
                     uint32_t input_bytes, uint32_t output_bytes);
  bool copy_late(uint32_t input, uint32_t output, uint32_t size, uint32_t input_gap, uint32_t output_gap);
  void move_bytes(const wgpu::CommandEncoder& encoder, int what, const wgpu::Buffer& from, const wgpu::Buffer& to,
                  const uint32_t (&parameters)[12], uint32_t across, uint32_t down);
  wgpu::ShaderModule bytes_module_;
  wgpu::ComputePipeline bytes_pipelines_[5];
  std::set<uint32_t> pictures_read_;
  struct Picture {
    uint32_t address, size;
    wgpu::Buffer buffer;
    wgpu::TextureView view; // at the scale, when above 1
    bool flip = false;
  };
  std::vector<Picture> pictures_;
  // between.cpp
  struct Between;
  std::unique_ptr<Between> between_; // null: no frames kept
  Picture stand_in_{};
  void keep_draws(const DrawBuffers& buffers, const gpu::Held& uniforms, const gpu::Held& arena); // the pending ones, as they are sent
  void keep_loaded(Surface& s);                // filled from memory
  void keep_move(void* move); // a Between::Move
  void keep_stored(Surface& s, const Shown& shown, const wgpu::Buffer& to);
  void keep_bytes(int what, const wgpu::Buffer& from, const wgpu::Buffer& to, const uint32_t (&parameters)[12], uint32_t across, uint32_t down);
  void keep_copied(const wgpu::Buffer& from, uint64_t from_at, const wgpu::Buffer& to, uint64_t to_at, uint64_t size);
  void keep_loaded_late(Surface& s, const wgpu::Buffer& from, uint32_t at);
  // bytes written where the top screen shows them, by something else than its transfer; the last of them make a frame
  void keep_written(uint32_t address, uint32_t span, uint32_t bytes);
  // the top screen's transfer from a surface, or its picture put together in a buffer
  void keep_frame(uint32_t address, uint32_t bytes, Surface* from, const Shown& shown, const wgpu::Buffer& made = nullptr);
  void drop_unseen();
  void restart_luts();
  using Reads = std::array<uint8_t, 96>;
  std::unordered_map<uint64_t, Reads> reads_; // by program
  const Reads& reads_of(uint64_t program, const pica::ShaderUnit& unit);
  std::unordered_map<uint64_t, uint32_t> inputs_; // by program
  uint32_t inputs_of(uint64_t program, const pica::ShaderUnit& unit); // a bit for each of the 16 it reads
  const std::string& translated(uint64_t program, const pica::ShaderUnit& unit);
  std::unordered_map<uint32_t, wgpu::Sampler> samplers_;
  struct Made {
    wgpu::RenderPipeline pipeline; // null: it failed, or is refused
    uint64_t used = 0;             // tick_ of its last draw
    bool drawn = false;            // in this run
    wgpu::RenderPipeline depth;    // its depth alone, for a draw drawn twice (draw::Config::depth_first)
  };
  std::unordered_map<std::string, Made> pipelines_;
  const wgpu::RenderPipeline& use(const std::string& id, Made& made);
  wgpu::RenderPipeline used_, used_depth_; // the last that use() handed out, and its depth alone
  // the depth alone of those that are drawn twice, made once they are, and in the same way
  std::vector<std::pair<std::string, Recipe>> depth_wanted_;
  void depth_alone(const std::string& id, const Recipe& recipe, bool now);
  wgpu::ShaderModule depth_fragment_;
  void needed(const std::string& id);
  // by their text, while pipelines are made of them: Dawn keeps what it parsed of each as long as we hold it
  struct Module {
    wgpu::ShaderModule module; // none: being made by a thread
    uint64_t used = 0;
  };
  static constexpr size_t kModules = 16;
  std::unordered_map<std::string, Module> modules_;
  uint64_t module_uses_ = 0;
  shadergen::Translations translations_; // program_key -> vertex_function(.., "vsu")
  std::set<uint64_t> checked_;           // PN_CHECK_SHADERS
  std::map<std::tuple<uint32_t, uint32_t, uint32_t, bool, uint32_t>, std::unique_ptr<Surface>> surfaces_;
  std::unordered_map<uint64_t, std::unique_ptr<Texture>> textures_;
  static uint64_t texture_budget();
  void forget_old_textures(); // past the budget, those unused for long
  uint64_t texture_budget_ = texture_budget(), tick_ = 0; // tick: one more at each transfer
  // cached mode: the texture each (address, format, size, levels) decoded to,
  // while its memory is unchanged
  struct Known {
    uint32_t address, bytes;
    Texture* texture;
    Stamp stamp = {};
    bool asked = false; // the memory may have changed since (command_list)
  };
  std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>, Known> known_;
  // large textures: their last content and key, to send only what changed next time
  struct Previous {
    uint64_t key;
    std::vector<uint8_t> bytes;
    uint64_t changed; // tick_
  };
  std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>, Previous> previous_;

  // what the pending draws need, uploaded when they run
  std::vector<PendingDraw> pending_;
  gpu::Bytes arena_;               // vertex arrays and indices, byte-addressed
  std::vector<uint32_t, gpu::Unset<uint32_t>> names_; // record()'s: the vertices an index buffer names
  size_t arena_most_ = 0;           // the largest submit's since the last upkeep
  std::unordered_map<Vertices, uint32_t, Vertices::Hash> arena_known_; // where they are in the arena
  // The vertex arrays found the same as the time before stay on the GPU, in a buffer only added to (shapes.cpp): most
  // of what a game draws has the shape it had in the last picture
  struct Shape {
    uint64_t hash = 0;
    uint32_t at = UINT32_MAX;   // where it is in the buffer, or not there
    uint32_t round = 0;         // the round_ it was last looked at in
    uint32_t wait = 0;          // not looked at again before that one: its content keeps changing
    uint8_t changes = 0;        // times in a row
    Stamp stamp;                // of the content the hash is of
    // the box around one of its fields (told apart by where it is, its type and count), if all are numbers
    struct Box { uint32_t field = 0; bool there = false; float low[4], high[4]; };
    std::vector<Box> boxes;
  };
  uint32_t shape_at(const Vertices& of);
  void send_shapes();
  const Shape::Box* box_of(const Vertices& of, uint32_t offset, uint32_t type, uint32_t count);
  void restart_shapes();
  std::unordered_map<Vertices, Shape, Vertices::Hash> shapes_;
  Shape* shape_found_ = nullptr; // the last one asked for
  std::vector<uint8_t> shapes_added_;          // not sent yet
  wgpu::Buffer shapes_buffer_;
  uint32_t shapes_sent_ = 0, shapes_size_ = 0; // of the buffer: used, whole
  uint32_t round_ = 1;                         // command lists run and submits made
  uint32_t shapes_since_ = 0;                  // the one this buffer was started in
  bool shapes_full_ = false;
  std::vector<float> luts_;         // lookup tables, vec2 entries: those not sent yet
  wgpu::Buffer luts_buffer_;        // all of them on the GPU (kLutCapacity floats), luts_uploaded_ of them sent
  size_t luts_uploaded_ = 0;
  static constexpr size_t kLutCapacity = 1u << 21; // 8 MiB: about 160 sets of tables
  size_t luts_held() const { return luts_uploaded_ + luts_.size(); }
  std::unordered_map<uint64_t, uint32_t> luts_known_; // a hash of the content -> place
  // where each light's tables come to nothing for good: from which place on along its distance, and up to which cosine
  // for its cone (tables read by its size, or with its sign)
  struct Reach { float distance[8], cone[2][8]; };
  std::unordered_map<uint32_t, Reach> reaches_; // by the tables' place
  gpu::Rooms rooms_;                // for those two, given away at each submit
  gpu::Bytes uniforms_;            // vertex shader and draw uniform blocks, 256-aligned
  std::vector<float> made_vertices_, again_; // the pending draws' vertices made on the processor, and the kept ones'
  uint32_t made_bytes_ = 0;                  // of the pending ones
  struct { const vertex_batch::Program* program = nullptr; uint32_t vs_offset = 0, draw_offset = 0, vertices = 0, at = 0; } last_made_;
  vertex_batch::Making vertices_;            // them, under way: reads arena_ and uniforms_ (make_room)
  void make_room(gpu::Bytes& array, size_t more);
  // what the registers of a draw came to, for the next ones with the same but for what they draw and where: a game
  // draws much the same things from one picture to the next (idea from Pocket Native)
  struct Kept {
    vertex::Layout layout;
    draw::Config config;
    std::shared_ptr<const vertex_batch::Placing> placing; // for outside()
    bool placed = false;                                  // whether that is known
    // the pipeline of its own it had, for a tick
    uint64_t tick = 0;
    uint32_t aligned = 0;
    wgpu::RenderPipeline pipeline, depth; // (Made::depth)
    // the general one that stands in for it while it compiles, as long as pipelines_made_ is that; where its draws count
    wgpu::RenderPipeline stand_in;
    const vertex_batch::Program* program = nullptr;
    bool stand_in_general = false; // rather than the draw's own fragment stage
    uint64_t made = 0;
    uint32_t* asked = nullptr;
  };
  uint64_t pipelines_made_ = 1; // moves when one is ready, or is not waited for any more (compiling_)
  double compile_time_ = 0; // seconds, from when each was asked for to when it was there
  static constexpr size_t kKept = 2048;
  static constexpr uint32_t kFitted = 300; // corners: from so many on, vertex_batch::fit costs less than what it spares
  static constexpr uint64_t kKeptTicks = 16;
  std::unordered_map<uint64_t, Kept> kept_;
  uint32_t last_vs_offset_ = UINT32_MAX, last_draw_offset_ = UINT32_MAX; // the last draw's blocks in it
  uint64_t last_tables_ = 0; // processor_.tables then
  uint32_t last_luts_at_ = UINT32_MAX;
};

} // namespace picanative
