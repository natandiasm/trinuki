// The port's window, with SDL3 as Aurora has it: the engine's device draws
// the two screens straight into it, and it hands the host the player's
// inputs and plays the console's sound.
#define PICANATIVE_BUILDING
#include "picanative/api.h"

#include "engine.hpp"
#include "pads.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <ctime>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <fstream>
#include <thread>
#include <vector>

#if defined(__ANDROID__)
#include <android/native_window.h>
#endif

using namespace picanative;

namespace {

#if defined(__ANDROID__)
// A second display (the AYN Thor's lower screen): its native window, which
// the app's Java side hands over (pn_android_second_screen); the console's
// bottom screen goes there and the main window keeps the top one.
struct Second {
  std::mutex lock; // held while the window draws into it, or changes it
  ANativeWindow* given = nullptr;
  bool changed = false;
  bool touching = false;
  float u = 0, v = 0; // the finger, across the display (0..1)
} second;
#endif

// The LCD as the console scans it: a framebuffer is column-major, each
// column a line of 240 pixels from the bottom up (zakuro's read_screen).
// p: LCD width, stride, format.
const char* kPresentWgsl = R"(
@group(0) @binding(0) var<storage, read> fb: array<u32>;
@group(0) @binding(1) var<uniform> p: vec4u;
struct V { @builtin(position) position: vec4f, @location(0) uv: vec2f, }
@vertex fn vs(@builtin(vertex_index) i: u32) -> V {
  let uv = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
  var v: V;
  v.position = vec4f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
  v.uv = uv;
  return v;
}
fn byte(at: u32) -> u32 { return (fb[at >> 2u] >> ((at & 3u) * 8u)) & 0xFFu; }
fn five(c: u32) -> f32 { return f32((c << 3u) | (c >> 2u)) / 255.0; }
fn pixel(xi: i32, yi: i32) -> vec3f {
  let x = u32(clamp(xi, 0, i32(p.x) - 1));
  let y = u32(clamp(yi, 0, 239));
  let format = p.z & 7u;
  let bpp = select(2u, select(3u, 4u, format == 0u), format <= 1u);
  let at = x * p.y + (239u - y) * bpp;
  switch format {
    case 0u: { return vec3f(f32(byte(at + 3u)), f32(byte(at + 2u)), f32(byte(at + 1u))) / 255.0; }
    case 1u: { return vec3f(f32(byte(at + 2u)), f32(byte(at + 1u)), f32(byte(at))) / 255.0; }
    case 2u: {
      let c = byte(at) | (byte(at + 1u) << 8u);
      let g = (c >> 5u) & 63u;
      return vec3f(five(c >> 11u), f32((g << 2u) | (g >> 4u)) / 255.0, five(c & 31u));
    }
    case 3u: {
      let c = byte(at) | (byte(at + 1u) << 8u);
      return vec3f(five(c >> 11u), five((c >> 6u) & 31u), five((c >> 1u) & 31u));
    }
    default: {
      let c = byte(at) | (byte(at + 1u) << 8u);
      return vec3f(f32(c >> 12u), f32((c >> 8u) & 15u), f32((c >> 4u) & 15u)) / 15.0;
    }
  }
}
fn luma(c: vec3f) -> f32 { return dot(c, vec3f(0.299, 0.587, 0.114)); }
// the scanlines: a dark line on the last window pixels of each of the console's 240 rows, one pixel wide (a fifth
// of a row at least, half at most), its edge smoothed at sizes between whole multiples. Not sin(fract(row) * pi),
// symmetric: at 2x both pixels of a row took the same value, no line seen
fn scanline(rows: f32) -> f32 {
  let fw = max(fwidth(rows), 1e-4);
  let width = clamp(fw, 0.2, 0.5);
  return 1.0 - 0.35 * clamp((fract(rows) - (1.0 - width)) / fw + 0.5, 0.0, 1.0);
}
// no effect, as by default: made once at the console's size (a pixel is read from the buffer in pieces), then `enlarged`
@fragment fn plain(v: V) -> @location(0) vec4f {
  return vec4f(pixel(i32(min(u32(v.uv.x * f32(p.x)), p.x - 1u)), i32(min(u32(v.uv.y * 240.0), 239u))), 1.0);
}
// p.w: the effects, as the picture's shader has them
@fragment fn fs(v: V) -> @location(0) vec4f {
  let fx = v.uv.x * f32(p.x);
  let fy = v.uv.y * 240.0;
  let x = i32(min(u32(fx), p.x - 1u));
  let y = i32(min(u32(fy), 239u));
  var c = pixel(x, y);
  let e = p.w;
  if ((e & 3u) != 0u) {
    let n = pixel(x, y - 1); let s = pixel(x, y + 1); let r = pixel(x + 1, y); let l = pixel(x - 1, y);
    if ((e & 1u) != 0u) {
      let ln = luma(n); let ls = luma(s); let lr = luma(r); let ll = luma(l); let lc = luma(c);
      let range = max(max(max(ln, ls), max(lr, ll)), lc) - min(min(min(ln, ls), min(lr, ll)), lc);
      if (range > max(0.0312, 0.125 * max(lc, max(max(ln, ls), max(lr, ll))))) {
        let along_x = abs(ln + ls - 2.0 * lc) >= abs(lr + ll - 2.0 * lc);
        c = mix(c, select((r + l) * 0.5, (n + s) * 0.5, along_x), clamp(range * 2.0, 0.0, 0.5));
      }
    }
    if ((e & 2u) != 0u) { c = clamp(c * 1.6 - (n + s + r + l) * 0.15, vec3f(0.0), vec3f(1.0)); }
  }
  if ((e & 4u) != 0u) {
    c = clamp(mat3x3f(0.86, 0.07, 0.04, 0.10, 0.86, 0.09, 0.04, 0.07, 0.87) * pow(c, vec3f(1.12)), vec3f(0.0), vec3f(1.0));
  }
  if ((e & 8u) != 0u) { c = c * scanline(fy); }
  return vec4f(c, 1.0);
}
)";

// what the last poll read, for a platform layer reading inputs itself
pn_input last_input{};
bool polled = false;

// A picture the engine drew above the console's resolution: the lines a
// transfer took from the surface, sampled straight (an LCD column is a line,
// its rows run up the surface's columns). p.x: flipped.
const char* kPictureWgsl = R"(
@group(0) @binding(0) var picture: texture_2d<f32>;
@group(0) @binding(1) var linear_sampler: sampler;
@group(0) @binding(2) var<uniform> p: vec4u;
struct V { @builtin(position) position: vec4f, @location(0) uv: vec2f, }
@vertex fn vs(@builtin(vertex_index) i: u32) -> V {
  let uv = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
  var v: V;
  v.position = vec4f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
  v.uv = uv;
  return v;
}
// p.y: the filter (0 bilinear, 1 nearest, 2 sharp bilinear); p.z: effects (1 FXAA, 2 sharpen, 4 the 3DS LCD's
// colors, 8 scanlines); all 0 by default: the picture as it was
fn at(t: vec2f) -> vec3f { return textureSampleLevel(picture, linear_sampler, t, 0.0).rgb; }
fn luma(c: vec3f) -> f32 { return dot(c, vec3f(0.299, 0.587, 0.114)); }
// the scanlines: a dark line on the last window pixels of each of the console's 240 rows, one pixel wide (a fifth
// of a row at least, half at most), its edge smoothed at sizes between whole multiples. Not sin(fract(row) * pi),
// symmetric: at 2x both pixels of a row took the same value, no line seen
fn scanline(rows: f32) -> f32 {
  let fw = max(fwidth(rows), 1e-4);
  let width = clamp(fw, 0.2, 0.5);
  return 1.0 - 0.35 * clamp((fract(rows) - (1.0 - width)) / fw + 0.5, 0.0, 1.0);
}
// neither filter nor effect: a phone's GPU spends its time on the game instead
@fragment fn plain(v: V) -> @location(0) vec4f {
  return vec4f(at(vec2f(1.0 - v.uv.y, select(v.uv.x, 1.0 - v.uv.x, p.x != 0u))), 1.0);
}
@fragment fn fs(v: V) -> @location(0) vec4f {
  let t = vec2f(1.0 - v.uv.y, select(v.uv.x, 1.0 - v.uv.x, p.x != 0u));
  let size = vec2f(textureDimensions(picture));
  let texel = t * size;
  let fw = max(fwidth(texel), vec2f(1e-5));
  var uv = t;
  if (p.y == 1u) { uv = (floor(texel) + 0.5) / size; }
  if (p.y == 2u) { uv = (floor(texel) + 0.5 + clamp((fract(texel) - 0.5) / fw, vec2f(-0.5), vec2f(0.5))) / size; }
  var c = at(uv);
  let d = 1.0 / size;
  if ((p.z & 3u) != 0u) {
    let n = at(uv + vec2f(0.0, -d.y)); let s = at(uv + vec2f(0.0, d.y));
    let e = at(uv + vec2f(d.x, 0.0)); let w = at(uv + vec2f(-d.x, 0.0));
    if ((p.z & 1u) != 0u) { // FXAA, its light form: where the contrast is an edge, blend across it
      let ln = luma(n); let ls = luma(s); let le = luma(e); let lw = luma(w); let lc = luma(c);
      let range = max(max(max(ln, ls), max(le, lw)), lc) - min(min(min(ln, ls), min(le, lw)), lc);
      if (range > max(0.0312, 0.125 * max(lc, max(max(ln, ls), max(le, lw))))) {
        let along_x = abs(ln + ls - 2.0 * lc) >= abs(le + lw - 2.0 * lc);
        let blend = select((e + w) * 0.5, (n + s) * 0.5, along_x);
        c = mix(c, blend, clamp(range * 2.0, 0.0, 0.5));
      }
    }
    if ((p.z & 2u) != 0u) { c = clamp(c * 1.6 - (n + s + e + w) * 0.15, vec3f(0.0), vec3f(1.0)); }
  }
  if ((p.z & 4u) != 0u) { // as the console's screen shows it: a little darker, its colors bleeding a little
    let g = pow(c, vec3f(1.12));
    c = clamp(mat3x3f(0.86, 0.07, 0.04, 0.10, 0.86, 0.09, 0.04, 0.07, 0.87) * g, vec3f(0.0), vec3f(1.0));
  }
  if ((p.z & 8u) != 0u) { // lines between the screen's rows (an LCD row is a texel column of the picture)
    c = c * scanline(t.x * 240.0); // the console's rows, whatever the picture's resolution scale
  }
  return vec4f(c, 1.0);
}
)";

