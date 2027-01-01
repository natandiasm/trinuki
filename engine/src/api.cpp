#define PICANATIVE_BUILDING
#include "picanative/api.h"

#include "engine.hpp"
#include "picanative/transfer.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

using namespace picanative;

extern "C" {

pn_engine* pn_create(pn_map_fn map, void* user, char* error, uint32_t error_size) {
  return pn_create_ex(map, user, 0, error, error_size);
}

extern "C++" { namespace picanative { void start_sampler(); } } // sampler.cpp (PN_SAMPLE)

pn_engine* pn_create_ex(pn_map_fn map, void* user, uint32_t flags, char* error, uint32_t error_size) {
  picanative::start_sampler();
  auto engine = std::make_unique<pn_engine>(map, user);
  std::string message;
  if (!gpu::create(engine->gpu, message)) {
    if (error && error_size) std::snprintf(error, error_size, "%s", message.c_str());
    return nullptr;
  }
  engine->renderer = std::make_unique<Renderer>(engine->gpu, engine->memory, (flags & PN_CACHE_SURFACES) != 0,
                                                (flags & PN_TRUST_CPU_WRITES) != 0);
  // CTRN_WAIT_SHADERS (the app's "New shaders"): the host asks for no PN_ASYNC_PIPELINES. Compiled on the threads all the
  // same, for what they guard against, and each draw waits for its own
  const char* wait = std::getenv("CTRN_WAIT_SHADERS");
  const bool waiting = wait && *wait && !std::getenv("CTRN_FIXED_STEP");
  engine->renderer->set_async_pipelines((flags & PN_ASYNC_PIPELINES) != 0 || waiting, waiting);
  return engine.release();
}

void pn_destroy(pn_engine* engine) { delete engine; }

void pn_set_resolution_scale(pn_engine* e, uint32_t scale) { Hold hold(e->lock); e->renderer->set_scale(scale); }
void pn_set_texture_options(pn_engine* e, int anisotropy, int mipmaps) { Hold hold(e->lock); e->renderer->set_texture_options(anisotropy, mipmaps != 0); }

void pn_command_list(pn_engine* e, uint32_t address, uint32_t size) { Hold hold(e->lock); e->renderer->command_list(address, size); }

void pn_memory_fill(pn_engine* e, uint32_t start, uint32_t end, uint32_t value, uint32_t width) {
  Hold hold(e->lock);
  e->written.add(start, end > start ? end - start : 0);
  e->renderer->memory_fill(start, end, value, width);
}

void pn_display_transfer(pn_engine* e, uint32_t input, uint32_t output, uint32_t input_dimensions,
                         uint32_t output_dimensions, uint32_t flags) {
  Hold hold(e->lock);
  e->written.add(output, uint64_t{output_dimensions & 0xFFFF} * (output_dimensions >> 16) * 4);
  e->renderer->display_transfer(input, output, input_dimensions, output_dimensions, flags);
}

void pn_texture_copy(pn_engine* e, uint32_t input, uint32_t output, uint32_t size, uint32_t input_gap,
                     uint32_t output_gap) {
  Hold hold(e->lock);
  const uint64_t width = output_gap & 0xFFFF, gap = output_gap >> 16; // in 16 bytes: lines and what is left between them
  e->written.add(output, width ? size / width * (width + gap) + size % width : size);
  e->renderer->texture_copy(input, output, size, input_gap, output_gap);
}

void pn_sync_for_cpu(pn_engine* e, uint32_t address, uint32_t size) { Hold hold(e->lock); e->renderer->sync(address, size); }
void pn_cpu_wrote(pn_engine* e, uint32_t address, uint32_t size) { Hold hold(e->lock); e->renderer->before_cpu_write(address, size); }

void pn_set_pending_hook(pn_engine* e, pn_pending_fn hook, void* user) {
  Hold hold(e->lock);
  if (hook) e->renderer->on_pending = [hook, user](uint32_t address, uint32_t size, bool pending) { hook(user, address, size, pending); };
  else e->renderer->on_pending = nullptr;
}

void pn_set_watch_hook(pn_engine* e, pn_watch_fn hook, void* user) {
  Hold hold(e->lock);
  if (hook) e->renderer->on_watch = [hook, user](uint32_t address, uint32_t size) { return hook(user, address, size); };
  else e->renderer->on_watch = nullptr;
}

void pn_set_ahead_hook(pn_engine* e, pn_ahead_fn hook, void* user) {
  Hold hold(e->lock);
  if (hook) e->renderer->on_ahead = [hook, user] { hook(user); };
  else e->renderer->on_ahead = nullptr;
}

void pn_set_native_operations(pn_engine* e, pn_native_fn run, void* user) {
  Hold hold(e->lock);
  if (run) e->renderer->processor().on_native = [run, user](uint32_t operation) { run(user, operation); };
  else e->renderer->processor().on_native = nullptr;
}

void pn_write_register(pn_engine* e, uint32_t reg, uint32_t value, uint32_t mask) {
  Hold hold(e->lock);
  e->renderer->processor().write(reg, value, mask);
}
void pn_run_program(pn_engine* e, const uint32_t* words, uint32_t count) {
  Hold hold(e->lock);
  e->renderer->processor().run_program(words, count);
}
void pn_print_register_stats(pn_engine* e) {
  Hold hold(e->lock);
  e->renderer->ending(); // the host's last call at a normal end: it leaves without pn_destroy
  e->renderer->processor().print_register_stats();
  const auto& s = e->renderer->stats();
  if (std::getenv("PN_REG_STATS"))
    std::fprintf(stderr, "[picanative] encoding: buffers made %.1f s (%.1f MB: vertices %.1f, tables %.1f), draws "
                 "encoded %.1f s\n", s.submit_buffers, s.submit_bytes / 1e6, s.arena_bytes / 1e6, s.lut_bytes / 1e6,
                 s.submit_draws);
}
void pn_vertex_uniforms(pn_engine* e, uint32_t first, const uint32_t* words, uint32_t count) {
  Hold hold(e->lock);
  e->renderer->processor().vertex_uniforms(first, words, count);
}

void pn_geometry_uniforms(pn_engine* e, uint32_t first, const uint32_t* words, uint32_t count) {
  Hold hold(e->lock);
  e->renderer->processor().vertex_uniforms(first, words, count, true);
}

void pn_texture_times(pn_engine* e, double out[4], uint64_t* calls) {
  Hold hold(e->lock);
  const auto& s = e->renderer->stats();
  out[0] = s.tex_writeback, out[1] = s.tex_known, out[2] = s.tex_hash, out[3] = s.tex_decode;
  calls[0] = s.tex_calls, calls[1] = s.textures_decoded, calls[2] = s.flushes, calls[3] = s.passes;
}

void pn_times(pn_engine* e, double out[7]) {
  Hold hold(e->lock);
  const auto& s = e->renderer->stats();
  const double times[7] = {s.record, s.textures, s.pipelines_time, s.encode, s.wait, s.store, s.load};
  for (int i = 0; i < 7; ++i) out[i] = times[i];
}

void pn_print_stats(pn_engine* e) {
  Hold hold(e->lock);
  const auto& s = e->renderer->stats();
  std::printf("[picanative] draws with the general pipeline %llu, left out %llu (%llu with no shader yet, %llu for the GPU's sake); pictures fetched for the CPU %llu "
              "of %llu; textures dropped %llu, kept compressed %llu of %llu\n",
              static_cast<unsigned long long>(s.general), static_cast<unsigned long long>(s.skipped), static_cast<unsigned long long>(s.unready), static_cast<unsigned long long>(s.spared),
              static_cast<unsigned long long>(s.pictures_fetched), static_cast<unsigned long long>(s.gpu_transfers),
              static_cast<unsigned long long>(s.textures_dropped),
              static_cast<unsigned long long>(s.textures_compressed), static_cast<unsigned long long>(s.textures_decoded));
  std::printf("[picanative] pipelines made ahead %llu; textures read from color buffers on the GPU %llu (seen by format "
              "RGBA8 %llu, RGB8 %llu, RGB5A1 %llu, RGB565 %llu, RGBA4 %llu); write-backs merged %llu\n",
              (unsigned long long)s.pipelines_warmed, (unsigned long long)s.textures_from_buffers,
              (unsigned long long)s.rtt_seen[0], (unsigned long long)s.rtt_seen[1], (unsigned long long)s.rtt_seen[2],
              (unsigned long long)s.rtt_seen[3], (unsigned long long)s.rtt_seen[4], (unsigned long long)s.stores_merged);
  std::printf("[picanative] vertices made on the processor %llu, in %.3f s; pictures not needed in memory %llu, copied on the GPU %llu, textures of several levels made there %llu; draws nobody could see left out %llu, outside of the picture %llu, and %llu of %llu triangles of others\n",
              (unsigned long long)s.vertices_worked, s.vertices_time, (unsigned long long)s.stores_dropped, (unsigned long long)s.gpu_texture_copies, (unsigned long long)s.chains_made, (unsigned long long)s.unseen, (unsigned long long)s.outside,
              (unsigned long long)s.triangles_outside, (unsigned long long)s.triangles);
  std::printf("[picanative] without a wait for the GPU: %llu buffers stored, %llu loaded, %llu transfers, %llu copies, %llu pictures\n", (unsigned long long)s.stores_late,
              (unsigned long long)s.loads_late, (unsigned long long)s.transfers_late, (unsigned long long)s.copies_late, (unsigned long long)s.pictures_late);
  if (s.frames_kept)
    std::printf("[picanative] pictures between the game's: %llu made; of %llu frames, %llu can be drawn again\n",
                (unsigned long long)s.between, (unsigned long long)s.frames_kept, (unsigned long long)s.frames_whole);
  std::printf("[picanative] tiled transfers on the GPU %llu; depth buffers read as color on the GPU %llu; textures from "
              "a pack %llu\n", (unsigned long long)s.gpu_tiled_transfers, (unsigned long long)s.textures_from_depth,
              (unsigned long long)s.textures_replaced);
  std::fflush(stdout);
}

uint32_t pn_warm_pipelines(pn_engine* e, const char* path) {
  Hold hold(e->lock);
  return static_cast<uint32_t>(e->renderer->warm_pipelines(path));
}

int pn_load_shaders(pn_engine* e, const char* path, char* error, uint32_t error_size) {
  Hold hold(e->lock);
  std::string message;
  if (e->renderer->load_translations(path, message)) return 1;
  if (error && error_size) std::snprintf(error, error_size, "%s", message.c_str());
  return 0;
}

void pn_shader_stats(pn_engine* e, uint64_t out[3]) {
  Hold hold(e->lock);
  const auto& s = e->renderer->stats();
  out[0] = s.programs_ahead;
  out[1] = s.programs_translated;
  out[2] = static_cast<uint64_t>(s.translating * 1e6);
}

void pn_stats(pn_engine* e, uint64_t out[3]) {
  Hold hold(e->lock);
  const auto& s = e->renderer->stats();
  out[0] = s.draws;
  out[1] = s.pipelines;
  out[2] = s.shader_errors;
}

void pn_lock(pn_engine* e) { e->lock.lock(); }
void pn_unlock(pn_engine* e) { e->lock.unlock(); }

void pn_cpu_flushed(pn_engine* e, uint32_t address, uint32_t size) {
  Hold hold(e->lock);
  e->written.add(address, size);
  e->renderer->cpu_flushed(address, size);
}

pn_operation* pn_operation_create(const uint32_t* words, uint32_t count) {
  return new pn_operation{std::vector<uint32_t>(words, words + count)};
}
void pn_operation_destroy(pn_operation* operation) { delete operation; }
void pn_operation_run(pn_engine* e, pn_operation* operation) {
  Hold hold(e->lock);
  e->renderer->processor().run_program(operation->words.data(), operation->words.size());
}
// from on_native, thousands of times a picture: the command list that met the mark holds the lock already
void pn_operation_run_nested(pn_engine* e, pn_operation* operation) {
  e->renderer->processor().run_program(operation->words.data(), operation->words.size());
}

void pn_set_texture_upscale(pn_engine* e, int factor) {
  Hold hold(e->lock);
  e->renderer->set_texture_upscale(factor);
}

uint32_t pn_warm_some(pn_engine* e, uint32_t count) {
  Hold hold(e->lock);
  return static_cast<uint32_t>(e->renderer->warm_some(count));
}

uint32_t pn_state_size(void) { return static_cast<uint32_t>(pica::CommandProcessor::saved_size()); }
void pn_save_state(pn_engine* e, uint8_t* out) {
  Hold hold(e->lock);
  e->renderer->processor().save(out);
}
int pn_load_state(pn_engine* e, const uint8_t* in, uint32_t size) {
  Hold hold(e->lock);
  if (!e->renderer->processor().load(in, size)) return 0;
  e->renderer->state_replaced();
  return 1;
}

} // extern "C"
