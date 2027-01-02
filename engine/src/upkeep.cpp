// What the renderer holds, kept to what the game uses: a weak phone has 2 GB for everything. Told apart by when each
// thing was last used, counted in display transfers (tick_, two or three a frame). How much may stay grows with the
// device's memory; nothing here depends on which phone it is.
//
// The pipelines cost the most: the driver's code, and in Dawn a copy of their shaders. Of those that earlier runs made
// only the ones that recent runs drew with are made again; any other is made when a draw asks, from the disk's cache,
// the general one standing in meanwhile.
#include "renderer_parts.hpp"

#include <dawn/native/DawnNative.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>

#if defined(__unix__)
#include <malloc.h>
#include <unistd.h>
#endif

namespace picanative {

uint64_t hash_of(const std::string& id) {
  uint64_t hash = 0xCBF29CE484222325ull;
  for (const char c : id) hash = (hash ^ static_cast<uint8_t>(c)) * 0x100000001B3ull;
  return hash;
}

namespace {

constexpr size_t kGeneralId = 28 * 4; // draw::Config::general_key's bytes
constexpr uint32_t kRecentRuns = 3;    // whose pipelines are made again
constexpr uint32_t kFirstSeconds = 60; // of play: those drawn with in them, before the first picture

// PN_FORGET=n, for tests: whatever is unused for n transfers forgotten, however little is held, looked for at each one
uint64_t forced() {
  static const uint64_t n = [] { const char* v = std::getenv("PN_FORGET"); return v ? std::strtoull(v, nullptr, 10) : 0; }();
  return n;
}

bool telling() {
  static const bool log = std::getenv("PN_LOG_SLOW") != nullptr;
  return log;
}

uint64_t program_of(const std::string& id) { // draw::Config::key begins with it
  uint64_t program = 0;
  if (id.size() >= sizeof program) std::memcpy(&program, id.data(), sizeof program);
  return program;
}

double megabytes(uint64_t bytes) { return static_cast<double>(bytes) / (1 << 20); }

// the allocator's free pages to the system: after a compiler ran, it keeps a great many
void purge() {
#if defined(__ANDROID__)
  mallopt(M_PURGE, 0);
#elif defined(__GLIBC__)
  malloc_trim(0);
#endif
}

// the resident memory by what is mapped there, the largest first
void tell_mappings() {
#if defined(__linux__)
  std::ifstream in("/proc/self/smaps");
  std::map<std::string, uint64_t> held;
  std::string line, name;
  while (std::getline(in, line)) {
    unsigned long from, to, kilobytes;
    int at = 0;
    if (std::sscanf(line.c_str(), "%lx-%lx %*s %*s %*s %*s %n", &from, &to, &at) == 2 && at) {
      name = line.substr(static_cast<size_t>(at));
      if (const size_t slash = name.rfind('/'); slash != std::string::npos) name.erase(0, slash + 1);
      if (name.empty()) name = "unnamed";
    } else if (std::sscanf(line.c_str(), "Rss: %lu kB", &kilobytes) == 1) {
      held[name] += uint64_t{kilobytes} << 10;
    }
  }
  std::vector<std::pair<uint64_t, std::string>> largest;
  for (const auto& [what, bytes] : held) largest.push_back({bytes, what});
  std::sort(largest.rbegin(), largest.rend());
  std::string text;
  for (size_t i = 0; i < std::min<size_t>(largest.size(), 12); ++i) {
    char part[96];
    std::snprintf(part, sizeof part, "%s %.60s %.0f", i ? "," : "", largest[i].second.c_str(), megabytes(largest[i].first));
    text += part;
  }
  std::fprintf(stderr, "[picanative] memory by mapping, MB:%s\n", text.c_str());
#endif
}

// one line: the process, then what the renderer said of itself
void tell_process(const std::string& renderer) {
  uint64_t resident = 0, own = 0, swapped = 0, in_use = 0, kept = 0;
#if defined(__linux__)
  std::ifstream in("/proc/self/status");
  for (std::string line; std::getline(in, line);)
    for (const auto& [name, to] : {std::pair{"VmRSS:", &resident}, {"RssAnon:", &own}, {"VmSwap:", &swapped}})
      if (line.starts_with(name)) *to = std::strtoull(line.c_str() + std::strlen(name), nullptr, 10) << 10;
#if defined(__ANDROID__)
  const struct mallinfo m = mallinfo();
  in_use = static_cast<uint64_t>(m.uordblks), kept = static_cast<uint64_t>(m.fordblks);
#elif defined(__GLIBC__)
  const struct mallinfo2 m = mallinfo2();
  in_use = m.uordblks + m.hblkhd, kept = m.fordblks;
#endif
#endif
  std::fprintf(stderr, "[picanative] memory: %.0f MB resident (%.0f its own, %.0f more swapped), malloc %.0f and %.0f kept free; %s\n",
               megabytes(resident), megabytes(own), megabytes(swapped), megabytes(in_use), megabytes(kept), renderer.c_str());
}

bool get_string(std::ifstream& in, std::string& s) {
  uint32_t n = 0;
  if (!in.read(reinterpret_cast<char*>(&n), 4) || n > (64u << 20)) return false;
  s.resize(n);
  return static_cast<bool>(in.read(s.data(), n));
}
bool skip_string(std::ifstream& in) {
  uint32_t n = 0;
  return in.read(reinterpret_cast<char*>(&n), 4) && n <= (64u << 20) && in.seekg(n, std::ios::cur);
}

} // namespace

// PN_DEVICE_MEMORY=megabytes: as on a device with that much
uint64_t Renderer::device_memory() {
  static const uint64_t bytes = [] {
    if (const char* v = std::getenv("PN_DEVICE_MEMORY")) return std::strtoull(v, nullptr, 10) << 20;
#if defined(_SC_PHYS_PAGES)
    return static_cast<unsigned long long>(sysconf(_SC_PHYS_PAGES)) * static_cast<unsigned long long>(sysconf(_SC_PAGESIZE));
#else
    return 6ull << 30;
#endif
  }();
  return bytes;
}

uint64_t Renderer::patience() const { return forced() ? forced() : 1800; } // ten seconds or more

void Renderer::upkeep() {
  ++tick_;
  if (tick_ % (forced() ? 1 : 64)) return;
  if (queued_.empty() && warming_.empty()) {
    forget_modules();
    if (!settled_ && std::chrono::steady_clock::now() - given_back_ > std::chrono::seconds(30)) give_back(false);
  }
  forget_old_textures();
  forget_old_surfaces();
  forget_old_pipelines();
  // the last content of large textures: one that has stopped changing is decoded whole if it ever does again
  std::erase_if(previous_, [&](const auto& p) { return p.second.changed + patience() < tick_; });
  if (arena_.empty() && arena_.capacity() > 2 * arena_most_ + (4u << 20)) {
    arena_ = {};
    arena_.reserve(arena_most_);
  }
  arena_most_ = 0;
  write_uses();
  tell_memory();
}

void Renderer::forget_modules() {
  const std::lock_guard held(askers_lock_);
  std::erase_if(modules_, [](const auto& m) { return m.second.module != nullptr; });
}

void Renderer::give_back(bool now) {
  settled_ = true;
  given_back_ = std::chrono::steady_clock::now();
  forget_modules();
  dawn::native::ReduceMemoryUsage(gpu_.device.Get());
  if (now) purge();
  else {
    const gpu::LowPriorityThreads low;
    std::thread([] {
      purge();
      if (telling()) tell_mappings();
    }).detach();
  }
}

void Renderer::tell_memory() {
  if (!telling()) return;
  const auto now = std::chrono::steady_clock::now();
  if (now - told_ < std::chrono::seconds(10) && !forced()) return;
  told_ = now;
  const auto ms = [&](double Stats::*of) { return (stats_.*of - told_stats_.*of) * 1000; };
  const auto more = [&](uint64_t Stats::*of) { return static_cast<unsigned long long>(stats_.*of - told_stats_.*of); };
  std::fprintf(stderr, "[picanative] %llu lists in %.0f ms: draws %.0f ms (textures %.0f, new shaders %.0f), sending %.0f ms; %llu draws (%llu set up as an earlier one), "
               "%llu with the general shader, %llu with their own fragment stage alone, %.0f ms waiting for the GPU's pixels, %llu passes (%llu draws depth first), %llu textures made (%llu compressed)\n",
               more(&Stats::lists_run), ms(&Stats::lists), ms(&Stats::record), ms(&Stats::textures), ms(&Stats::pipelines_time),
               ms(&Stats::encode), more(&Stats::draws), more(&Stats::draws_alike), more(&Stats::general), more(&Stats::worked), ms(&Stats::wait), more(&Stats::passes), more(&Stats::depth_first), more(&Stats::textures_decoded),
               more(&Stats::textures_compressed));
  std::fprintf(stderr, "[picanative] of the draws: fitting here %.0f ms, waiting for the other cores' fitting %.0f ms, finding their arrays %.0f ms, their pipelines %.0f ms, "
               "texture chains made again %llu in %.0f ms, vertices on the processor %.0f ms\n", ms(&Stats::fit_here), ms(&Stats::fit_wait), ms(&Stats::shape_time),
               ms(&Stats::pipeline_time), more(&Stats::chains_remade), ms(&Stats::chain_time), ms(&Stats::vertices_time));
  told_stats_ = stats_;
  static double aside = 0, waited = 0; // so far
  static uint64_t submits = 0;
  std::fprintf(stderr, "[picanative] handed to the GPU by a thread of its own: %.0f ms in %llu submits, waited for %.0f ms\n", (gpu_.queue.aside() - aside) * 1000,
               static_cast<unsigned long long>(gpu_.queue.submits() - submits), (gpu_.queue.waited() - waited) * 1000);
  aside = gpu_.queue.aside(), waited = gpu_.queue.waited(), submits = gpu_.queue.submits();
  static double compiled = 0;
  static gpu::CompilersTime then;
  const gpu::CompilersTime spent = gpu::compilers_time();
  std::fprintf(stderr, "[picanative] shaders compiled for %.0f ms: %zu threads ran %.0f ms and waited %.0f ms for a core; %zu to come\n",
               (compile_time_ - compiled) * 1000, spent.threads, (spent.ran - then.ran) * 1000, (spent.waited - then.waited) * 1000, compiling_.size());
  compiled = compile_time_, then = spent;
  for (const auto& [of, spent] : waits_)
    if (spent.second > 0.05)
      std::fprintf(stderr, "[picanative] pixels read back: %s, %u times, %.0f ms\n", of.c_str(), spent.first, spent.second * 1000);
  waits_.clear();
  uint64_t surfaces = 0, shadows = 0, textures = 0, copies = 0;
  for (const auto& [key, s] : surfaces_) surfaces += s->held();
  if (between_)
    for (const auto& [of, s] : between_->shadows) shadows += s->held();
  for (const auto& [key, t] : textures_)
    if (t) textures += t->bytes;
  for (const auto& [place, p] : previous_) copies += p.bytes.size();
  const auto dawn = dawn::native::ComputeEstimatedMemoryUsageInfo(gpu_.device.Get());
  const auto heaps = dawn::native::GetAllocatorMemoryInfo(gpu_.device.Get());
  char text[520];
  std::snprintf(text, sizeof text, "%zu surfaces %.1f MB (%llu dropped), %zu for pictures between %.1f MB, %zu textures %.1f MB (%.1f MB "
                "to compare), %zu pipelines (%zu later, %llu dropped, %llu lightened, %llu leaner); Dawn's textures %.1f MB, buffers %.1f MB, in heaps of %.1f MB",
                surfaces_.size(), megabytes(surfaces), static_cast<unsigned long long>(stats_.surfaces_dropped),
                between_ ? between_->shadows.size() : 0, megabytes(shadows), textures_.size(), megabytes(textures),
                megabytes(copies), pipelines_.size(), later_.size(), static_cast<unsigned long long>(stats_.pipelines_dropped), static_cast<unsigned long long>(stats_.pipelines_lightened), static_cast<unsigned long long>(stats_.pipelines_leaner),
                megabytes(dawn.texturesUsage), megabytes(dawn.buffersUsage), megabytes(heaps.totalAllocatedMemory));
  // the process is looked at on a thread: the system takes its time over it
  const gpu::LowPriorityThreads low;
  std::thread([said = std::string(text)] { tell_process(said); }).detach();
}

// Surfaces the game has stopped drawing into and reading (a buffer freed, or another scene's). One whose pixels memory
// would give back as they are goes at once; the others (drawn at a scale, or at more bits than memory's format keeps)
// only when there are too many, as the game may still show them.
void Renderer::forget_old_surfaces() {
  const uint64_t budget = forced() ? 0 : std::clamp<uint64_t>(device_memory() / 64, 32u << 20, 128u << 20);
  uint64_t all = 0;
  std::vector<Surface*> old;
  for (const auto& [key, s] : surfaces_) {
    all += s->held();
    if (s->used + patience() < tick_) old.push_back(s.get());
  }
  std::set<const Surface*> busy;
  const auto drawn_by = [&](const std::vector<PendingDraw>& draws) {
    for (const PendingDraw& d : draws) busy.insert(d.color), busy.insert(d.depth);
  };
  const auto moved_by = [&](const std::vector<Between::Move>& moves) {
    for (const Between::Move& m : moves) busy.insert(m.surface);
  };
  if (between_) {
    // the shadows are drawn whole each time: only the kept frames still need theirs
    for (const Between::Frame& f : between_->frames) {
      busy.insert(f.from);
      for (const Between::Batch& batch : f.batches) drawn_by(batch.draws), moved_by(batch.moves);
    }
    std::erase_if(between_->shadows, [&](const auto& s) { return s.second->used + patience() < tick_ && !busy.count(s.second.get()); });
    for (const Between::Batch& batch : between_->now) drawn_by(batch.draws), moved_by(batch.moves);
  }
  if (old.empty()) return;
  drawn_by(pending_);
  std::sort(old.begin(), old.end(), [](const Surface* a, const Surface* b) { return a->used < b->used; });
  bool waited = false;
  for (Surface* s : old) {
    if (busy.count(s)) continue;
    if (between_)
      if (const auto shadow = between_->shadows.find(s); shadow != between_->shadows.end()) {
        if (busy.count(shadow->second.get())) continue;
        between_->shadows.erase(shadow); // found by its address, which another surface may get
      }
    const bool exact = (!s->loaded && !s->drawn) || (scale_ == 1 && !s->depth && s->format == ColorFormat::RGBA8);
    bool covered = false, crossed = false;
    for (const auto& [key, o] : surfaces_) {
      if (o.get() == s || !o->drawn || o->address >= s->address + s->bytes() || s->address >= o->address + o->bytes()) continue;
      crossed = true;
      if (o->used > s->used && o->address <= s->address && o->address + o->bytes() >= s->address + s->bytes()) covered = true;
    }
    if (s->drawn && covered) {
      // drawn over since, all of it: on the console nothing of it is left
      s->drawn = false;
      if (s->pending && on_pending) on_pending(s->address, s->bytes(), false);
    } else {
      if (!exact && all <= budget) continue;
      if (s->drawn) {
        if (crossed || waited) continue; // which of the two is the newer is not known; one wait for the GPU at a time
        submit({s});
        if (s->drawn) continue;
        waited = true;
      }
    }
    all -= s->held();
    if (s->view || s->as_color_view)
      std::erase_if(texture_groups_, [&](const auto& g) {
        return std::any_of(g.first.begin(), g.first.begin() + 3,
                           [&](const void* v) { return v && (v == s->view.Get() || v == s->as_color_view.Get()); });
      });
    if (between_) between_->loaded.erase(s);
    ++stats_.surfaces_dropped;
    settled_ = false;
    surfaces_.erase({s->address, s->width, s->height, s->depth, s->depth ? s->depth_format : static_cast<uint32_t>(s->format)});
  }
}

// How many stay: as many as the game draws with, or one for each 16 MB the device has (128 with 2 GB). The general ones
// go last, as they stand in for the others while those are made again.
static size_t pipelines_kept(uint64_t memory) {
  return forced() ? 0 : static_cast<size_t>(std::clamp<uint64_t>(memory >> 24, 96, 1024));
}

void Renderer::forget_old_pipelines() {
  // a draw's own fragment stage served until its whole pipeline was there: not drawn with since, it goes, however few there are
  size_t gone = std::erase_if(pipelines_, [&](const auto& p) { return pace_ != Pace::Slow && p.second.pipeline && soon_made(p.first) && p.second.used + patience() < tick_; });
  for (auto at = replaces_.begin(); at != replaces_.end();) { // one a leaner one has taken the place of
    const auto lean = pipelines_.find(at->first), full = pipelines_.find(at->second);
    const bool done = lean != pipelines_.end() && lean->second.pipeline;
    if (done && full != pipelines_.end() && full->second.used + patience() < tick_) pipelines_.erase(full), ++gone, at = replaces_.erase(at);
    else if (done && full == pipelines_.end()) at = replaces_.erase(at);
    else ++at;
  }
  if (const size_t kept = pipelines_kept(device_memory()); pipelines_.size() > kept) {
    std::vector<std::tuple<bool, uint64_t, const std::string*>> old; // general, last used
    for (const auto& [id, made] : pipelines_)
      if (made.pipeline && made.used + 2 * patience() < tick_) old.push_back({first_needed(id), made.used, &id});
    std::sort(old.begin(), old.end());
    old.resize(std::min(old.size(), pipelines_.size() - kept));
    for (const auto& [general, used, id] : old) pipelines_.erase(pipelines_.find(*id));
    gone += old.size();
  }
  if (!gone) return;
  stats_.pipelines_dropped += gone;
  settled_ = false;
  // the draws met earlier hold theirs as well: with these there, nothing above would be freed
  for (auto& [shape, k] : kept_)
    if (k.tick + kKeptTicks <= tick_) k.pipeline = k.depth = k.stand_in = nullptr;
}

const wgpu::RenderPipeline& Renderer::use(const std::string& id, Made& made) {
  made.used = tick_;
  if (!made.drawn && made.pipeline) made.drawn = true, needed(id);
  used_ = made.pipeline, used_depth_ = made.depth;
  return made.pipeline;
}

// drawn with, or asked for: one that is ready only once its scene is over, or not before the game ends, is made ahead the
// next time as the others are
void Renderer::needed(const std::string& id) {
  if (recipes_path_.empty()) return;
  const auto now = std::chrono::steady_clock::now();
  if (first_use_ == decltype(first_use_){}) first_use_ = now;
  uses_.push_back({hash_of(id), run_, static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::seconds>(now - first_use_).count())});
}