// A picture of the console's size over the window, each of its pixels as it is: a phone has thirty times as many, so
// this is one read and nothing else.
const char* kEnlargedWgsl = R"(
@group(0) @binding(0) var picture: texture_2d<f32>;
struct V { @builtin(position) position: vec4f, @location(0) uv: vec2f, }
@vertex fn vs(@builtin(vertex_index) i: u32) -> V {
  let uv = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
  return V(vec4f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0), uv);
}
@fragment fn fs(v: V) -> @location(0) vec4f {
  let size = textureDimensions(picture);
  return textureLoad(picture, min(vec2u(v.uv * vec2f(size)), size - 1u), 0);
}
)";

// A picture made earlier (the queue's), as it is; then what is drawn over the game: pieces of a sheet, each an instance.
const char* kLayerWgsl = R"(
@group(0) @binding(0) var sheet: texture_2d<f32>;
@group(0) @binding(1) var linear_sampler: sampler;
struct V { @builtin(position) position: vec4f, @location(0) uv: vec2f, @location(1) alpha: f32, }
fn corner(i: u32) -> vec2f { return vec2f(f32(i & 1u), f32(i >> 1u)); }
@vertex fn whole(@builtin(vertex_index) i: u32) -> V {
  let c = corner(i);
  return V(vec4f(c.x * 2.0 - 1.0, 1.0 - c.y * 2.0, 0.0, 1.0), c, 1.0);
}
// place: x, y, width, height from the target's top left, each 0 to 1; part: u0, v0, u1, v1
@vertex fn piece(@builtin(vertex_index) i: u32, @location(0) place: vec4f, @location(1) part: vec4f, @location(2) alpha: f32) -> V {
  let c = corner(i);
  let p = place.xy + place.zw * c;
  return V(vec4f(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0), mix(part.xy, part.zw, c), alpha);
}
@fragment fn opaque(v: V) -> @location(0) vec4f { return vec4f(textureSampleLevel(sheet, linear_sampler, v.uv, 0.0).rgb, 1.0); }
@fragment fn over(v: V) -> @location(0) vec4f {
  let c = textureSampleLevel(sheet, linear_sampler, v.uv, 0.0);
  return vec4f(c.rgb, c.a * v.alpha);
}
)";

constexpr int kWidth = 400, kHeight = 480; // the top screen over the bottom one
constexpr int kAudioRate = 32728;          // the DSP's, the CPU clock over 8192

} // namespace

// how fast the processor's cores run now, of what they can: less than all of it under load is a phone that got hot
static std::string processor_speed() {
  std::string text;
  for (int core = 0;; ++core) {
    const std::string at = "/sys/devices/system/cpu/cpu" + std::to_string(core) + "/cpufreq/";
    std::ifstream now(at + "scaling_cur_freq"), limit(at + "scaling_max_freq"), most(at + "cpuinfo_max_freq");
    long n = 0, l = 0, m = 0;
    if (!(now >> n) || !(most >> m)) break;
    limit >> l;
    text += (core ? " " : "") + std::to_string(n / 1000) + "/" + std::to_string((l ? l : m) / 1000) + "/" + std::to_string(m / 1000);
  }
  return text.empty() ? "a speed not told" : text + " MHz (now, allowed, most)";
}

struct pn_window {
  pn_engine* engine = nullptr;
  SDL_Window* window = nullptr;
  wgpu::Surface surface;
  wgpu::TextureFormat format = wgpu::TextureFormat::Undefined;
  int width = 0, height = 0;
  wgpu::PresentMode mode = wgpu::PresentMode::Fifo;
  // from the game's memory, and from a picture on the GPU: whole; red alone, green and blue (an anaglyph's eyes); with
  // no filter nor effect. Made at the first use (screen_pipeline): few games need more than the last
  wgpu::RenderPipeline screen_pipelines[2][4];
  wgpu::ShaderModule screen_modules[2];
  wgpu::RenderPipeline enlarged_pipeline; // over the window, what a plain one drew
  wgpu::Texture plain[4]; // what the plain one from the memory draws into, a slot's: the screen at the console's size
  wgpu::TextureView plain_view[4];
  wgpu::Sampler smooth;
  wgpu::Buffer upload[4]; // per screen, and the top's right eye
  uint32_t upload_size[4] = {};
  std::unique_ptr<Pads> pads;
  // each screen's parameters, a buffer for each slot kept from one picture to the next
  wgpu::Buffer parameters[4];
  uint32_t parameters_now[4][4] = {};

  // pictures made ahead, shown by another thread (pn_window_enqueue_frame_tagged), the oldest first
  struct Made {
    wgpu::Texture texture;
    uint64_t tag = 0;
  };
  static constexpr size_t kQueued = 8;
  std::deque<Made> queue;
  double waited = 0;                // for the GPU, before the picture now shown
  std::vector<wgpu::Texture> spare; // their textures, used again
  size_t spare_least = SIZE_MAX;    // the fewest left over lately: that many were made for a moment that has passed
  int spare_turns = 0;
  wgpu::Texture shown;              // the last one shown, for pn_window_present_again
  // pictures over the game (pn_window_set_overlay)
  pn_overlay_fn overlay = nullptr;
  void* overlay_user = nullptr;
  wgpu::Texture sheet;
  wgpu::BindGroup sheet_group;
  wgpu::Buffer pieces;
  static constexpr int kPieces = 512;
  std::vector<pn_sprite> sprites;
  wgpu::RenderPipeline layer_pipeline, overlay_pipeline;

  int interp_fps = 0, interp_mode = 0;
  double given_time = 0;                      // what the host said last (pn_window_picture_time)
  uint64_t picture = 0;                       // which of the game's frames is shown (Renderer::frame_at)
  double picture_time = 0, picture_lasts = 0; // the game's last picture, and how long after the one before
  int ticks = 0;                              // pictures shown since it
  float part = -1;                            // the one shown last: between two of the game's, or its own (negative)
  // pictures between the game's give way to the game: none for a time where the GPU or this thread cannot keep up
  wgpu::Future handed{};                      // as `sent`, of the picture given to the queue's thread last; and what that took
  double handing = 0;
  wgpu::Future sent{};                        // the GPU's work up to the last picture shown
  uint64_t last = 0;                          // the number of that work in the queue
  wgpu::Future older{};                       // and up to the one before it
  wgpu::Future presented{};                   // the queue's thread's own: the GPU's work up to the last picture it handed over
  int extra = 0, rests = 0, late = 0, good = 0; // times it stopped; turns missed or before that work was done, less the others; in time since
  // where showing the pictures spends its time, in seconds
  struct Spent {
    int pictures = 0, behind = 0;
    double since = 0, gpu = 0, longest = 0, window = 0, drawing = 0, handing = 0; double locked = 0; // of gpu: for the engine, held by the game's thread
    void tell(double now) {
      if (now - since < 10) return;
      static const bool log = std::getenv("PN_LOG_SLOW") != nullptr;
      const double waited = Hold::waited.exchange(0) / 1e6, held = Hold::longest.exchange(0) / 1e6;
      if (log && since > 0 && pictures > 0)
        std::fprintf(stderr, "[picanative] %.0f s, %d pictures shown: the GPU late for %d (%.0f ms, longest %.0f; %.0f of them for the engine), window %.0f ms, drawing %.0f ms, "
                     "handing over %.0f ms; the others waited %.0f ms for the engine (longest %.0f); processor at %s\n", now - since, pictures, behind,
                     gpu * 1e3, longest * 1e3, locked * 1e3, window * 1e3, drawing * 1e3, handing * 1e3, waited, held, processor_speed().c_str());
      *this = {}, since = now;
    }
  } spent;
  pn_screen told[2] = {};                    // the screens pn_window_changed was asked about last, and when it said yes
  double told_time = 0; std::atomic<double> entered{0};       // entered: how long the window took to give its last picture to draw into
  double drop_rest = 1, drop_next = 0;        // one left out when that is long, the display's queue full: not again before
  bool owed = false;                          // ...what was new with it still to show
  double rest = 2, resting_until = 0, asked_time = 0, shown_time = 0, own_time = -1; // own_time: the game's picture last shown as it is
  bool layout_chosen = false;
  // PN_LAYOUT_CUSTOM's, {x, y, width, height} in the console's pixels
  float custom_top[4] = {0, 0, 400, 240}, custom_bottom[4] = {40, 240, 320, 240};
  SDL_AudioStream* audio = nullptr;
  bool touching = false;
  float touch_x = 0, touch_y = 0; // window pixels

