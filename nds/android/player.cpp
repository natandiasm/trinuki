// What the app's DS screen (java/trinuki/menu/DsActivity.java) calls: a game opened, a picture and its sound at a time.
#include <dlfcn.h>
#include <fcntl.h>
#include <jni.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "ds.hpp"
#include "gpu.hpp"
#ifdef __ANDROID__
#include <android/native_window_jni.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;

std::string save_path, seen_path;
int until_saved;  // pictures before what changed is written: a game saves in many small pieces
ds::Picture picture;
int pictures;
bool by_itself;      // the 3D's fineness goes down when it is too heavy
int heavy_seconds;
ds::Gpu gpu;         // of the drawing's thread
struct Painted {     // since the last line of the log, by the graphics chip
  std::mutex its;
  int pictures = 0;
  double drawing = 0, waiting = 0, chip = 0;
} painted;
int slow_chip_seconds;
struct Taken {      // for the drawing's thread
  std::shared_ptr<const ds::GpuPicture> picture;
  ds::Repeated repeated;
};
struct {            // from the microphone's thread
  std::mutex its;
  std::vector<int16_t> sound;
  std::vector<uint8_t> view;  // (from the camera's)
} taken_in;
#ifdef __ANDROID__
ANativeWindow* window;
#endif
struct Second {
  Clock::time_point since = Clock::now();
  int pictures = 0;
  double total = 0, worst = 0;
  uint64_t executed = 0, interpreted = 0;
} second;

std::string text(JNIEnv* env, jstring s) {
  const char* c = env->GetStringUTFChars(s, nullptr);
  std::string out = c;
  env->ReleaseStringUTFChars(s, c);
  return out;
}

// whole or not at all
bool put(const std::string& path, const std::vector<uint8_t>& bytes) {
  const std::string part = path + ".part";
  FILE* f = std::fopen(part.c_str(), "wb");
  if (!f) return false;
  bool well = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size() && !std::fflush(f) && !fsync(fileno(f));
  well = !std::fclose(f) && well;
  return well && !std::rename(part.c_str(), path.c_str());
}

// A file read once, by the way, so that it is in memory when it is needed: the game would wait for the storage each time
// it comes to code that has not run yet
void read_ahead(const std::string& path) {
  std::thread([path] {
    const int f = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0) return;
    std::vector<char> some(1 << 20);
    while (::read(f, some.data(), some.size()) > 0) {}
    ::close(f);
  }).detach();
}

void write_save() {
  until_saved = 0;
  if (!put(save_path, ds::save)) std::fprintf(stderr, "ds: the save could not be written\n");
  else std::fprintf(stderr, "ds: saved, %zu bytes\n", ds::save.size());
}

}  // namespace