void Renderer::write_uses() {
  if (uses_.empty()) return;
  std::ofstream out(recipes_path_ + ".used", std::ios::binary | std::ios::app);
  out.write(reinterpret_cast<const char*>(uses_.data()), static_cast<std::streamsize>(uses_.size() * sizeof uses_[0]));
  uses_.clear();
}

// each pipeline's last run, and how soon it was drawn with in the recent ones
void Renderer::read_uses(std::unordered_map<uint64_t, Use>& last) {
  const std::string path = recipes_path_ + ".used";
  std::ifstream in(path, std::ios::binary);
  std::vector<Use> all;
  for (Use u; in.read(reinterpret_cast<char*>(&u), sizeof u);) all.push_back(u);
  const bool torn = in.gcount() != 0; // a run that ended while writing
  in.close();
  uint32_t newest = 0;
  for (const Use& u : all) newest = std::max(newest, u.run);
  run_ = newest + 1;
  for (const Use& u : all) {
    const auto [at, added] = last.try_emplace(u.pipeline, u);
    if (added) continue;
    Use& kept = at->second;
    const bool both = kept.run + kRecentRuns >= run_ && u.run + kRecentRuns >= run_;
    const uint32_t second = both ? std::min(kept.second, u.second) : u.run > kept.run ? u.second : kept.second;
    kept.run = std::max(kept.run, u.run), kept.second = second;
  }
  if (!torn && all.size() <= 2 * last.size() + 256) return;
  {
    std::ofstream out(path + ".part", std::ios::binary | std::ios::trunc);
    for (const auto& [pipeline, u] : last) out.write(reinterpret_cast<const char*>(&u), sizeof u);
    if (!out) return;
  }
  std::error_code ignored;
  std::filesystem::rename(path + ".part", path, ignored);
}