  // where the screens go in the window, letterboxed at its aspect
  // where the screens go in the window: each layout's own arrangement (in
  // the console's pixels), as large as the window allows, centred; a hidden
  // screen has no size
  int layout = PN_LAYOUT_STACKED;
  uint32_t filter = 0, effects = 0; // pn_window_set_filter
  int stereo = 0;                    // pn_window_set_stereo
  bool shot_asked = false;           // F12
  struct Rect {
    float x, y, w, h;
  };
#if defined(__ANDROID__)
  ANativeWindow* second_window = nullptr;
  wgpu::Surface second_surface;
  int second_width = 0, second_height = 0;
  bool second_on() const { return second_surface != nullptr; }
#else
  bool second_on() const { return false; }
#endif
  // the bottom screen on the second display, as large as it allows, centred
  Rect second_place() const {
#if defined(__ANDROID__)
    const float scale = std::min(second_width / 320.0f, second_height / 240.0f);
    return {(second_width - 320 * scale) / 2, (second_height - 240 * scale) / 2, 320 * scale, 240 * scale};
#else
    return {0, 0, 0, 0};
#endif
  }
  void screens(Rect out[2]) const {
    Rect top{0, 0, 400, 240}, bottom{40, 240, 320, 240};
    float cw = 400, ch = 480;
    int now = second_on() ? PN_LAYOUT_TOP_ONLY : layout; // with a second display, the bottom screen is there
    if (now == PN_LAYOUT_AUTO) // the one that shows the screens larger
      now = std::min(width / 720.0f, height / 240.0f) > std::min(width / 400.0f, height / 480.0f) ? PN_LAYOUT_SIDE_BY_SIDE : PN_LAYOUT_STACKED;
    float left = 0, upper = 0; // of what the screens cover
    switch (now) {
    case PN_LAYOUT_SIDE_BY_SIDE: bottom = {400, 0, 320, 240}, cw = 720, ch = 240; break;
    case PN_LAYOUT_LARGE_TOP: bottom = {400, 120, 160, 120}, cw = 560, ch = 240; break; // the bottom at half size
    case PN_LAYOUT_TOP_ONLY: bottom = {0, 0, 0, 0}, cw = 400, ch = 240; break;
    case PN_LAYOUT_CUSTOM: {
      const float *t = custom_top, *b = custom_bottom;
      top = {t[0], t[1], t[2], t[3]}, bottom = {b[0], b[1], b[2], b[3]};
      const Rect& any = t[2] > 0 ? top : bottom;
      float right = any.x + any.w, lower = any.y + any.h;
      left = any.x, upper = any.y;
      if (t[2] > 0 && b[2] > 0)
        left = std::min(top.x, bottom.x), upper = std::min(top.y, bottom.y),
        right = std::max(top.x + top.w, bottom.x + bottom.w), lower = std::max(top.y + top.h, bottom.y + bottom.h);
      cw = std::max(right - left, 1.0f), ch = std::max(lower - upper, 1.0f);
      break;
    }
    default: break;
    }
    const float scale = std::min(width / cw, height / ch);
    const float ox = (width - cw * scale) / 2, oy = (height - ch * scale) / 2;
    for (int i = 0; i < 2; ++i) {
      const Rect& r = i ? bottom : top;
      out[i] = {ox + (r.x - left) * scale, oy + (r.y - upper) * scale, r.w * scale, r.h * scale};
    }
  }
  bool fullscreen = false;

  // a surface on the window's native window; Android takes it away in the
  // background and gives another back (attach again then)
  bool attach() {
    gpu::Context& g = engine->gpu;
    const SDL_PropertiesID properties = SDL_GetWindowProperties(window);
#if defined(_WIN32)
    wgpu::SurfaceSourceWindowsHWND source{};
    source.hwnd = SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    source.hinstance = SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, nullptr);
#elif defined(__ANDROID__)
    wgpu::SurfaceSourceAndroidNativeWindow source{};
    source.window = SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
    if (!source.window) return false;
    native = source.window;
#elif defined(__linux__)
    // X11 (Wayland through its X server: SDL_VIDEO_DRIVER=x11)
    wgpu::SurfaceSourceXlibWindow source{};
    source.display = SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
    source.window = static_cast<uint64_t>(SDL_GetNumberProperty(properties, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    if (!source.display) return false;
#else
#error "picanative's window: no surface for this platform yet"
#endif
    wgpu::SurfaceDescriptor sd{};
    sd.nextInChain = &source;
    surface = g.instance.CreateSurface(&sd);
    wgpu::SurfaceCapabilities capabilities;
    if (!surface || !surface.GetCapabilities(g.adapter, &capabilities) || capabilities.formatCount == 0) {
      surface = nullptr;
      return false;
    }
    // the screens' colors as they are: a format that does not convert them to sRGB
    format = capabilities.formats[0];
    for (size_t i = 0; i < capabilities.formatCount; ++i)
      if (capabilities.formats[i] == wgpu::TextureFormat::BGRA8Unorm ||
          capabilities.formats[i] == wgpu::TextureFormat::RGBA8Unorm) {
        format = capabilities.formats[i];
        break;
      }
    configure();
    return true;
  }
  void detach() {
    if (surface) engine->gpu.queue.settle(), surface.Unconfigure(); // (its last picture may be on its way to it)
    surface = nullptr;
  }

#if defined(__ANDROID__)
  void* native = nullptr; // the native window the surface is on
  // the focus back: a surface again if the old one was lost, or on the
  // window Android made meanwhile (one window takes one surface at a time)
  void reattach() {
    void* now = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
    if (surface && now == native) return;
    detach();
    attach();
  }
  // the second display's window changed (second.lock held): let the old one
  // go, without touching it (it may be gone), and draw into the new one
  void second_change() {
    if (second.given && second.given == second_window && second_surface) {
      // the same window, resized: one window takes one surface at a time
      ANativeWindow_release(second.given);
      second.given = nullptr;
      second.changed = false;
      second_width = ANativeWindow_getWidth(second_window);
      second_height = ANativeWindow_getHeight(second_window);
      second_configure();
      return;
    }
    if (second_surface) engine->gpu.queue.settle(), second_surface.Unconfigure();
    second_surface = nullptr;
    if (second_window) ANativeWindow_release(second_window);
    second_window = second.given;
    second.given = nullptr;
    second.changed = false;
    if (!second_window) return;
    gpu::Context& g = engine->gpu;
    wgpu::SurfaceSourceAndroidNativeWindow source{};
    source.window = second_window;
    wgpu::SurfaceDescriptor sd{};
    sd.nextInChain = &source;
    wgpu::Surface made = g.instance.CreateSurface(&sd);
    wgpu::SurfaceCapabilities capabilities;
    if (!made || !made.GetCapabilities(g.adapter, &capabilities)) return;
    // the same format as the main window's: its pipelines draw there too
    bool format_ok = false, mailbox = false;
    for (size_t i = 0; i < capabilities.formatCount; ++i) format_ok |= capabilities.formats[i] == format;
    for (size_t i = 0; i < capabilities.presentModeCount; ++i)
      mailbox |= capabilities.presentModes[i] == wgpu::PresentMode::Mailbox;
    if (!format_ok) {
      std::fprintf(stderr, "picanative: the second display does not take the main window's format\n");
      return;
    }
    second_width = ANativeWindow_getWidth(second_window);
    second_height = ANativeWindow_getHeight(second_window);
    // the main window paces the frames: this one does not wait a second time
    second_mode = mailbox ? wgpu::PresentMode::Mailbox : wgpu::PresentMode::Fifo;
    second_surface = made;
    second_configure();
  }
  wgpu::PresentMode second_mode = wgpu::PresentMode::Fifo;
  void second_configure() {
    wgpu::SurfaceConfiguration config{};
    config.device = engine->gpu.device;
    config.format = format;
    config.width = static_cast<uint32_t>(std::max(second_width, 1));
    config.height = static_cast<uint32_t>(std::max(second_height, 1));
    config.presentMode = second_mode;
    engine->gpu.queue.settle();
    second_surface.Configure(&config);
  }
#endif

  void configure() {
    if (!surface) return;
    SDL_GetWindowSizeInPixels(window, &width, &height);
    wgpu::SurfaceConfiguration config{};
    config.device = engine->gpu.device;
    config.format = format;
    config.width = static_cast<uint32_t>(std::max(width, 1));
    config.height = static_cast<uint32_t>(std::max(height, 1));
    config.presentMode = mode; // Fifo: paced by the display; or the host paces it
    engine->gpu.queue.settle();
    surface.Configure(&config);
  }
};

namespace {
constexpr int kWhole = 0, kPlain = 3;

const wgpu::RenderPipeline& screen_pipeline(pn_window* w, bool picture, int kind) {
  wgpu::RenderPipeline& made = w->screen_pipelines[picture][kind];
  if (made) return made;
  const gpu::Context& g = w->engine->gpu;
  wgpu::ShaderModule& module = w->screen_modules[picture];
  if (!module) {
    wgpu::ShaderSourceWGSL wgsl{};
    wgsl.code = picture ? kPictureWgsl : kPresentWgsl;
    wgpu::ShaderModuleDescriptor md{};
    md.nextInChain = &wgsl;
    module = g.device.CreateShaderModule(&md);
  }
  wgpu::ColorTargetState target{};
  target.format = kind == kPlain && !picture ? wgpu::TextureFormat::RGBA8Unorm : w->format;
  if (kind == 1) target.writeMask = wgpu::ColorWriteMask::Red;
  if (kind == 2) target.writeMask = wgpu::ColorWriteMask::Green | wgpu::ColorWriteMask::Blue;
  wgpu::FragmentState fs{};
  fs.module = module;
  fs.entryPoint = kind == kPlain ? "plain" : "fs";
  fs.targetCount = 1;
  fs.targets = &target;
  wgpu::RenderPipelineDescriptor pd{};
  pd.vertex.module = module;
  pd.vertex.entryPoint = "vs";
  pd.fragment = &fs;
  return made = g.device.CreateRenderPipeline(&pd);
}

// the other pipelines that draw the window, for its format (or a picture's)
void make_pipelines(pn_window* w) {
  gpu::Context& g = w->engine->gpu;
  wgpu::ShaderSourceWGSL wgsl{};
  wgsl.code = kEnlargedWgsl;
  wgpu::ShaderModuleDescriptor md{};
  md.nextInChain = &wgsl;
  wgpu::ColorTargetState target{};
  target.format = w->format;
  wgpu::FragmentState fs{};
  fs.module = g.device.CreateShaderModule(&md);
  fs.entryPoint = "fs";
  fs.targetCount = 1;
  fs.targets = &target;
  wgpu::RenderPipelineDescriptor pd{};
  pd.vertex.module = fs.module;
  pd.vertex.entryPoint = "vs";
  pd.fragment = &fs;
  w->enlarged_pipeline = g.device.CreateRenderPipeline(&pd);
  wgpu::SamplerDescriptor sd{};
  sd.magFilter = sd.minFilter = wgpu::FilterMode::Linear;
  w->smooth = g.device.CreateSampler(&sd);
  wgpu::ShaderSourceWGSL layer_wgsl{};
  layer_wgsl.code = kLayerWgsl;
  wgpu::ShaderModuleDescriptor lmd{};
  lmd.nextInChain = &layer_wgsl;
  const wgpu::ShaderModule layer = g.device.CreateShaderModule(&lmd);
  pd.primitive.topology = wgpu::PrimitiveTopology::TriangleStrip;
  pd.vertex.module = fs.module = layer;
  pd.vertex.entryPoint = "whole";
  fs.entryPoint = "opaque";
  w->layer_pipeline = g.device.CreateRenderPipeline(&pd);
  wgpu::VertexAttribute attributes[3] = {};
  attributes[0].format = attributes[1].format = wgpu::VertexFormat::Float32x4;
  attributes[2].format = wgpu::VertexFormat::Float32;
  for (uint32_t i = 0; i < 3; ++i) attributes[i].offset = i * 16, attributes[i].shaderLocation = i;
  static_assert(sizeof(pn_sprite) == 36);
  wgpu::VertexBufferLayout vb{};
  vb.stepMode = wgpu::VertexStepMode::Instance;
  vb.arrayStride = sizeof(pn_sprite);
  vb.attributeCount = 3;
  vb.attributes = attributes;
  pd.vertex.entryPoint = "piece";
  pd.vertex.bufferCount = 1;
  pd.vertex.buffers = &vb;
  wgpu::BlendState blend{};
  blend.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::SrcAlpha, wgpu::BlendFactor::OneMinusSrcAlpha};
  blend.alpha = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One, wgpu::BlendFactor::OneMinusSrcAlpha};
  target.blend = &blend;
  fs.entryPoint = "over";
  w->overlay_pipeline = g.device.CreateRenderPipeline(&pd);
}
} // namespace