extern "C" {

// null: it goes; else why not
JNIEXPORT jstring JNICALL Java_trinuki_menu_DsActivity_open(JNIEnv* env, jclass, jstring rom, jstring module, jstring save, jstring card, jstring seen, jstring log, jlong clock) {
  if (std::freopen(text(env, log).c_str(), "w", stderr)) std::setvbuf(stderr, nullptr, _IOLBF, 4096);
  const auto no = [&](const std::string& why) {
    std::fprintf(stderr, "window: %s\n", why.c_str());
    return env->NewStringUTF(why.c_str());
  };
  save_path = text(env, save), seen_path = text(env, seen);
  std::string why;
  static std::optional<ds::Rom> game;  // the engine reads it as it goes
  game = ds::load_rom(text(env, rom), why);
  if (!game) return no(why);
  ds::save = ds::read_file(save_path), ds::card_path = text(env, card);
  ds::reset(*game);
  ds::set_clock(clock);
  void* library = dlopen(text(env, module).c_str(), RTLD_NOW);
  const auto its = library ? reinterpret_cast<const DsModule* (*)()>(dlsym(library, "ds_module")) : nullptr;
  if (!its) return no(library ? "this is not a game's code" : dlerror());
  if (!ds::attach(its(), game->sha256, why)) return no(why);
  read_ahead(text(env, module));
  std::fprintf(stderr, "[host] Nintendo DS game, %u pieces of code\n", its()->count);
  second = {};
  return nullptr;
}

// The next picture into `pixels` (256x384, the upper screen first), its sound into `sound`: how many numbers; -1: it stopped
JNIEXPORT jint JNICALL Java_trinuki_menu_DsActivity_picture(JNIEnv* env, jclass, jint buttons, jint x, jint y, jobject pixels, jshortArray sound) {
  ds::set_buttons(uint32_t(buttons) & 0xFFF), ds::set_closed(buttons >> 12 & 1);
  ds::set_touch(x, y);
  const auto worked = [] {  // this thread, in ms
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return double(t.tv_sec) * 1e3 + double(t.tv_nsec) / 1e6;
  };
  const auto before = Clock::now();
  const double worked_before = worked();
  {
    const std::lock_guard<std::mutex> hold(taken_in.its);
    if (!taken_in.sound.empty()) ds::hear(taken_in.sound), taken_in.sound.clear();
    if (!taken_in.view.empty()) ds::see(taken_in.view), taken_in.view.clear();
  }
  ds::run_frame(picture);
  const auto now = Clock::now();
  std::memcpy(env->GetDirectBufferAddress(pixels), &picture, sizeof picture);
  ++pictures;
  if (ds::save_changed) ds::save_changed = false, until_saved = 30;
  else if (until_saved && --until_saved == 0) write_save();

  const double ms = std::chrono::duration<double, std::milli>(now - before).count();
  if (ms > 100) std::fprintf(stderr, "ds: a picture took %.0f ms, %.0f of them at work; %zu pieces of new code so far\n", ms, worked() - worked_before, ds::seen_code().size());
  second.total += ms, second.worst = std::max(second.worst, ms), ++second.pictures;
  if (const double passed = std::chrono::duration<double>(now - second.since).count(); passed >= 1) {
    ds::card_keep();
    uint64_t executed = 0, interpreted = 0;
    for (const auto& p : ds::processors) executed += p.executed, interpreted += p.interpreted;
    const uint64_t did = executed - second.executed, slow = interpreted - second.interpreted;
    char drawn[160] = "";
    double chip = 0;
    bool missed = false;  // some were not shown
    if (const std::lock_guard<std::mutex> hold(painted.its); painted.pictures) {
      const double n = painted.pictures;
      chip = painted.chip / n, missed = n < 0.93 * second.pictures * std::max(1, ds::pictures_each);
      std::snprintf(drawn, sizeof drawn, "shown %.1f/s (drawing %.1f ms, the chip %.1f, waiting for the screen %.1f), ", n / passed, painted.drawing / n, chip, painted.waiting / n);
      painted.pictures = 0, painted.drawing = painted.waiting = painted.chip = 0;
    }
    std::fprintf(stderr, "[fps] %smade %.1f/s, %.1f ms a picture (worst %.1f), %.1f %% native\n", drawn, second.pictures / passed, second.total / second.pictures, second.worst,
                 did ? 100.0 - 100.0 * double(std::min(slow, did)) / double(did) : 100.0);
    slow_chip_seconds = missed && chip > 12.0 / std::max(1, ds::pictures_each) ? slow_chip_seconds + 1 : 0;
    if (slow_chip_seconds == 3 && by_itself && ds::to_gpu && ds::gpu_scale > 2) {
      --ds::gpu_scale, slow_chip_seconds = 0;
      std::fprintf(stderr, "ds: the 3D goes to %dx: more is too heavy for this graphics chip\n", ds::gpu_scale);
    }
    // a picture has 16.7 ms, and the screen's drawing needs some; one slow second (a place that loads) says nothing
    heavy_seconds = second.total / second.pictures > 14 ? heavy_seconds + 1 : 0;
    if (heavy_seconds == 3 && by_itself && ds::fineness > 1) {
      ds::fineness = 1, ds::smooth_edges = false, heavy_seconds = 0;
      std::fprintf(stderr, "ds: the 3D goes to the console's own resolution: too heavy for this device\n");
    } else if (heavy_seconds == 3 && ds::round_models) {
      ds::round_models = false, heavy_seconds = 0;
      std::fprintf(stderr, "ds: the models are no longer rounder: too heavy for this device\n");
    } else if (heavy_seconds == 3 && ds::pictures_each > 1) {  // the game's own speed comes first
      --ds::pictures_each, heavy_seconds = 0;
      std::fprintf(stderr, "ds: only %d pictures a second: more are too heavy for this device\n", 60 * ds::pictures_each);
    }
    second = {now, 0, 0, 0, executed, interpreted};
  }

  const jsize n = std::min<jsize>(env->GetArrayLength(sound), jsize(ds::sound.size()));
  env->SetShortArrayRegion(sound, 0, n, ds::sound.data());
  ds::sound.clear();
  for (int c = 0; c < 2; ++c)
    if (ds::processors[c].dead) {
      std::fprintf(stderr, "[host] stopped after %d frames: the ARM%d met something that is not code\n", pictures, c ? 7 : 9);
      return -1;
    }
  return n;
}

JNIEXPORT void JNICALL Java_trinuki_menu_DsActivity_look(JNIEnv*, jclass, jint scale, jboolean smooth, jboolean far, jboolean edges, jboolean round, jboolean wide, jint each, jboolean gpu) {
  by_itself = scale == 0, heavy_seconds = slow_chip_seconds = 0;
  const int shown = std::clamp(scale == 0 ? 2 : int(scale), 1, 4);
  // the graphics chip draws it at any size; what is left to the processor is what the game reads back
  ds::to_gpu = gpu, ds::gpu_scale = scale == 0 ? 4 : shown;
  ds::fineness = gpu ? 1 : shown * (edges ? 2 : 1), ds::smooth_edges = edges, ds::smooth_textures = smooth, ds::clean_far = far, ds::round_models = round, ds::side = wide ? ds::kSide : 0;
  ds::pictures_each = std::clamp(int(each), 0, ds::kMostPictures);
  std::fprintf(stderr, "ds: 3D at %dx%s by the %s, textures %s%s, edges %s, models %s, %s, %d pictures a second%s\n", gpu ? ds::gpu_scale : shown, by_itself ? " (automatic)" : "", gpu ? "graphics chip" : "processor", smooth ? "smooth" : "as they are", far ? " and clean from afar" : "",
               edges ? "smooth" : "as they are", round ? "rounder" : "as they are", wide ? "16:9" : "4:3", 60 * std::max(1, ds::pictures_each),
               ds::pictures_each ? ", with pictures in between" : "");
}

// Whether the game asks for the microphone; what it takes, from a thread of its own
JNIEXPORT jboolean JNICALL Java_trinuki_menu_DsActivity_listens(JNIEnv*, jclass) { return ds::listens(); }
JNIEXPORT void JNICALL Java_trinuki_menu_DsActivity_hear(JNIEnv* env, jclass, jshortArray sound, jint n) {
  const std::lock_guard<std::mutex> hold(taken_in.its);
  if (taken_in.sound.size() > size_t(ds::kHeardRate)) taken_in.sound.clear();  // the game holds still
  const size_t before = taken_in.sound.size();
  taken_in.sound.resize(before + size_t(n));
  env->GetShortArrayRegion(sound, 0, n, taken_in.sound.data() + before);
}

// Which camera the game looks through; what it sees, from a thread of its own: turned upright, and the middle of it
JNIEXPORT jint JNICALL Java_trinuki_menu_DsActivity_looksThrough(JNIEnv*, jclass) { return ds::looks_through(); }
JNIEXPORT void JNICALL Java_trinuki_menu_DsActivity_see(JNIEnv* env, jclass, jobject bright, jobject blue, jobject red, jint row, jint color_row, jint color_step, jint wide, jint high, jint turn) {
  const auto plane = [&](jobject b) { return static_cast<const uint8_t*>(env->GetDirectBufferAddress(b)); };
  const uint8_t *y = plane(bright), *u = plane(blue), *v = plane(red);
  const jlong colors = jlong(high / 2 - 1) * color_row + jlong(wide / 2 - 1) * color_step + 1;
  if (!y || !u || !v || wide < 2 || high < 2 || row < wide || color_step < 1 || env->GetDirectBufferCapacity(bright) < jlong(high - 1) * row + wide ||
      std::min(env->GetDirectBufferCapacity(blue), env->GetDirectBufferCapacity(red)) < colors)
    return;
  const bool lies = turn == 90 || turn == 270;
  const int up_wide = lies ? high : wide, up_high = lies ? wide : high;
  const int part_wide = std::min(up_wide, up_high * 4 / 3), part_high = std::min(up_high, up_wide * 3 / 4);
  static std::mutex one;  // (one camera goes as another comes)
  static std::vector<uint8_t> view;
  const std::lock_guard<std::mutex> alone(one);
  view.resize(size_t(ds::kSeenWide * ds::kSeenHigh * 2));
  uint8_t* to = view.data();
  for (int i = 0; i < ds::kSeenHigh; ++i) {
    const int b = (up_high - part_high) / 2 + i * part_high / ds::kSeenHigh;
    for (int j = 0; j < ds::kSeenWide; ++j, to += 2) {
      const int a = (up_wide - part_wide) / 2 + j * part_wide / ds::kSeenWide;
      const int sx = turn == 90 ? b : turn == 180 ? wide - 1 - a : turn == 270 ? wide - 1 - b : a;
      const int sy = turn == 90 ? high - 1 - a : turn == 180 ? high - 1 - b : turn == 270 ? a : b;
      const size_t color = size_t(std::min(sy / 2, high / 2 - 1)) * size_t(color_row) + size_t(std::min(sx / 2, wide / 2 - 1)) * size_t(color_step);
      to[0] = y[size_t(sy) * size_t(row) + size_t(sx)], to[1] = (j & 1 ? v : u)[color];
    }
  }
  const std::lock_guard<std::mutex> hold(taken_in.its);
  taken_in.view.swap(view);
}

// The last picture with its 3D as it is shown; `which`: of the ones in between, the last being the game's own. 0: none
JNIEXPORT jint JNICALL Java_trinuki_menu_DsActivity_finer(JNIEnv* env, jclass, jobject pixels, jint which) {
  if (which < 0 || which >= ds::solid_views) return 0;
  const ds::FinePicture& f = ds::fine_pictures[size_t(which)];
  const size_t size = f.pixels.size() * 4;
  if (!f.screen || size > size_t(env->GetDirectBufferCapacity(pixels))) return 0;
  std::memcpy(env->GetDirectBufferAddress(pixels), f.pixels.data(), size);
  return jint(f.scale * 4 + f.screen);  // (how wide it is, whoever asked for it knows)
}

// The last picture for the graphics chip, one of those to show: to be drawn, then given back. 0: no more of them
JNIEXPORT jlong JNICALL Java_trinuki_menu_DsActivity_take(JNIEnv*, jclass, jint which) {
  if (!ds::to_gpu || which < 0 || which >= ds::solid_views || !ds::gpu_pictures[size_t(which)] || !ds::gpu_pictures[size_t(which)]->layers) return 0;
  return reinterpret_cast<jlong>(new Taken{ds::gpu_pictures[size_t(which)], ds::gpu_repeated[size_t(which)]});
}

JNIEXPORT void JNICALL Java_trinuki_menu_DsActivity_giveBack(JNIEnv*, jclass, jlong taken) { delete reinterpret_cast<Taken*>(taken); }

// The three below from the drawing's thread. False: this device's graphics chip is not to be used, the processor draws
JNIEXPORT jboolean JNICALL Java_trinuki_menu_DsActivity_openGpu(JNIEnv* env, jclass, jobject surface) {
#ifdef __ANDROID__
  window = ANativeWindow_fromSurface(env, surface);
  if (window && gpu.open(window)) return true;
  if (window) ANativeWindow_release(window);
  window = nullptr;
  return false;
#else
  (void)env, (void)surface;
  return gpu.open(nullptr);
#endif
}

JNIEXPORT jboolean JNICALL Java_trinuki_menu_DsActivity_paintGpu(JNIEnv* env, jclass, jlong taken, jfloatArray places, jint filter) {
  float at[8] = {};
  env->GetFloatArrayRegion(places, 0, 8, at);
  int wide = 256, tall = 384;
#ifdef __ANDROID__
  wide = ANativeWindow_getWidth(window), tall = ANativeWindow_getHeight(window);
#endif
  const Taken& its = *reinterpret_cast<const Taken*>(taken);
  if (!gpu.draw(*its.picture, at, filter, wide, tall, true, &its.repeated)) return false;
  const std::lock_guard<std::mutex> hold(painted.its);
  ++painted.pictures, painted.drawing += gpu.drawing, painted.waiting += gpu.waiting, painted.chip += gpu.chip;
  return true;
}

JNIEXPORT void JNICALL Java_trinuki_menu_DsActivity_closeGpu(JNIEnv*, jclass) {
  gpu.close();
#ifdef __ANDROID__
  if (window) ANativeWindow_release(window);
  window = nullptr;
#endif
}

// The game is left, or out of sight: nothing is lost if Android ends it. True: it met code not converted yet
JNIEXPORT jboolean JNICALL Java_trinuki_menu_DsActivity_keep(JNIEnv*, jclass) {
  if (ds::save_changed || until_saved) ds::save_changed = false, write_save();
  ds::card_keep();
  std::vector<ds::Seen> all = ds::load_seen(seen_path);
  std::set<std::tuple<int, bool, uint32_t, std::vector<uint8_t>>> known;
  for (const auto& s : all) known.emplace(s.core, s.thumb, s.start, s.bytes);
  const size_t before = all.size();
  for (auto& s : ds::seen_code())
    if (all.size() < 50000 && known.emplace(s.core, s.thumb, s.start, s.bytes).second) all.push_back(std::move(s));
  if (all.size() == before) return false;
  if (ds::save_seen(seen_path + ".part", all)) std::rename((seen_path + ".part").c_str(), seen_path.c_str());
  std::fprintf(stderr, "ds: %zu pieces of new code\n", all.size() - before);
  return true;
}
}