size_t Renderer::warm_pipelines(const std::string& path) {
  // beside the official engine's, whose records are its own; from another version of this one: started over
  recipes_path_ = path + ".own";
  std::ifstream in(recipes_path_, std::ios::binary);
  std::string version;
  std::error_code error;
  if (!get_string(in, version) || version != PICANATIVE_RECIPES) {
    in.close();
    std::ofstream out(recipes_path_, std::ios::binary | std::ios::trunc);
    put_string(out, PICANATIVE_RECIPES);
    std::filesystem::remove(recipes_path_ + ".used", error);
    return warm_known();
  }
  // records: id, vertex, fragment, state count, state words. Only their places are kept: the texts are megabytes
  const uint64_t size = std::filesystem::file_size(recipes_path_, error);
  uint64_t whole = static_cast<uint64_t>(in.tellg());
  std::vector<Recipe> found, older;
  for (Recipe r; in;) {
    uint32_t n = 0;
    r.at = whole;
    uint32_t first_word = 0;
    if (!get_string(in, r.id) || !skip_string(in) || !skip_string(in) || !in.read(reinterpret_cast<char*>(&n), 4) || n != 19 ||
        !in.read(reinterpret_cast<char*>(&first_word), 4) || !in.seekg((n - 1) * 4, std::ios::cur) || static_cast<uint64_t>(in.tellg()) > size)
      break;
    whole = static_cast<uint64_t>(in.tellg());
    if (general_one(r.id)) {
      if (r.id.size() > kGeneralId) continue; // an earlier version's general ones, one for each layout
      uint32_t flags = 0;
      std::memcpy(&flags, r.id.data() + 21 * 4, 4);
      if (flags >> 12 & 1) continue; // an earlier version's vertex programs: the processor runs them
      if (flags >> 24 != draw::kGeneralVersion) { // another's text: the same draws with today's
        if ((flags & 0xFFFFFF) == 1) older.push_back(r);
        continue;
      }
    }
    if (all_of_it(r.id)) { // an earlier version's, or a program that cannot be written out: its halves are drawn with
      recipes_known_.insert(r.id);
      continue;
    }
    // the halves where whole ones are slow to make, but for those made already; the whole ones elsewhere (learn_pace)
    if (pace_ == Pace::Slow ? can_be_halved(r.id) && !wholes_made_.count(hash_of(r.id)) : soon_made(r.id) && weighed_ != Weighed::Halves) {
      recipes_known_.insert(r.id);
      continue;
    }
    if (pace_ != Pace::Slow && can_be_halved(r.id)) halved_.insert(r.id); // dropped if they prove slow
    if (recipes_known_.insert(r.id).second && !pipelines_.count(r.id) && !compiling_.count(r.id)) found.push_back(r);
  }
  in.close();
  // a torn last one (a run that crashed) is dropped: what is added after it could not be read
  if (whole < size) std::filesystem::resize_file(recipes_path_, whole, error);

  std::unordered_map<uint64_t, Use> last;
  read_uses(last);
  // CTRN_WARM_ONLY: the host makes them all for the disk's cache, the game does not run
  const bool all = std::getenv("CTRN_WARM_ONLY") != nullptr;
  struct Order {
    uint32_t group, run, second; // how many runs ago
    size_t at;
  };
  std::unordered_map<uint64_t, uint32_t> programs; // drawn with in the recent runs: how soon
  const auto recent = [&](const Recipe& r) -> const Use* {
    const auto u = last.find(hash_of(r.id));
    return u != last.end() && u->second.run + kRecentRuns >= run_ ? &u->second : nullptr;
  };
  for (const Recipe& r : found)
    if (const Use* u = recent(r)) {
      const auto [p, added] = programs.try_emplace(program_of(r.id), u->second);
      if (!added) p->second = std::min(p->second, u->second);
    }
  // Before the first picture: the general ones of the programs drawn with soon after it, and the pipelines that were.
  // Then, a program's general one ahead of the others that draw with it, what recent runs used; then the general ones left
  std::vector<Order> order;
  for (size_t i = 0; i < found.size(); ++i) {
    const bool general = first_needed(found[i].id);
    if (all) {
      order.push_back({0, 0, 0, i});
    } else if (last.empty()) { // no record of what was used: the general ones, then the others as they were met
      order.push_back({general ? 0u : 1u, 0, 0, i});
    } else if (general) {
      if (program_of(found[i].id) == 0) { // any program's: a few that draw everything
        order.push_back({0, 0, 0, i});
        continue;
      }
      const auto p = programs.find(program_of(found[i].id));
      order.push_back(p == programs.end() ? Order{4, 0, 0, i} : Order{p->second < kFirstSeconds ? 0u : 2u, 0, p->second, i});
    } else if (const Use* u = recent(found[i])) {
      std::vector<uint32_t> key(found[i].id.size() / 4);
      std::memcpy(key.data(), found[i].id.data(), key.size() * 4);
      if (auto c = draw::Config::from_key(key); c && c->textures && !c->plain_textures) { // the leaner one draws in its place since
        bool replaced = false;
        for (c->plain_textures = 1; c->plain_textures < 16 && !replaced; ++c->plain_textures) {
          key = c->key();
          const auto lean = last.find(hash_of(std::string(reinterpret_cast<const char*>(key.data()), key.size() * 4)));
          replaced = lean != last.end() && lean->second.run > u->run;
        }
        if (replaced) continue;
      }
      order.push_back({u->second < kFirstSeconds ? 1u : 3u, run_ - u->run, u->second, i});
    }
  }
  std::sort(order.begin(), order.end(), [](const Order& a, const Order& b) {
    return std::tie(a.group, a.run, a.second, a.at) < std::tie(b.group, b.run, b.second, b.at);
  });
  std::erase_if(older, [&](Recipe& r) { return !recent(r) || !read_recipe(r); });
  const size_t most = all ? SIZE_MAX : pipelines_kept(device_memory());
  const bool while_playing = std::getenv("PN_WARM_LATER") != nullptr; // the app's: the player did not wait for them
  for (const Order& o : order) {
    Recipe& r = found[o.at];
    if (queued_.size() + later_.size() >= most) break;
    if (o.group > 1 || while_playing) {
      later_.push_back(std::move(r));
      continue;
    }
    if (!suspects_.empty() && !read_recipe(r)) continue; // alone() looks at the texts
    compiling_.emplace(r.id, 0);
    queued_.push_back(std::move(r));
  }
  warm_known(older);
  if (telling())
    std::fprintf(stderr, "[picanative] of %zu pipelines of earlier runs, %zu now and %zu while the game runs\n", found.size(), queued_.size(), later_.size());
  return queued_.size();
}