extern "C" {

pn_window* pn_window_open(pn_engine* engine, const char* title, uint32_t scale, char* error, uint32_t error_size) {
  auto fail = [&](const std::string& message) -> pn_window* {
    if (error && error_size) std::snprintf(error, error_size, "%s", message.c_str());
    return nullptr;
  };
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_AUDIO)) return fail(SDL_GetError());
  auto w = new pn_window;
  w->engine = engine;
  scale = std::max(scale, 1u);
  w->window = SDL_CreateWindow(title, kWidth * static_cast<int>(scale), kHeight * static_cast<int>(scale),
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY
#if defined(__ANDROID__)
                                   | SDL_WINDOW_FULLSCREEN // the system's bars hidden
#endif
  );
  if (!w->window) {
    delete w;
    return fail(SDL_GetError());
  }
  // PN_WINDOW_AT=x,y: where the window opens (off the screen, for a test that captures it alone)
  if (const char* at = std::getenv("PN_WINDOW_AT")) {
    int x = 0, y = 0;
    if (std::sscanf(at, "%d,%d", &x, &y) == 2) SDL_SetWindowPosition(w->window, x, y);
  }
  Hold hold(engine->lock);
  w->pads = std::make_unique<Pads>();
  if (!w->attach()) {
    SDL_DestroyWindow(w->window);
    delete w;
    return fail("the GPU cannot draw into this window");
  }

  make_pipelines(w);

  SDL_AudioSpec spec{SDL_AUDIO_S16, 2, kAudioRate};
  w->audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
  if (w->audio) SDL_ResumeAudioStreamDevice(w->audio);
  else std::fprintf(stderr, "picanative: no sound (%s)\n", SDL_GetError());
  return w;
}

void pn_window_close(pn_window* w) {
  if (!w) return;
  Hold hold(w->engine->lock);
  w->engine->gpu.queue.settle();
  if (w->audio) SDL_DestroyAudioStream(w->audio);
  w->pads = nullptr;
  w->surface = nullptr;
  if (w->window) SDL_DestroyWindow(w->window), SDL_Quit();
  delete w;
}

static void compose(pn_window* w, const pn_screen screens[2], const wgpu::Texture* target, bool over = false);
int pn_window_shot(pn_window* w, const pn_screen screens[2], const char* path);

} // extern "C"

namespace {
double seconds_now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// the window's next frame, or false with nothing to draw into
// (asked for with the engine free: it waits for the device's lock, which the thread handing work over may hold for long,
// and the game's lists would wait for this one. The surface changes on this thread alone)
bool acquire(pn_window* w, wgpu::SurfaceTexture& frame, Hold& hold) {
  if (!w->surface) return false; // in the background (Android): no window to draw into
  hold.lock.unlock();
  const double asked = seconds_now();
  w->surface.GetCurrentTexture(&frame);
  const double from = seconds_now();
  w->entered = from - asked;
  hold.lock.lock();
  w->spent.locked += seconds_now() - from;
  if (frame.status == wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal ||
      frame.status == wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal)
    return true;
  // lost: Android took the window away; configuring a lost surface loses
  // the GPU device, so let it go until the window has the focus again
  if (frame.status == wgpu::SurfaceGetCurrentTextureStatus::Lost) w->detach();
  else w->configure(); // resized: the next frame shows
  return false;
}

wgpu::BindGroup layer_group(pn_window* w, const wgpu::RenderPipeline& pipeline, const wgpu::Texture& texture) {
  wgpu::BindGroupEntry e[2] = {};
  e[0].binding = 0, e[0].textureView = texture.CreateView();
  e[1].binding = 1, e[1].sampler = w->smooth;
  wgpu::BindGroupDescriptor bd{};
  bd.layout = w->engine->gpu.layout(pipeline);
  bd.entryCount = 2;
  bd.entries = e;
  return w->engine->gpu.device.CreateBindGroup(&bd);
}

// what the host draws over the game, in a pass over the whole window
void draw_overlay(pn_window* w, const gpu::Pass& pass) {
  if (!w->overlay) return;
  pn_window::Rect places[2];
  w->screens(places);
  float at[2][4];
  for (int i = 0; i < 2; ++i) at[i][0] = places[i].x, at[i][1] = places[i].y, at[i][2] = places[i].w, at[i][3] = places[i].h;
  w->sprites.resize(pn_window::kPieces);
  const int count = w->overlay(w->overlay_user, w->width, w->height, at[0], at[1], w->sprites.data(), pn_window::kPieces);
  if (count < 0) {
    w->overlay = nullptr, w->overlay_user = nullptr;
    w->sheet = nullptr, w->sheet_group = nullptr;
    return;
  }
  if (count == 0 || !w->sheet_group || w->width <= 0 || w->height <= 0) return;
  gpu::Context& g = w->engine->gpu;
  const auto n = static_cast<uint32_t>(std::min(count, pn_window::kPieces));
  for (uint32_t i = 0; i < n; ++i) {
    pn_sprite& s = w->sprites[i];
    const auto wide = static_cast<float>(w->width), high = static_cast<float>(w->height);
    s.x /= wide, s.width /= wide, s.y /= high, s.height /= high;
  }
  if (!w->pieces) {
    wgpu::BufferDescriptor bd{};
    bd.size = sizeof(pn_sprite) * pn_window::kPieces;
    bd.usage = wgpu::BufferUsage::Vertex | wgpu::BufferUsage::CopyDst;
    w->pieces = g.device.CreateBuffer(&bd);
  }
  g.queue.WriteBuffer(w->pieces, 0, w->sprites.data(), n * sizeof(pn_sprite));
  pass.SetViewport(0, 0, static_cast<float>(w->width), static_cast<float>(w->height), 0, 1);
  pass.SetPipeline(w->overlay_pipeline);
  pass.SetBindGroup(0, w->sheet_group);
  pass.SetVertexBuffer(0, w->pieces);
  pass.Draw(4, n);
}

// where the next picture is between the game's last two, or negative for the game's own. The game's last picture is
// reached as its successor is due: `count` pictures for each of its own, evenly apart
float between(pn_window* w) {
  if (w->interp_fps <= 0) return -1;
  const double lasts = w->picture_lasts;
  if (lasts <= 0 || lasts > 0.15) return -1; // a stop, a loading
  const int count = std::clamp(static_cast<int>(std::lround(lasts * pn_window_present_hz(w))), 1, 8);
  const int tick = std::min(++w->ticks, count);
  if (w->own_time == w->picture_time) return -1; // the game's own was shown already: not back before it
  float part = static_cast<float>(tick) / static_cast<float>(count);
  if (w->interp_mode == 1) part += 0.5f * static_cast<float>(count - 1) / static_cast<float>(count);
  if (w->interp_mode == 2) part += static_cast<float>(count - 1) / static_cast<float>(count);
  return std::fabs(part - 1.0f) < 0.01f ? -1 : part;
}


void handed(pn_window* w);

// The GPU late on the picture before: the window has none to draw into, and asking it for one, or giving it one, waits
// with the engine held, the game with it. Waited for here first, the engine free but to look. Whether it was late
bool wait_for_gpu(pn_window* w) {
  constexpr double kLongest = 0.25; // seconds: past it something is wrong, and the window is asked all the same
  Hold::showing = true;
  w->engine->gpu.queue.settle(w->last); // the last picture handed over: the window has no other to draw into before
  const double from = seconds_now();
  double locked = 0;
  for (bool behind = false;; behind = true) {
    {
      const double asked = seconds_now();
      Hold hold(w->engine->lock);
      const double now = seconds_now();
      locked += now - asked;
      handed(w);
      w->spent.tell(now);
      // two pictures on their way, not one: the GPU, waited for before this thread drew the next, rested half the time
      // (Luigi's Mansion 2 on an Adreno 619). PN_IN_FLIGHT=1: one
      static const bool one = std::getenv("PN_IN_FLIGHT") && std::atoi(std::getenv("PN_IN_FLIGHT")) == 1;
      const wgpu::Future& done = one ? w->sent : w->older;
      if (!done.id || now - from > kLongest || w->engine->gpu.queue.between([&] { return w->engine->gpu.instance.WaitAny(done, 0) == wgpu::WaitStatus::Success; })) {
        if (behind) ++w->spent.behind, w->spent.gpu += now - from, w->spent.locked += locked, w->spent.longest = std::max(w->spent.longest, now - from);
        // without what this thread waited for the engine: taken for the GPU's, a busy processor had objects left out
        // (Renderer::spare_gpu) and more compilers at work
        w->waited = behind ? std::max(now - from - locked, 0.0) : 0;
        return behind;
      }
    }
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
}

// the window's picture to the display. When it was asked for, was there, and was drawn
// The window's texture goes with it, let go of there after Present: let go of here, as Present destroyed it, the two threads
// counted its references at once, and one of them freed it twice (Mario Kart 7 on an Adreno 619, at its start)
void hand_over(pn_window* w, double asked, double acquired, double drawn, wgpu::Texture&& texture) {
  ++w->spent.pictures, w->spent.window += acquired - asked, w->spent.drawing += drawn - acquired;
  // after its draws, by the thread that hands those over: waited for here, the engine, and the game with it, would wait too
  w->last = w->engine->gpu.queue.later([w, surface = w->surface, texture = std::move(texture)](const wgpu::Queue& queue) mutable {
    const double from = seconds_now();
    // Android's window waits in Present for the GPU to be done with the picture before (two on their way, not three),
    // and Dawn holds the device all that time: every other thread's call to it waited as long (the drawing worker 40 % of
    // its time in Luigi's Mansion 2 on an Adreno 619, to make a buffer). Waited for here first, the device free.
    // PN_PRESENT_WAIT=0: not
    static const bool first = !std::getenv("PN_PRESENT_WAIT") || std::atoi(std::getenv("PN_PRESENT_WAIT")) != 0;
    if (first && w->presented.id) {
      const wgpu::Instance& instance = w->engine->gpu.instance;
      while (instance.WaitAny(w->presented, 0) != wgpu::WaitStatus::Success && seconds_now() - from < 0.25)
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    surface.Present();
    texture = nullptr;
    w->handing = seconds_now() - from; // a driver may wait for the GPU here as well
    w->handed = queue.OnSubmittedWorkDone(wgpu::CallbackMode::WaitAnyOnly, [](wgpu::QueueWorkDoneStatus, wgpu::StringView) {});
    w->presented = w->handed;
  });
}

// what the last hand_over came to, the queue settled
void handed(pn_window* w) {
  if (!w->handed.id) return;
  w->older = std::exchange(w->sent, std::exchange(w->handed, {}));
  w->engine->renderer->gpu_took(std::exchange(w->waited, 0) + w->handing);
  w->spent.handing += w->handing;
}

// a picture made earlier into the window
void show(pn_window* w, const wgpu::Texture texture, Hold& hold) {
  const double asked = seconds_now();
  wgpu::SurfaceTexture frame;
  if (!acquire(w, frame, hold)) return;
  const double acquired = seconds_now();
  gpu::Context& g = w->engine->gpu;
  { // all that holds the window's texture let go of before it is handed over
    const gpu::Encoder encoder;
    wgpu::RenderPassColorAttachment ca{};
    ca.loadOp = wgpu::LoadOp::Clear; // wholly covered: nothing to load
    ca.storeOp = wgpu::StoreOp::Store;
    wgpu::RenderPassDescriptor rp{};
    rp.colorAttachmentCount = 1;
    rp.colorAttachments = &ca;
    const gpu::Pass pass = encoder.BeginRenderPass(&rp, frame.texture);
    pass.SetPipeline(w->layer_pipeline);
    pass.SetBindGroup(0, layer_group(w, w->layer_pipeline, texture));
    pass.Draw(4);
    draw_overlay(w, pass);
    pass.End();
    const gpu::Commands commands = encoder.Finish();
    g.queue.Submit(commands);
  }
  hand_over(w, asked, acquired, seconds_now(), std::move(frame.texture));
}
} // namespace

extern "C" {

int pn_window_changed(pn_window* w, const pn_screen screens[2]) {
  const uint32_t at[4] = {screens[0].address, screens[0].right, screens[1].address, screens[1].right};
  const bool fresh = w->engine->written.take(at) | (std::memcmp(w->told, screens, sizeof w->told) != 0) | std::exchange(w->owed, false);
  std::memcpy(w->told, screens, sizeof w->told);
  const double now = seconds_now();
  if (!fresh && now - w->told_time < 0.03 && now >= w->told_time) return 0;
  if (w->entered.load(std::memory_order_relaxed) > 0.005 && now >= w->drop_next) {
    w->entered = 0, w->owed = fresh, w->drop_next = now + w->drop_rest, w->drop_rest = std::min(w->drop_rest * 2, 64.0);
    return 0;
  }
  if (now - w->drop_next > 30) w->drop_rest = 1;
  w->told_time = now;
  return 1;
}

void pn_window_present(pn_window* w, const pn_screen screens[2]) {
  const bool behind = wait_for_gpu(w);
  Hold hold(w->engine->lock);
  gpu::Context& g = w->engine->gpu;
  const double now = seconds_now();
  if (const uint64_t picture = w->engine->renderer->frame_at(screens[0].address); picture != w->picture) {
    w->picture = picture, w->ticks = 0;
    w->picture_lasts = w->given_time - w->picture_time, w->picture_time = w->given_time;
  }
  const bool rests = w->interp_fps > 0 && now < w->resting_until;
  // the same picture again, or none yet, for what is drawn over it only: 30 times a second at most
  if (w->interp_fps > 0 && (w->picture || !screens[0].address) && w->own_time == w->picture_time && !w->shot_asked && now - w->shown_time < 0.03) return;
  bool late = false;
  if (w->interp_fps > 0 && !rests && w->sent.id && w->extra > 0) // one of the last two was not the game's
    late = now - w->asked_time > 1.6 / pn_window_present_hz(w) || behind;
  w->asked_time = now;
  wgpu::SurfaceTexture frame;
  if (!acquire(w, frame, hold)) return;
  const double acquired = seconds_now();
  w->part = rests ? -1 : between(w);
  Renderer& renderer = *w->engine->renderer;
  if (w->part >= 0 && (w->stereo == 0 || !screens[0].right || screens[0].right == screens[0].address)) {
    const double from = seconds_now();
    if (!renderer.stand_in(screens[0].address, w->part)) w->part = -1;
    if (seconds_now() - from > 0.5 / pn_window_present_hz(w)) late = true; // the game waits for this thread meanwhile
  }
  w->extra = w->part >= 0 ? 2 : std::max(w->extra - 1, 0);
  if (w->part < 0) w->own_time = w->picture_time;
  compose(w, screens, &frame.texture, true);
  renderer.stand_down();
  const double drawn = seconds_now();
  hand_over(w, now, acquired, drawn, std::move(frame.texture));
  if (w->interp_fps > 0) {
    w->shown_time = seconds_now();
    // more late than not
    w->late = std::max(w->late + (late ? 1 : -1), 0), w->good = late ? 0 : w->good + 1;
    if (w->good >= 600) w->rest = 2;
    if (!rests && w->late >= 6) {
      w->resting_until = w->shown_time + w->rest, w->rest = std::min(w->rest * 2, 64.0);
      w->late = w->good = 0, w->sent = w->older = {};
      if (++w->rests <= 3)
        std::fprintf(stderr, "[picanative] no time for pictures between the game's: none for %.0f s\n", w->resting_until - w->shown_time);
    }
  }
  // F12: what the window shows, at its size, into PN_SCREENSHOT_DIR (or Pictures/ctrnative), a BMP by the time
  if (w->shot_asked) {
    w->shot_asked = false;
    std::filesystem::path dir;
    if (const char* d = std::getenv("PN_SCREENSHOT_DIR")) dir = d;
    else if (const char* home = std::getenv("USERPROFILE")) dir = std::filesystem::path(home) / "Pictures" / "ctrnative";
    else dir = "screenshots";
    std::error_code ignored;
    std::filesystem::create_directories(dir, ignored);
    char name[64];
    const std::time_t now = std::time(nullptr);
    std::strftime(name, sizeof name, "%Y-%m-%d_%H-%M-%S.bmp", std::localtime(&now));
    pn_window_shot(w, screens, (dir / name).string().c_str());
  }
}

// the screens drawn into the window's frame, or into a picture (an offscreen window: no second display)
static void compose(pn_window* w, const pn_screen screens[2], const wgpu::Texture* target, bool over) {
  gpu::Context& g = w->engine->gpu;
  Renderer& renderer = *w->engine->renderer;
  // a slot's parameters, sent when they change
  auto uniform_for = [&](int slot, const uint32_t (&now)[4]) {
    wgpu::Buffer& buffer = w->parameters[slot];
    const bool made = !buffer;
    if (made) {
      wgpu::BufferDescriptor ud{};
      ud.size = sizeof now;
      ud.usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst;
      buffer = g.device.CreateBuffer(&ud);
    }
    if (made || std::memcmp(now, w->parameters_now[slot], sizeof now) != 0) {
      std::memcpy(w->parameters_now[slot], now, sizeof now);
      g.queue.WriteBuffer(buffer, 0, now, sizeof now);
    }
    return buffer;
  };
  // one screen into a pass, at a place in its target
  // mask: 0 all colors, 1 red alone, 2 green and blue (an anaglyph's eyes); right: the right eye's picture
  auto draw = [&](const gpu::Pass& pass, int i, const pn_window::Rect& place, int mask = 0,
                  bool right = false) {
    if (place.w <= 0) return; // hidden in this layout
    pn_screen s = screens[i];
    if (right) s.address = s.right;
    const int slot = i + (right ? 2 : 0); // its own upload buffer: both eyes go in one pass
    const bool plain = !mask && !w->effects;
    const uint32_t lcd_width = i == 0 ? 400 : 320;
    const uint32_t format = s.format & 7, bpp = format == 0 ? 4 : format == 1 ? 3 : 2;
    const uint32_t stride = s.stride ? s.stride : 240 * bpp, bytes = stride * lcd_width;
    if (s.address == 0) return; // the LCD is off: the margins' grey
    if (i == 0 && !right) renderer.shows(s.address, stride, format);
    // drawn above the console's resolution: that picture, straight
    bool flipped = false;
    renderer.flush_ops(); // what made the pictures, among the draws waiting
    if (const wgpu::TextureView picture = renderer.picture_view(s.address, flipped)) {
      const wgpu::RenderPipeline& picture_pipeline = screen_pipeline(w, true, mask ? mask : w->filter || w->effects ? kWhole : kPlain);
      const uint32_t parameters[4] = {flipped ? 1u : 0u, w->filter, w->effects, 0};
      const wgpu::Buffer uniform = uniform_for(slot, parameters);
      wgpu::BindGroupEntry e[3] = {};
      e[0].binding = 0, e[0].textureView = picture;
      e[1].binding = 1, e[1].sampler = w->smooth;
      e[2].binding = 2, e[2].buffer = uniform, e[2].size = sizeof parameters;
      wgpu::BindGroupDescriptor bd{};
      bd.layout = g.layout(picture_pipeline);
      bd.entryCount = 3;
      bd.entries = e;
      pass.SetPipeline(picture_pipeline);
      pass.SetBindGroup(0, pass.group(bd));
      pass.SetViewport(place.x, place.y, place.w, place.h, 0, 1);
      pass.Draw(3);
      return;
    }
    // drawn by a transfer on the GPU: shown from there; otherwise from memory
    wgpu::Buffer source = renderer.picture(s.address, bytes);
    if (!source) source = renderer.picture_late(s.address, bytes);
    if (!source) {
      renderer.sync(s.address, bytes);
      const uint32_t padded = (bytes + 3) & ~3u;
      if (w->upload_size[slot] < padded) {
        wgpu::BufferDescriptor bd{};
        bd.size = padded;
        bd.usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopyDst;
        w->upload[slot] = g.device.CreateBuffer(&bd);
        w->upload_size[slot] = padded;
      }
      std::vector<uint8_t> copy(padded, 0);
      if (const uint8_t* from = w->engine->memory.map(s.address, bytes)) std::memcpy(copy.data(), from, bytes);
      else
        for (uint32_t k = 0; k < bytes; ++k)
          if (const uint8_t* b = w->engine->memory.map(s.address + k, 1)) copy[k] = *b;
      g.queue.WriteBuffer(w->upload[slot], 0, copy.data(), padded);
      source = w->upload[slot];
    }
    const uint32_t parameters[4] = {lcd_width, stride, format, w->effects};
    const wgpu::Buffer uniform = uniform_for(slot, parameters);
    wgpu::BindGroupEntry e[2] = {};
    e[0].binding = 0, e[0].buffer = source, e[0].size = (bytes + 3) & ~3u;
    e[1].binding = 1, e[1].buffer = uniform, e[1].size = sizeof parameters;
    const wgpu::RenderPipeline& memory_pipeline = screen_pipeline(w, false, plain ? kPlain : mask); // (0: whole)
    wgpu::BindGroupDescriptor bd{};
    bd.layout = g.layout(memory_pipeline);
    bd.entryCount = 2;
    bd.entries = e;
    if (plain) { // its own pass, sent before this one
      wgpu::Texture& small = w->plain[slot];
      if (!small || small.GetWidth() != lcd_width) {
        wgpu::TextureDescriptor td{};
        td.size = {lcd_width, 240, 1};
        td.format = wgpu::TextureFormat::RGBA8Unorm;
        td.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding;
        small = g.device.CreateTexture(&td), w->plain_view[slot] = small.CreateView();
      }
      const gpu::Encoder encoder;
      wgpu::RenderPassColorAttachment ca{};
      ca.view = w->plain_view[slot];
      ca.loadOp = wgpu::LoadOp::Clear;
      ca.storeOp = wgpu::StoreOp::Store;
      wgpu::RenderPassDescriptor rp{};
      rp.colorAttachmentCount = 1;
      rp.colorAttachments = &ca;
      const gpu::Pass first = encoder.BeginRenderPass(&rp);
      first.SetPipeline(memory_pipeline);
      first.SetBindGroup(0, first.group(bd));
      first.Draw(3);
      first.End();
      const gpu::Commands commands = encoder.Finish();
      g.queue.Submit(commands);
      wgpu::BindGroupEntry shown{};
      shown.binding = 0, shown.textureView = w->plain_view[slot];
      wgpu::BindGroupDescriptor sd{};
      sd.layout = w->enlarged_pipeline.GetBindGroupLayout(0);
      sd.entryCount = 1;
      sd.entries = &shown;
      pass.SetPipeline(w->enlarged_pipeline);
      pass.SetBindGroup(0, pass.group(sd));
    } else {
      pass.SetPipeline(memory_pipeline);
      pass.SetBindGroup(0, pass.group(bd));
    }
    pass.SetViewport(place.x, place.y, place.w, place.h, 0, 1);
    pass.Draw(3);
  };
  // a frame's screens into a target, the margins dark grey
  auto frame_pass = [&](const wgpu::Texture& target, auto&& fill) {
    const gpu::Encoder encoder;
    wgpu::RenderPassColorAttachment ca{};
    ca.loadOp = wgpu::LoadOp::Clear;
    ca.storeOp = wgpu::StoreOp::Store;
    ca.clearValue = {0.094, 0.094, 0.094, 1.0};
    wgpu::RenderPassDescriptor rp{};
    rp.colorAttachmentCount = 1;
    rp.colorAttachments = &ca;
    const gpu::Pass pass = encoder.BeginRenderPass(&rp, target);
    fill(pass);
    pass.End();
    const gpu::Commands commands = encoder.Finish();
    g.queue.Submit(commands);
  };

#if defined(__ANDROID__)
  // the second display first: whether it is there decides the main layout
  {
    std::lock_guard<std::mutex> hold(second.lock);
    if (second.changed) w->second_change();
    if (w->second_surface) {
      wgpu::SurfaceTexture lower;
      w->second_surface.GetCurrentTexture(&lower);
      if (lower.status == wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal ||
          lower.status == wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal) {
        frame_pass(lower.texture, [&](const gpu::Pass& pass) { draw(pass, 1, w->second_place()); });
        g.queue.later([surface = w->second_surface, texture = std::move(lower.texture)](const wgpu::Queue&) mutable { surface.Present(), texture = nullptr; }); // (as in hand_over)
      } else if (lower.status == wgpu::SurfaceGetCurrentTextureStatus::Lost) {
        // its window went away: never configure it again (that loses the device)
        w->second_surface.Unconfigure();
        w->second_surface = nullptr;
      }
    }
  }
#endif

  frame_pass(*target, [&](const gpu::Pass& pass) {
    pn_window::Rect places[2];
    w->screens(places);
    for (int i = 0; i < 2; ++i) {
      // 3D: the top screen's two eyes, when the game draws them
      if (i == 0 && w->stereo && screens[0].right && screens[0].right != screens[0].address) {
        if (w->stereo == 1) {
          draw(pass, 0, places[0], 1, false), draw(pass, 0, places[0], 2, true);
        } else {
          pn_window::Rect left = places[0], right = places[0];
          left.w /= 2, right.w /= 2, right.x += left.w;
          draw(pass, 0, left, 0, false), draw(pass, 0, right, 0, true);
        }
        continue;
      }
      draw(pass, i, places[i]);
    }
    if (over) draw_overlay(w, pass);
  });
}

int pn_window_enqueue_frame_tagged(pn_window* w, const pn_screen screens[2], uint64_t tag) {
  Hold hold(w->engine->lock);
  const auto wide = static_cast<uint32_t>(std::max(w->width, 1)), high = static_cast<uint32_t>(std::max(w->height, 1));
  while (w->queue.size() >= pn_window::kQueued) w->spare.push_back(w->queue.front().texture), w->queue.pop_front();
  std::erase_if(w->spare, [&](const wgpu::Texture& t) { return t.GetWidth() != wide || t.GetHeight() != high; });
  pn_window::Made made;
  made.tag = tag;
  if (!w->spare.empty()) {
    made.texture = w->spare.back();
    w->spare.pop_back();
  } else {
    w->spare_least = 0;
    wgpu::TextureDescriptor td{};
    td.size = {wide, high, 1};
    td.format = w->format;
    td.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding;
    made.texture = w->engine->gpu.device.CreateTexture(&td);
  }
  // each is as large as the display (10 MB at 2400x1080): those that nothing took for some seconds are given back, but one
  w->spare_least = std::min(w->spare_least, w->spare.size());
  if (++w->spare_turns >= 300) {
    if (w->spare_least > 1) {
      w->spare.resize(w->spare.size() - (w->spare_least - 1));
      w->engine->renderer->dropped();
    }
    w->spare_least = SIZE_MAX, w->spare_turns = 0;
  }
  compose(w, screens, &made.texture);
  w->queue.push_back(std::move(made));
  return static_cast<int>(w->queue.size());
}

int pn_window_present_queued_tagged(pn_window* w, uint64_t* tag) {
  wait_for_gpu(w);
  Hold hold(w->engine->lock);
  if (w->queue.empty()) return -1;
  const pn_window::Made made = std::move(w->queue.front());
  w->queue.pop_front();
  if (tag) *tag = made.tag;
  show(w, made.texture, hold);
  if (w->shown) w->spare.push_back(w->shown);
  w->shown = made.texture;
  return static_cast<int>(w->queue.size());
}

void pn_window_present_again(pn_window* w) {
  wait_for_gpu(w);
  Hold hold(w->engine->lock);
  if (w->shown) show(w, w->shown, hold);
}

int pn_window_queue_keep(pn_window* w, int count) {
  Hold hold(w->engine->lock);
  int given_up = 0;
  for (; w->queue.size() > static_cast<size_t>(std::max(count, 0)); ++given_up)
    w->spare.push_back(w->queue.front().texture), w->queue.pop_front();
  return given_up;
}

void pn_window_clear_queue(pn_window* w) { pn_window_queue_keep(w, 0); }

void pn_window_set_overlay(pn_window* w, const uint8_t* pixels, uint32_t width, uint32_t height, pn_overlay_fn draw, void* user) {
  Hold hold(w->engine->lock);
  w->sheet = nullptr, w->sheet_group = nullptr;
  w->overlay = pixels ? draw : nullptr, w->overlay_user = user;
  if (!pixels || !width || !height) return;
  gpu::Context& g = w->engine->gpu;
  wgpu::TextureDescriptor td{};
  td.size = {width, height, 1};
  td.format = wgpu::TextureFormat::RGBA8Unorm;
  td.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
  w->sheet = g.device.CreateTexture(&td);
  wgpu::TexelCopyTextureInfo to{};
  to.texture = w->sheet;
  wgpu::TexelCopyBufferLayout layout{};
  layout.bytesPerRow = width * 4;
  layout.rowsPerImage = height;
  g.queue.WriteTexture(&to, pixels, size_t{width} * height * 4, &layout, &td.size);
  w->sheet_group = layer_group(w, w->overlay_pipeline, w->sheet);
}

pn_window* pn_offscreen_open(pn_engine* engine, uint32_t scale) {
  Hold hold(engine->lock);
  auto w = new pn_window;
  w->engine = engine;
  w->format = wgpu::TextureFormat::RGBA8Unorm;
  w->width = 400 * static_cast<int>(std::max(scale, 1u)), w->height = 480 * static_cast<int>(std::max(scale, 1u));
  make_pipelines(w);
  return w;
}

int pn_window_shot(pn_window* w, const pn_screen screens[2], const char* path) {
  Hold hold(w->engine->lock);
  gpu::Context& g = w->engine->gpu;
  wgpu::TextureDescriptor td{};
  td.size = {static_cast<uint32_t>(w->width), static_cast<uint32_t>(w->height), 1};
  td.format = w->format;
  td.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::CopySrc;
  const wgpu::Texture picture = g.device.CreateTexture(&td);
  // PN_BETWEEN=0..1: the picture at that part of the way, for tests
  static const char* at = std::getenv("PN_BETWEEN");
  const float part = at ? static_cast<float>(std::atof(at)) : w->part;
  if (part >= 0) w->engine->renderer->stand_in(screens[0].address, part);
  compose(w, screens, &picture);
  w->engine->renderer->stand_down();
  const uint32_t row = (td.size.width * 4 + 255) & ~255u;
  wgpu::BufferDescriptor bd{};
  bd.size = uint64_t{row} * td.size.height;
  bd.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead;
  const wgpu::Buffer back = g.device.CreateBuffer(&bd);
  wgpu::TexelCopyTextureInfo from{};
  from.texture = picture;
  wgpu::TexelCopyBufferInfo to{};
  to.buffer = back;
  to.layout.bytesPerRow = row;
  to.layout.rowsPerImage = td.size.height;
  const gpu::Encoder encoder;
  encoder.CopyTextureToBuffer(&from, &to, &td.size);
  const gpu::Commands commands = encoder.Finish();
  g.queue.Submit(commands), g.queue.settle();
  bool mapped = false;
  gpu::wait(g, g.queue.alone([&] { return back.MapAsync(wgpu::MapMode::Read, 0, bd.size, wgpu::CallbackMode::WaitAnyOnly,
                             [&](wgpu::MapAsyncStatus status, wgpu::StringView) { mapped = status == wgpu::MapAsyncStatus::Success; }); }));
  if (!mapped) return 0;
  const auto* bytes = static_cast<const uint8_t*>(back.GetConstMappedRange(0, bd.size));
  // the target's order: a window's surface is often BGRA
  const bool bgra = td.format == wgpu::TextureFormat::BGRA8Unorm || td.format == wgpu::TextureFormat::BGRA8UnormSrgb;
  const std::string name = path;
  const bool bmp = name.size() > 4 && (name.substr(name.size() - 4) == ".bmp" || name.substr(name.size() - 4) == ".BMP");
  std::FILE* f = std::fopen(path, "wb");
  if (f) {
    const uint32_t w_px = td.size.width, h_px = td.size.height;
    if (bmp) {
      const uint32_t line = (w_px * 3 + 3) & ~3u, data = line * h_px;
      uint8_t header[54] = {'B', 'M'};
      auto put = [&](int at, uint32_t v) { for (int k = 0; k < 4; ++k) header[at + k] = static_cast<uint8_t>(v >> (8 * k)); };
      put(2, 54 + data), put(10, 54), put(14, 40), put(18, w_px), put(22, h_px);
      header[26] = 1, header[28] = 24;
      put(34, data);
      std::fwrite(header, 1, 54, f);
      std::vector<uint8_t> out(line, 0);
      for (uint32_t y = h_px; y-- > 0;) { // bottom up
        for (uint32_t x = 0; x < w_px; ++x) {
          const uint8_t* p = bytes + size_t{y} * row + x * 4;
          out[x * 3] = bgra ? p[0] : p[2], out[x * 3 + 1] = p[1], out[x * 3 + 2] = bgra ? p[2] : p[0];
        }
        std::fwrite(out.data(), 1, line, f);
      }
    } else {
      std::fprintf(f, "P6\n%u %u\n255\n", w_px, h_px);
      for (uint32_t y = 0; y < h_px; ++y)
        for (uint32_t x = 0; x < w_px; ++x) {
          const uint8_t* p = bytes + size_t{y} * row + x * 4;
          const uint8_t rgb[3] = {bgra ? p[2] : p[0], p[1], bgra ? p[0] : p[2]};
          std::fwrite(rgb, 1, 3, f);
        }
    }
    std::fclose(f);
  }
  back.Unmap();
  return f != nullptr;
}

int pn_window_poll(pn_window* w, pn_input* input) {
  bool open = true;
  SDL_Event event;
  while (SDL_PollEvent(&event)) {
    w->pads->event(event);
    switch (event.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: open = false; break;
    case SDL_EVENT_KEY_DOWN:
      if (event.key.key == SDLK_ESCAPE) open = false;
      // F10: the next layout; F11 or Alt+Enter: full screen; F12: a screenshot of the window
      if (event.key.key == SDLK_F10 && !event.key.repeat) w->layout = (w->layout + 1) % 4, w->layout_chosen = true;
      if (event.key.key == SDLK_F12 && !event.key.repeat) w->shot_asked = true;
      if ((event.key.key == SDLK_F11 || (event.key.key == SDLK_RETURN && (event.key.mod & SDL_KMOD_ALT))) &&
          !event.key.repeat) {
        w->fullscreen = !w->fullscreen;
        SDL_SetWindowFullscreen(w->window, w->fullscreen);
      }
      break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
      Hold hold(w->engine->lock);
      w->configure();
      break;
    }
#if defined(__ANDROID__)
    // Android destroys the native window in the background (present lets the
    // lost surface go) and makes another before the focus comes back: a
    // surface on that one. Its app events do not reach this loop.
    case SDL_EVENT_WINDOW_FOCUS_GAINED: {
      Hold hold(w->engine->lock);
      w->reattach();
      break;
    }
#endif
    // the touch screen: the mouse, or a finger on a device's own screen
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
      if (event.button.button == SDL_BUTTON_LEFT && event.button.which != SDL_TOUCH_MOUSEID) {
        w->touching = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        w->touch_x = event.button.x * SDL_GetWindowPixelDensity(w->window);
        w->touch_y = event.button.y * SDL_GetWindowPixelDensity(w->window);
      }
      break;
    case SDL_EVENT_MOUSE_MOTION:
      if (event.motion.which != SDL_TOUCH_MOUSEID) {
        w->touch_x = event.motion.x * SDL_GetWindowPixelDensity(w->window);
        w->touch_y = event.motion.y * SDL_GetWindowPixelDensity(w->window);
      }
      break;
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
      w->touching = event.type != SDL_EVENT_FINGER_UP;
      w->touch_x = event.tfinger.x * w->width;
      w->touch_y = event.tfinger.y * w->height;
      break;
    default: break;
    }
  }

  pn_input in{};
  // the keyboard, as the scaffold's window had it
  const bool* key = SDL_GetKeyboardState(nullptr);
  auto down = [&](SDL_Scancode a, SDL_Scancode b = SDL_SCANCODE_UNKNOWN, SDL_Scancode c = SDL_SCANCODE_UNKNOWN) {
    return key[a] || (b != SDL_SCANCODE_UNKNOWN && key[b]) || (c != SDL_SCANCODE_UNKNOWN && key[c]);
  };
  float cx = 0, cy = 0;
  if (down(SDL_SCANCODE_UP, SDL_SCANCODE_W)) cy += 1, in.buttons |= PN_UP;
  if (down(SDL_SCANCODE_DOWN, SDL_SCANCODE_S)) cy -= 1, in.buttons |= PN_DOWN;
  if (down(SDL_SCANCODE_LEFT, SDL_SCANCODE_A)) cx -= 1, in.buttons |= PN_LEFT;
  if (down(SDL_SCANCODE_RIGHT, SDL_SCANCODE_D)) cx += 1, in.buttons |= PN_RIGHT;
  if (down(SDL_SCANCODE_J, SDL_SCANCODE_X, SDL_SCANCODE_SPACE)) in.buttons |= PN_A;
  if (down(SDL_SCANCODE_K, SDL_SCANCODE_C, SDL_SCANCODE_LSHIFT)) in.buttons |= PN_B;
  if (down(SDL_SCANCODE_U, SDL_SCANCODE_Z)) in.buttons |= PN_X;
  if (down(SDL_SCANCODE_I, SDL_SCANCODE_V)) in.buttons |= PN_Y;
  if (down(SDL_SCANCODE_E, SDL_SCANCODE_LCTRL)) in.buttons |= PN_R;
  if (down(SDL_SCANCODE_Q)) in.buttons |= PN_L;
  if (down(SDL_SCANCODE_RETURN)) in.buttons |= PN_START;
  if (down(SDL_SCANCODE_BACKSPACE)) in.buttons |= PN_SELECT;

  w->pads->read(in, cx, cy);
  in.circle_x = std::clamp(cx, -1.0f, 1.0f), in.circle_y = std::clamp(cy, -1.0f, 1.0f);

  if (w->touching) {
    pn_window::Rect places[2];
    w->screens(places);
    const pn_window::Rect& b = places[1];
    const float x = b.w > 0 ? (w->touch_x - b.x) / b.w * 320 : -1, y = b.h > 0 ? (w->touch_y - b.y) / b.h * 240 : -1;
    if (x >= 0 && x < 320 && y >= 0 && y < 240) {
      in.touching = 1;
      in.touch_x = static_cast<uint16_t>(x), in.touch_y = static_cast<uint16_t>(y);
    }
  }
#if defined(__ANDROID__)
  // the bottom screen on the second display: its touches
  if (w->second_on()) {
    std::lock_guard<std::mutex> hold(second.lock);
    const pn_window::Rect b = w->second_place();
    const float x = (second.u * w->second_width - b.x) / b.w * 320, y = (second.v * w->second_height - b.y) / b.h * 240;
    if (second.touching && x >= 0 && x < 320 && y >= 0 && y < 240) {
      in.touching = 1;
      in.touch_x = static_cast<uint16_t>(x), in.touch_y = static_cast<uint16_t>(y);
    }
  }
#endif
  *input = in;
  last_input = in, polled = true;
  return open ? 1 : 0;
}

int pn_input_now(pn_input* input) {
  if (!polled) return 0;
  *input = last_input;
  return 1;
}

#if defined(__ANDROID__)
void pn_android_second_screen(void* native_window) {
  std::lock_guard<std::mutex> hold(second.lock);
  if (second.given) ANativeWindow_release(second.given);
  second.given = static_cast<ANativeWindow*>(native_window);
  second.changed = true;
  second.touching = false;
}

void pn_android_second_touch(int down, float u, float v) {
  std::lock_guard<std::mutex> hold(second.lock);
  second.touching = down != 0, second.u = u, second.v = v;
}
#endif

void pn_window_audio(pn_window* w, const int16_t* samples, uint32_t frames) {
  if (!w->audio || frames == 0) return;
  // past a fifth of a second queued, the host runs ahead of the sound: drop
  // rather than let the delay grow
  if (SDL_GetAudioStreamQueued(w->audio) > kAudioRate / 5 * 4) return;
  SDL_PutAudioStreamData(w->audio, samples, static_cast<int>(frames * 4));
}

void pn_window_title(pn_window* w, const char* title) { SDL_SetWindowTitle(w->window, title); }

void pn_window_set_stereo(pn_window* w, int mode) { w->stereo = std::clamp(mode, 0, 2); }

void pn_window_set_filter(pn_window* w, uint32_t filter, uint32_t effects) {
  w->filter = std::min(filter, 2u);
  w->effects = effects & 15u;
}

int pn_window_layout_chosen(pn_window* w, int* layout, float top[4], float bottom[4]) {
  if (!w->layout_chosen) return 0;
  w->layout_chosen = false;
  *layout = w->layout;
  std::copy(w->custom_top, w->custom_top + 4, top), std::copy(w->custom_bottom, w->custom_bottom + 4, bottom);
  return 1;
}

void pn_window_set_custom_layout(pn_window* w, const float top[4], const float bottom[4]) {
  Hold hold(w->engine->lock);
  std::copy(top, top + 4, w->custom_top), std::copy(bottom, bottom + 4, w->custom_bottom);
  w->layout = PN_LAYOUT_CUSTOM;
}

void pn_window_size(pn_window* w, int* width, int* height, float top[4]) {
  Hold hold(w->engine->lock);
  pn_window::Rect places[2];
  w->screens(places);
  *width = w->width, *height = w->height;
  top[0] = places[0].x, top[1] = places[0].y, top[2] = places[0].w, top[3] = places[0].h;
}

double pn_window_display_hz(pn_window* w) {
  const SDL_DisplayMode* mode = w->window ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w->window)) : nullptr;
  return mode ? mode->refresh_rate : 0.0;
}