// The draw states a game is known to use (`<recipes>.generic`, from the engine's tools/known_states: 84 bytes each, a
// program and its fixed functions' words): with them a game never played here has the general pipelines of its whole length
// before its first picture. One of each program first, should there be no time for all
size_t Renderer::warm_known(const std::vector<Recipe>& older) {
  if (std::getenv("PN_NO_KNOWN")) return 0; // the app's, after a start that did not get through them
  std::ifstream in(recipes_path_.substr(0, recipes_path_.size() - 4) + ".generic", std::ios::binary);
  std::vector<std::pair<uint32_t, Recipe>> known;
  uint64_t program = 0;
  std::vector<uint32_t> state(19);
  size_t next = 0;
  std::set<std::string> recipes_new; // not in the file
  const auto another = [&] {
    if (next >= older.size()) return in.read(reinterpret_cast<char*>(&program), 8) && in.read(reinterpret_cast<char*>(state.data()), 19 * 4);
    program = program_of(older[next].id), state = older[next].state, ++next;
    return true;
  };
  // one an earlier run made is among those already, at its place in the order
  const auto add = [&](uint32_t nth, Recipe r) {
    if (pipelines_.count(r.id) || compiling_.count(r.id) || recipes_known_.count(r.id) || !recipes_new.insert(r.id).second) return;
    known.push_back({nth, std::move(r)});
  };
  const auto add_general = [&](uint32_t nth) {
    plain_blend(state);
    state[0] |= kWorked << 8;
    draw::Config c;
    c.general = c.plain_depth = c.worked = true;
    for (const uint32_t lit : {0u, 1u, 2u}) { // not, by one light as most are, any way
      c.lighting = lit != 0, c.one_light = lit == 1;
      const std::vector<uint32_t> key = c.general_key(state);
      add(lit == 2 && nth > 1 ? 4 : nth, {std::string(reinterpret_cast<const char*>(key.data()), key.size() * 4), draw::vertex_wgsl(c, {}), draw::fragment_wgsl(c), state});
    }
  };
  const bool every = std::getenv("CTRN_WARM_ONLY") != nullptr;
  while (another()) {
    if (program <= 1) { // no program in particular: 0 read in the game's files, 1 what most games draw with (for the disk)
      if ((program == 0 || every) && !(state[0] >> 8 & ~kWorked)) add_general(2);
      continue;
    }
    if (state[0] >> 8 & ~kWorked) continue; // (a shadow map or a cube: made when a draw asks)
    add_general(1); // (its program may be one the game makes as it runs, not found in its files: the state is no less used)
  }
  // Then what any game may draw with: the usual ways to put a triangle on the screen (either side of it or both; over what was there, blended, added; against the depth or not)
  constexpr uint32_t kBlends[][3] = {{0, 0, 0}, {5, 6, 1}, {5, 2, 1}}; // source, destination, on: none, by alpha, added by alpha
  constexpr uint32_t kDepths[][2] = {{1, 2}, {0, 2}, {0, 8}};          // written; less, or always
  for (const auto& blend : kBlends)
    for (const auto& depth : kDepths)
      for (uint32_t cull = 1; cull <= 3; ++cull) {
        state = {cull, 1, 15, blend[2], blend[2], blend[0], blend[1], blend[2], blend[0], blend[1], depth[0], depth[1], 0, 0, 0, 0, 0, 0, 0};
        add_general(2);
      }
  std::stable_sort(known.begin(), known.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  const size_t most = std::getenv("CTRN_WARM_ONLY") ? SIZE_MAX : pipelines_kept(device_memory()); // (for the disk alone)
  size_t taken = 0;
  for (auto& [nth, r] : known) {
    if (queued_.size() + later_.size() >= (nth > 1 ? most / 2 : most)) break; // (what may never be drawn with leaves room for what is)
    if (!compiling_.emplace(r.id, 0).second) continue;
    queued_.push_back(std::move(r)), ++taken;
  }
  if (telling() && !known.empty()) std::fprintf(stderr, "[picanative] %zu general pipelines and vertex programs known (%zu programs), %zu made ahead\n", known.size(), translations_.size(), taken);
  return queued_.size();
}

bool Renderer::read_recipe(Recipe& r) const {
  if (!r.at) return true;
  std::ifstream in(recipes_path_, std::ios::binary);
  in.seekg(static_cast<std::streamoff>(r.at));
  std::string id;
  uint32_t n = 0;
  if (!get_string(in, id) || id != r.id || !get_string(in, r.vertex) || !get_string(in, r.fragment) ||
      !in.read(reinterpret_cast<char*>(&n), 4) || n != 19)
    return false;
  r.state.resize(n);
  if (!in.read(reinterpret_cast<char*>(r.state.data()), n * 4)) return false;
  r.at = 0;
  // its fragment stage as this version writes it: a better text does not cost a player the list of what their game draws with
  std::vector<uint32_t> key(r.id.size() / 4);
  std::memcpy(key.data(), r.id.data(), key.size() * 4);
  if (const auto c = draw::Config::from_key(key)) r.fragment = draw::fragment_wgsl(*c);
  return true;
}

void Renderer::start_later() {
  while (!later_.empty()) {
    Recipe r = std::move(later_.front());
    later_.pop_front();
    if (pipelines_.count(r.id) || compiling_.count(r.id)) continue;
    if (pace_ == Pace::Slow && halved_.count(r.id) && !wholes_made_.count(hash_of(r.id))) continue;
    if (pipelines_.size() >= pipelines_kept(device_memory()) || !read_recipe(r)) return later_.clear();
    compiling_.emplace(r.id, 0);
    return start_pipeline(r, true);
  }
}

} // namespace picanative