void pn_window_set_interp_fps(pn_window* w, int fps) {
  Hold hold(w->engine->lock);
  w->interp_fps = std::max(fps, 0), w->ticks = 0;
  w->engine->renderer->keep_frames(w->interp_fps > 0);
}
// no more than the display shows, where that is known
double pn_window_present_hz(pn_window* w) {
  const double most = pn_display_refresh_hz();
  return w->interp_fps <= 0 ? 0.0 : most > 0.0 ? std::min(most, static_cast<double>(w->interp_fps)) : w->interp_fps;
}
void pn_window_set_interp_mode(pn_window* w, int mode) { w->interp_mode = std::clamp(mode, 0, 2); }
int pn_window_interp_mode(pn_window* w) { return w->interp_mode; }
void pn_window_picture_time(pn_window* w, double seconds) {
  Hold hold(w->engine->lock);
  w->given_time = seconds; // the host's may be each refresh's: pn_window_present tells the pictures apart
}
void pn_window_present_time(pn_window*, double) {} // shortcut: pictures are counted since the game's last, not timed

void pn_window_pad_learn(pn_window* w, int button) { if (w->pads) w->pads->learn(button); }
int pn_window_pad_learned(pn_window* w) { return w->pads ? w->pads->learned() : -1; }
int pn_window_pad_mapping(pn_window* w, int action) { return w->pads ? w->pads->mapping(action) : 0; }
int pn_window_motion(pn_window* w, int action) { return w->pads ? w->pads->motion(action) : -1; }

void pn_window_set_size_scale(pn_window* w, uint32_t scale) {
  if (!w->window || w->fullscreen) return;
  static const int sizes[6][2] = {{400, 480}, {720, 240}, {560, 240}, {400, 240}, {720, 480}, {400, 480}};
  const int n = static_cast<int>(std::clamp(scale, 1u, 8u));
  SDL_SetWindowSize(w->window, sizes[w->layout][0] * n, sizes[w->layout][1] * n); // (a full-screen app keeps its own)
}

void pn_window_set_layout(pn_window* w, int layout) {
  Hold hold(w->engine->lock);
  w->layout = std::clamp(layout, 0, 5);
  if (w->fullscreen || !w->window || w->layout > PN_LAYOUT_TOP_ONLY) return;
  // the window takes the layout's shape, at the scale it was opened with
  static const int sizes[4][2] = {{400, 480}, {720, 240}, {560, 240}, {400, 240}};
  int width = 0, height = 0;
  SDL_GetWindowSize(w->window, &width, &height);
  const int scale = std::max(1, (width + 200) / 400);
  SDL_SetWindowSize(w->window, sizes[w->layout][0] * scale, sizes[w->layout][1] * scale);
}

void pn_window_set_vsync(pn_window* w, int on) {
  Hold hold(w->engine->lock);
  w->mode = wgpu::PresentMode::Fifo;
  wgpu::SurfaceCapabilities capabilities;
  if (!on && w->surface && w->surface.GetCapabilities(w->engine->gpu.adapter, &capabilities)) {
    // without waiting for the display: Mailbox (no tearing) when there is one
    for (size_t i = 0; i < capabilities.presentModeCount; ++i)
      if (capabilities.presentModes[i] == wgpu::PresentMode::Mailbox) w->mode = wgpu::PresentMode::Mailbox;
    if (w->mode == wgpu::PresentMode::Fifo)
      for (size_t i = 0; i < capabilities.presentModeCount; ++i)
        if (capabilities.presentModes[i] == wgpu::PresentMode::Immediate) w->mode = wgpu::PresentMode::Immediate;
  }
  w->configure();
}

} // extern "C"
