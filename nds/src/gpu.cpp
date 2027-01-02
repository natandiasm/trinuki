// The 3D part drawn with OpenGL ES 3: its polygons, then the 2D part around them, then the two screens in their places
#include "gpu.hpp"

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

namespace ds {
namespace {

const char* const kPolygonVertex = R"(
layout(location = 0) in vec4 at;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 room;
layout(location = 3) in vec4 color;
layout(location = 4) in uvec4 what;
out vec2 v_uv;
out vec4 v_color;
flat out vec4 v_room;
flat out uvec4 v_what;
void main() {
  gl_Position = at;
  v_uv = uv, v_color = color, v_room = room, v_what = what;
}
)";

// WAY: 0 nothing see-through, 1 holes, 2 only what is half see-through, 3 a shadow
const char* const kPolygonFragment = R"(
uniform sampler2D picture;
uniform vec4 toon[32];
uniform bool highlight, crisp;  // crisp: what is near keeps its squares, though what is far does not
uniform float least, marking;  // marking: 0 over what is see-through, as below
#if WAY == 3
uniform sampler2D marks;
#endif
in vec2 v_uv;
in vec4 v_color;
flat in vec4 v_room;
flat in uvec4 v_what;
layout(location = 0) out vec4 color;
#if WAY < 3
layout(location = 1) out vec4 mark;
#endif
void main() {
  vec4 c = v_color, more = vec4(0);
  if (v_what.x == 2u) {
    vec4 shade = toon[int(v_color.r * 31.5 + 0.01)];
    if (highlight) more = shade, c.gb = c.rr;
    else c.rgb = shade.rgb;
  }
  if ((v_what.w & 1u) != 0u) {
    vec4 t = texture(picture, clamp(v_uv, v_room.xy, v_room.zw));  // its colors are already times its opacity
    if (crisp) {
      vec2 size = vec2(textureSize(picture, 0)), across = dFdx(v_uv) * size, down = dFdy(v_uv) * size;
      float far = clamp(sqrt(max(dot(across, across), dot(down, down))) - 1.0, 0.0, 1.0);  // from one of its points for each of the picture's
      if (far < 1.0) t = mix(textureLod(picture, (floor(v_uv * size) + 0.5) / size, 0.0), t, far);
    }
#if WAY > 0
    if (t.a > 0.0) t.rgb /= t.a;
    if ((v_what.w & 2u) == 0u) t.a = t.a < 0.5 ? 0.0 : 1.0;
#endif
    if (v_what.x == 1u) c.rgb = mix(c.rgb, t.rgb, t.a);
    else c *= t;
  }
  c.rgb = min(c.rgb + more.rgb, 1.0);
#if WAY == 0
  c.a = 1.0;
#else
  float opaque = floor(c.a * 31.0 + 0.5);
  if (opaque <= least) discard;
#if WAY == 1
  if (opaque < 31.0) discard;
  c.a = 1.0;
#else
  if (opaque >= 31.0 && WAY == 2) discard;
  c.a = opaque >= 31.0 ? 1.0 : (opaque + 1.0) / 32.0;
#endif
#endif
#if WAY == 3
  if (int(texelFetch(marks, ivec2(gl_FragCoord.xy), 0).r * 255.0 + 0.5) == int(v_what.y)) discard;
#endif
  color = vec4(c.rgb * c.a, c.a);
#if WAY < 2
  mark = vec4(float(v_what.y) / 255.0, float(v_what.z), 0, 1) * marking;
#elif WAY == 2
  mark = vec4(0);  // blended: what is there stays
#endif
#ifdef BY_W
  gl_FragDepth = min(4096.0 / gl_FragCoord.w / 16777216.0, 1.0);
#endif
}
)";

const char* const kAllVertex = R"(
uniform vec4 to, from;
out vec2 uv;
void main() {
  vec2 c = vec2(gl_VertexID & 1, gl_VertexID >> 1);
  uv = mix(from.xy, from.zw, c);
  gl_Position = vec4(mix(to.xy, to.zw, c), 0, 1);
}
)";

const char* const kCopyFragment = R"(
uniform sampler2D picture;
uniform vec2 rows;     // the first and the last of this screen: the other one does not leak in
uniform float larger;  // how many of the window's pixels one of the picture's takes; 0: no borders to look for
in vec2 uv;
out vec4 color;
void main() {
  vec2 size = vec2(textureSize(picture, 0)), at = uv * size;
  if (larger > 0.0) {
    vec2 border = floor(at + 0.5);
    at = border + clamp((at - border) * larger, -0.5, 0.5);
  }
  at.y = clamp(at.y, rows.x, rows.y);
  color = vec4(texture(picture, at / size).rgb, 1);
}
)";

const char* const kBehindFragment = R"(
uniform sampler2D colors, depths;
uniform int each, side;
uniform float id;
layout(location = 0) out vec4 color;
layout(location = 1) out vec4 mark;
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy) / each;
  p.x = clamp(p.x - side, 0, 255);
  vec4 c = texelFetch(colors, p, 0);
  int is = int(c.a * 3.0 + 0.5);  // 1: a color is there, 2: the fog covers it
  color = (is & 1) != 0 ? vec4(c.rgb, 1) : vec4(0);
  mark = vec4(id, (is & 2) != 0 ? 1.0 : 0.0, 0, 1);
  gl_FragDepth = texelFetch(depths, p, 0).r;
}
)";

// a screen of 2D with a picture done before where it was repeated
const char* const kJoinFragment = R"(
uniform sampler2D both, sharp;
uniform int each, side, first;
out vec4 color;
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  vec4 plain = texelFetch(both, ivec2(p.x / each, p.y / each + first), 0);
  vec4 its = texelFetch(sharp, ivec2(p.x + side * each, p.y), 0);
  color = vec4(plain.a < 0.5 ? its.rgb + plain.rgb * (1.0 - its.a) : plain.rgb, 1);
}
)";

const char* const kComposeFragment = R"(
uniform sampler2D solid, marks, plains, mores, unders, lines;
uniform highp sampler2D depths;
uniform int scale, side, control, thick;
const int part = PART;
uniform bool sides, alone;
uniform vec4 outline[8], fog_color, clear_mark;
uniform float fog[32], far, fog_from;
out vec4 color;

float deep(ivec2 p) { return texelFetch(depths, p, 0).r; }

// is what is there of another object, and behind?
bool ends(ivec2 p, float id, float depth, ivec2 size) {
  bool there = all(greaterThanEqual(p, ivec2(0))) && all(lessThan(p, size));
  float other = there ? texelFetch(marks, p, 0).r : clear_mark.r;
  return abs(other - id) > 0.002 && depth < (there ? deep(p) : far);
}

vec4 dot_at(ivec2 p) {  // its color, not times its opacity
  vec4 c = texelFetch(solid, p, 0);
  if (c.a <= 0.0) return vec4(0);
  c.rgb = min(c.rgb / c.a, 1.0);
#ifdef MARKED
  vec4 mark = texelFetch(marks, p, 0);
  float depth = deep(p);
  if ((control & 0x20) != 0 && c.a > 0.99) {
    ivec2 size = textureSize(solid, 0);
    if (ends(p + ivec2(thick, 0), mark.r, depth, size) || ends(p - ivec2(thick, 0), mark.r, depth, size) || ends(p + ivec2(0, thick), mark.r, depth, size) || ends(p - ivec2(0, thick), mark.r, depth, size))
      c.rgb = outline[int(mark.r * 255.0 + 0.5) >> 3].rgb;
  }
  if ((control & 0x80) != 0 && mark.g > 0.5) {
    float from = floor(depth * 32768.0) - fog_from;
    int step = 0x400 >> (control >> 8 & 15);
    int at = from <= 0.0 ? 0 : step == 0 ? 31 : min(31, int(from) / step);
    vec4 all = mix(c, fog_color, fog[at]);
    c = (control & 0x40) != 0 ? vec4(c.rgb, all.a) : all;
  }
#endif
  return c;
}

void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  int x = p.x / scale - side, y = p.y / scale;
  bool beyond = x < 0 || x > 255;
  vec4 line = texelFetch(lines, ivec2(y, 0), 0);
  int moved = int(line.z);
  color = vec4(0, 0, 0, 1);
  if (beyond && !sides) return;
  ivec2 at = ivec2(clamp(x + 1, 0, 257), y);
  vec4 plain = texelFetch(plains, at, 0);
  int what = int(plain.a * 255.0 + 0.5);
  vec3 all = vec3(0);
  float covered = 0.0;
  int from = (x + moved) & 511;
  bool none = what == 0 || (beyond ? moved != 0 : from > 255);
  if (none) all = plain.rgb;
  else {
    vec4 more = texelFetch(mores, at, 0), under = what == 3 ? texelFetch(unders, at, 0) : vec4(0);
    ivec2 first = ivec2(beyond ? p.x : p.x + (from - x) * scale, p.y) * part;
    for (int i = 0; i < part * part; ++i) {
      vec4 s = dot_at(first + ivec2(i & 1, i >> 1));
      if (s.a > 0.0) covered += 1.0;
      if (s.a <= 0.0) all += plain.rgb;
      else if (what == 3 && s.a < 0.99) all += s.rgb * s.a + under.rgb * (1.0 - s.a);
      else all += min(s.rgb * more.a * 255.0 / 16.0 + more.rgb, 1.0);
    }
    all /= float(part * part);
  }
  color.rgb = all * line.x + line.y;
  if (alone) color.a = covered / float(part * part);
}
)";

GLuint compiled(const std::string& head, const char* vertex, const char* fragment) {
  const GLuint name = glCreateProgram();
  for (const auto& [kind, text] : {std::pair<GLenum, const char*>{GL_VERTEX_SHADER, vertex}, {GL_FRAGMENT_SHADER, fragment}}) {
    const GLuint s = glCreateShader(kind);
    const std::string all = "#version 300 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2D;\n" + head + text;
    const char* const its = all.c_str();
    glShaderSource(s, 1, &its, nullptr), glCompileShader(s), glAttachShader(name, s), glDeleteShader(s);
    GLint good = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &good);
    if (!good) {
      char why[600] = "";
      glGetShaderInfoLog(s, sizeof why, nullptr, why);
      std::fprintf(stderr, "gpu: a shader was not taken: %s\n", why);
    }
  }
  glLinkProgram(name);
  GLint good = 0;
  glGetProgramiv(name, GL_LINK_STATUS, &good);
  if (good) return name;
  glDeleteProgram(name);
  return 0;
}

void color_of(uint32_t c, float* out) {  // 6 bits a color, the opacity from bit 24
  for (int i = 0; i < 3; ++i) out[i] = float(c >> (8 * i) & 63) / 63;
  out[3] = float(c >> 24 & 31) / 31;
}

void plain_texture(GLuint name, GLenum filter) {
  glBindTexture(GL_TEXTURE_2D, name);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GLint(filter)), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GLint(filter));
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// How many times a texture is halved for what is far. No more: many hold several pictures side by side, that would run together
constexpr int kSmaller = 3;
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif

// The edges' or the fog's colors: only these need to know of whom each point is, and how far
bool marked(const GpuPicture& p) { return p.control & 0xA0; }

// To draw all over it: what was there need not be read first. (A phone's chip draws in its own small memory, piece by
// piece: what goes in and out of it costs more than the drawing)
void onto(GLuint frame) {
  static constexpr GLenum kColor = GL_COLOR_ATTACHMENT0;
  glBindFramebuffer(GL_FRAMEBUFFER, frame), glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &kColor);
}

const void* past(size_t n) { return reinterpret_cast<const void*>(n); }

}  // namespace

bool Gpu::open(void* window) {
  close();
  display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!display_ || !eglInitialize(display_, nullptr, nullptr)) {
    display_ = nullptr;
    return false;
  }
  const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, window ? EGL_WINDOW_BIT : EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
  EGLConfig config;
  EGLint found = 0;
  const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, small[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
  if (eglChooseConfig(display_, wanted, &config, 1, &found) && found) {
    surface_ = window ? eglCreateWindowSurface(display_, config, reinterpret_cast<EGLNativeWindowType>(window), nullptr) : eglCreatePbufferSurface(display_, config, small);
    context_ = eglCreateContext(display_, config, EGL_NO_CONTEXT, version);
  }
  if (!surface_ || !context_ || !eglMakeCurrent(display_, surface_, surface_, context_) || !prepare()) {
    std::fprintf(stderr, "gpu: not to be used, %x\n", unsigned(eglGetError()));
    close();
    return false;
  }
  std::fprintf(stderr, "gpu: %s, %s\n", reinterpret_cast<const char*>(glGetString(GL_RENDERER)), reinterpret_cast<const char*>(glGetString(GL_VERSION)));
  return true;
}

void Gpu::close() {
  if (display_) {
    eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (context_) eglDestroyContext(display_, context_);  // and all that was made in it
    if (surface_) eglDestroySurface(display_, surface_);
    eglReleaseThread();
  }
  display_ = surface_ = context_ = nullptr;
  for (auto& two : programs_)
    for (Program& p : two) p = {};
  for (auto& two : composes_)
    for (Program& p : two) p = {};
  for (Out& o : outs_) o = {};
  joined_ = {}, solid_of_ = 0, copy_ = behind_ = join_ = {}, behinds_[0] = behinds_[1] = 0, target_ = {}, textures_.clear(), uploaded_ = nullptr;
}

bool Gpu::prepare() {
  copy_.name = compiled("", kAllVertex, kCopyFragment);
  if (!copy_.name) return false;
  for (int marked = 0; marked < 2; ++marked)
    for (int part = 1; part <= 2; ++part)
      if (!(composes_[marked][part - 1].name = compiled("#define PART " + std::to_string(part) + (marked ? "\n#define MARKED\n" : "\n"), kAllVertex, kComposeFragment))) return false;
  for (int way = 0; way < 4; ++way)
    if (!program(way, false).name) return false;
  glGenVertexArrays(1, &vertices_), glGenVertexArrays(1, &empty_), glGenBuffers(1, &points_), glGenBuffers(1, &order_);
  glBindVertexArray(vertices_), glBindBuffer(GL_ARRAY_BUFFER, points_), glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, order_);
  constexpr GLsizei each = sizeof(GpuPoint);
  for (GLuint i = 0; i < 5; ++i) glEnableVertexAttribArray(i);
  glVertexAttribPointer(0, 4, GL_FLOAT, false, each, past(offsetof(GpuPoint, x)));
  glVertexAttribPointer(1, 2, GL_FLOAT, false, each, past(offsetof(GpuPoint, s)));
  glVertexAttribPointer(2, 4, GL_FLOAT, false, each, past(offsetof(GpuPoint, least_s)));
  glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, true, each, past(offsetof(GpuPoint, color)));
  glVertexAttribIPointer(4, 4, GL_UNSIGNED_BYTE, each, past(offsetof(GpuPoint, kind)));
  glGenSamplers(36, &samplers_[0][0]);
  const char* const more = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
  const bool slanted = more && std::strstr(more, "GL_EXT_texture_filter_anisotropic");
  static constexpr GLint kWraps[3] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT};
  for (int kind = 0; kind < 4; ++kind)
    for (int n = 0; n < 9; ++n) {
      const GLuint s = samplers_[kind][n];
      const bool smooth = kind & 1, far = kind & 2;
      if (far) glSamplerParameterf(s, GL_TEXTURE_MAX_LOD, float(kSmaller));
      if (far && slanted) glSamplerParameterf(s, GL_TEXTURE_MAX_ANISOTROPY_EXT, 4);
      glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, far ? GL_LINEAR_MIPMAP_LINEAR : smooth ? GL_LINEAR : GL_NEAREST), glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, smooth ? GL_LINEAR : GL_NEAREST);
      glSamplerParameteri(s, GL_TEXTURE_WRAP_S, kWraps[n % 3]), glSamplerParameteri(s, GL_TEXTURE_WRAP_T, kWraps[n / 3]);
    }
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4), glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glGenTextures(15, &layers_[0][0]);
  for (int n = 0; n < 15; ++n) {
    const int i = n % 5;
    plain_texture(layers_[n / 5][i], GL_NEAREST);
    if (i < 3) glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, Layers::kWide, 192);
    if (i == 3) glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, 192, 1);
    if (i == 4) glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 256, 384);
  }
  tells_ = more && std::strstr(more, "GL_EXT_disjoint_timer_query"), asked_ = answered_ = 0;
  if (tells_) glGenQueries(4, clocks_);
  return glGetError() == GL_NO_ERROR;
}

Gpu::Program& Gpu::program(int way, bool by_w) {
  Program& p = programs_[way][by_w];
  if (!p.name) p.name = compiled("#define WAY " + std::to_string(way) + (by_w ? "\n#define BY_W\n" : "\n"), kPolygonVertex, kPolygonFragment);
  return p;
}

int Gpu::place(Program& p, const char* name) {
  const auto it = p.places.find(name);
  return it != p.places.end() ? it->second : p.places[name] = glGetUniformLocation(p.name, name);
}

unsigned Gpu::texture(const Pixels& p, bool far) {
  if (const auto it = textures_.find(p.number); it != textures_.end()) {
    if (it->second.far == far) {
      it->second.used = turn_;
      return it->second.name;
    }
    glDeleteTextures(1, &it->second.name), textures_.erase(it);
  }
  static thread_local std::vector<uint32_t> out;
  out.resize(p.texels.size());
  for (size_t i = 0; i < out.size(); ++i) {
    const uint32_t v = p.texels[i], a = v >> 24;
    uint32_t c = (a * 255 + 15) / 31 << 24;
    for (int n = 0; n < 24; n += 8) c |= ((v >> n & 63) * 255 * a + 976) / (63 * 31) << n;
    out[i] = c;
  }
  GLuint name;
  glGenTextures(1, &name), glBindTexture(GL_TEXTURE_2D, name);
  const int smaller = far ? std::min(kSmaller, int(std::bit_width(unsigned(std::max(p.wide, p.tall)))) - 1) : 0;
  glTexStorage2D(GL_TEXTURE_2D, 1 + smaller, GL_RGBA8, p.wide, p.tall), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, p.wide, p.tall, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
  if (smaller) glGenerateMipmap(GL_TEXTURE_2D);
  textures_[p.number] = {name, turn_, far};
  return name;
}

bool Gpu::resize(int wide, int tall, int out_wide, int out_tall) {
  Target& t = target_;
  if (t.wide == wide && t.tall == tall && t.out_wide == out_wide && t.out_tall == out_tall) return true;
  const GLuint frames[] = {t.frame, t.bare, outs_[0].frame, outs_[1].frame, outs_[2].frame, joined_.frame};
  const GLuint textures[] = {t.color, t.marks, t.depth, outs_[0].out, outs_[1].out, outs_[2].out, joined_.out};
  glDeleteFramebuffers(6, frames), glDeleteTextures(7, textures);
  solid_of_ = 0, joined_ = {};
  for (Out& o : outs_) o = {};
  t = {0, 0, 0, 0, 0, 0, 0, wide, tall, out_wide, out_tall};
  const auto make = [](unsigned& name, GLenum format, int w, int h) { glGenTextures(1, &name), plain_texture(name, GL_NEAREST), glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h); };
  make(t.color, GL_RGBA8, wide, tall), make(t.marks, GL_RG8, wide, tall), make(t.depth, GL_DEPTH24_STENCIL8, wide, tall);
  const auto part = [](GLenum where, unsigned name) { glFramebufferTexture2D(GL_FRAMEBUFFER, where, GL_TEXTURE_2D, name, 0); };
  static constexpr GLenum kBoth[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
  bool good = true;
  glGenFramebuffers(1, &t.frame), glBindFramebuffer(GL_FRAMEBUFFER, t.frame);
  part(GL_COLOR_ATTACHMENT0, t.color), part(GL_COLOR_ATTACHMENT1, t.marks), part(GL_DEPTH_STENCIL_ATTACHMENT, t.depth), glDrawBuffers(2, kBoth);
  good &= glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  glGenFramebuffers(1, &t.bare), glBindFramebuffer(GL_FRAMEBUFFER, t.bare);  // while the marks are read
  part(GL_COLOR_ATTACHMENT0, t.color), part(GL_DEPTH_STENCIL_ATTACHMENT, t.depth);
  good &= glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  for (Out& o : outs_) {
    make(o.out, GL_RGBA8, out_wide, out_tall), glGenFramebuffers(1, &o.frame), glBindFramebuffer(GL_FRAMEBUFFER, o.frame), part(GL_COLOR_ATTACHMENT0, o.out);
  }
  return good && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

void Gpu::behind(const Behind& b, const GpuPicture& p) {
  if (!behind_.name) {
    behind_.name = compiled("", kAllVertex, kBehindFragment);
    if (!behind_.name) return;
    glGenTextures(2, behinds_), glActiveTexture(GL_TEXTURE0);
    for (int i = 0; i < 2; ++i) plain_texture(behinds_[i], GL_NEAREST), glTexStorage2D(GL_TEXTURE_2D, 1, i ? GL_R32F : GL_RGBA8, 256, 192);
  }
  static thread_local std::vector<uint32_t> colors(256 * 192);
  static thread_local std::vector<float> depths(256 * 192);
  for (size_t i = 0; i < colors.size(); ++i) {
    const uint32_t v = b.colors[i], there = v >> 24 & 31, fog = v >> 31;
    colors[i] = (there ? fog ? 255u : 85u : fog ? 170u : 0u) << 24;
    for (int n = 0; n < 24; n += 8) colors[i] |= (v >> n & 63) * 255 / 63 << n;
    depths[i] = b.depths[i] / 16777215;
  }
  glUseProgram(behind_.name), glBindVertexArray(empty_);
  glActiveTexture(GL_TEXTURE1), glBindTexture(GL_TEXTURE_2D, behinds_[1]), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 192, GL_RED, GL_FLOAT, depths.data());
  glActiveTexture(GL_TEXTURE0), glBindTexture(GL_TEXTURE_2D, behinds_[0]), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, colors.data());
  glUniform1i(place(behind_, "colors"), 0), glUniform1i(place(behind_, "depths"), 1), glUniform1f(place(behind_, "id"), float(p.clear >> 24 & 63) / 255);
  glUniform1i(place(behind_, "each"), p.scale * (p.edges ? 2 : 1)), glUniform1i(place(behind_, "side"), p.side);
  glUniform4f(place(behind_, "to"), -1, -1, 1, 1), glUniform4f(place(behind_, "from"), 0, 0, 1, 1);
  glEnable(GL_DEPTH_TEST), glDepthFunc(GL_ALWAYS);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glDisable(GL_DEPTH_TEST);
}

void Gpu::solid(const GpuPicture& p) {
  const bool shadows = std::any_of(p.batches.begin(), p.batches.end(), [](const Batch& b) { return b.way == Way::Shadow; }), marks = marked(p) || shadows;
  glBindFramebuffer(GL_FRAMEBUFFER, marks ? target_.frame : target_.bare), glViewport(0, 0, target_.wide, target_.tall);
  glColorMask(true, true, true, true), glDepthMask(true), glStencilMask(0xFF), glDisable(GL_BLEND);
  float clear[4], mark[4] = {float(p.clear >> 24 & 63) / 255, p.clear & 0x8000 ? 1.f : 0.f, 0, 1};
  for (int i = 0; i < 3; ++i) {
    const uint32_t v = p.clear >> (5 * i) & 31;
    clear[i] = float(v ? v * 2 + 1 : 0) / 63;
  }
  clear[3] = float(p.clear >> 16 & 31) / 31;
  for (int i = 0; i < 3; ++i) clear[i] *= clear[3];
  glClearBufferfv(GL_COLOR, 0, clear);
  if (marks) glClearBufferfv(GL_COLOR, 1, mark);
  glClearBufferfi(GL_DEPTH_STENCIL, 0, float(p.far) / 16777215, 0);
  if (p.behind) behind(*p.behind, p);
  if (p.batches.empty()) return;

  std::vector<GLuint> names;
  glActiveTexture(GL_TEXTURE0);
  for (const auto& t : p.textures) names.push_back(texture(*t, p.calm));
  glBindVertexArray(vertices_), glBindBuffer(GL_ARRAY_BUFFER, points_);
  glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(p.points.size() * sizeof(GpuPoint)), p.points.data(), GL_STREAM_DRAW);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(p.order.size() * 4), p.order.data(), GL_STREAM_DRAW);
  glEnable(GL_DEPTH_TEST);
  int now = -1, set = 0;
  bool through = false;
  for (const Batch& b : p.batches) {
    const int way = b.way == Way::Whole || b.way == Way::Lines ? 0 : b.way == Way::Holes || b.way == Way::Again ? 1 : b.way == Way::Shadow ? 3 : 2;
    if (b.way >= Way::Through && !through) {
      through = true;
      if (shadows || !(p.control & 8)) glBindFramebuffer(GL_FRAMEBUFFER, target_.bare);  // (only then: it makes the chip put all away and fetch it again)
      glEnable(GL_STENCIL_TEST);
      if (p.control & 8) glEnable(GL_BLEND);
      glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    if (way != now) {
      now = way;
      Program& its = program(way, p.by_w);
      if (!its.name) return;
      glUseProgram(its.name);
    }
    if (!(set >> way & 1)) {
      set |= 1 << way;
      Program& its = program(way, p.by_w);
      float toon[32][4];
      for (size_t i = 0; i < 32; ++i) color_of(p.toon[i], toon[i]);
      glUniform1i(place(its, "picture"), 0), glUniform1i(place(its, "marks"), 1), glUniform1f(place(its, "least"), float(p.least));
      glUniform4fv(place(its, "toon"), 32, toon[0]), glUniform1i(place(its, "highlight"), p.control & 2 ? 1 : 0), glUniform1i(place(its, "crisp"), p.calm && !p.smooth);
      if (way == 3) glActiveTexture(GL_TEXTURE1), glBindTexture(GL_TEXTURE_2D, target_.marks), glActiveTexture(GL_TEXTURE0);
    }
    if (way < 2) glUniform1f(place(program(way, p.by_w), "marking"), through ? 0 : 1);
    glDepthFunc(b.same_depth ? GL_LEQUAL : GL_LESS), glDepthMask(b.keeps_depth);
    if (b.way == Way::Through) glStencilMask(0x7F), glStencilFunc(GL_NOTEQUAL, b.id + 1, 0x7F), glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);  // once for each object
    if (b.way == Way::Again) glStencilMask(0x7F), glStencilFunc(GL_ALWAYS, 0, 0x7F), glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    if (b.way == Way::Mask) glStencilMask(0x80), glStencilFunc(GL_ALWAYS, 0x80, 0x80), glStencilOp(GL_KEEP, GL_REPLACE, GL_KEEP);
    if (b.way == Way::Shadow) glStencilMask(0x80), glStencilFunc(GL_EQUAL, 0x80, 0x80), glStencilOp(GL_KEEP, GL_ZERO, GL_ZERO);
    const bool seen = b.way != Way::Mask;
    glColorMask(seen, seen, seen, seen);
    if (b.texture >= 0) {
      const auto along = [&](int axis) { return !(b.wrap >> axis & 1) ? 0 : b.wrap >> (axis + 2) & 1 ? 2 : 1; };
      glBindTexture(GL_TEXTURE_2D, names[size_t(b.texture)]), glBindSampler(0, samplers_[int(p.smooth) | int(p.calm) << 1][along(0) + along(1) * 3]);
    }
    glDrawElements(b.way == Way::Lines ? GL_LINES : GL_TRIANGLES, GLsizei(b.count), GL_UNSIGNED_INT, past(size_t(b.first) * 4));
  }
  glBindSampler(0, 0), glDisable(GL_STENCIL_TEST), glDisable(GL_BLEND), glDisable(GL_DEPTH_TEST);
  glColorMask(true, true, true, true), glDepthMask(true), glStencilMask(0xFF);
}

void Gpu::compose(const GpuPicture& p, const Layers& l) {
  const int part = p.edges ? 2 : 1;
  Program& its = composes_[marked(p)][part - 1];
  onto(target_.out_frame), glViewport(0, 0, target_.out_wide, target_.out_tall);
  glUseProgram(its.name), glBindVertexArray(empty_);
  const char* const names[] = {"solid", "marks", "depths", "plains", "mores", "unders", "lines"};
  const GLuint textures[] = {target_.color, target_.marks, target_.depth, layers_[set_][0], layers_[set_][1], layers_[set_][2], layers_[set_][3]};
  for (int i = 0; i < 7; ++i) glActiveTexture(GLenum(GL_TEXTURE0 + i)), glBindTexture(GL_TEXTURE_2D, textures[i]), glUniform1i(place(its, names[i]), i);
  float colors[8][4], fog[32], fog_color[4];
  for (size_t i = 0; i < 8; ++i) color_of(p.outline[i], colors[i]);
  for (size_t i = 0; i < 32; ++i) fog[i] = float((p.fog[i] & 127) == 127 ? 128 : p.fog[i] & 127) / 128;
  color_of(p.fog_color, fog_color);
  glUniform1i(place(its, "scale"), p.scale), glUniform1i(place(its, "side"), p.side);
  glUniform1i(place(its, "control"), int(p.control)), glUniform1i(place(its, "thick"), p.scale * part), glUniform1i(place(its, "sides"), l.sides), glUniform1i(place(its, "alone"), l.alone);
  glUniform4fv(place(its, "outline"), 8, colors[0]), glUniform4fv(place(its, "fog_color"), 1, fog_color), glUniform1fv(place(its, "fog"), 32, fog);
  glUniform4f(place(its, "clear_mark"), float(p.clear >> 24 & 63) / 255, 0, 0, 0);
  glUniform1f(place(its, "far"), float(p.far) / 16777215), glUniform1f(place(its, "fog_from"), float(p.fog_from));
  glUniform4f(place(its, "to"), -1, -1, 1, 1), glUniform4f(place(its, "from"), 0, 0, 1, 1);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glActiveTexture(GL_TEXTURE0);
}

void Gpu::upload(const std::shared_ptr<const Layers>& its) {
  if (uploaded_ == its) return;
  const Layers& l = *its;
  uploaded_ = its, set_ = (set_ + 1) % 3;
  glActiveTexture(GL_TEXTURE0);
  const auto fill = [&](int i, int w, int h, GLenum kind, const void* from) { glBindTexture(GL_TEXTURE_2D, layers_[set_][i]), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, kind, from); };
  if (l.screen) fill(0, Layers::kWide, 192, GL_UNSIGNED_BYTE, l.plain.data()), fill(1, Layers::kWide, 192, GL_UNSIGNED_BYTE, l.more.data()), fill(2, Layers::kWide, 192, GL_UNSIGNED_BYTE, l.under.data()), fill(3, 192, 1, GL_FLOAT, l.lines.data());
  fill(4, 256, 384, GL_UNSIGNED_BYTE, l.both.data());
}

unsigned Gpu::done(const GpuPicture& p, const std::shared_ptr<const Layers>& l) {
  Out* to = &outs_[0];
  for (Out& o : outs_) {
    if (o.picture == p.number && o.layers == l->number) return o.used = turn_, o.out;
    if (o.used < to->used) to = &o;
  }
  upload(l);
  if (solid_of_ != p.number) {
    solid(p), solid_of_ = p.number;
    if (!marked(p)) {  // not read: it need not be kept
      static constexpr GLenum kDepth = GL_DEPTH_STENCIL_ATTACHMENT;
      glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &kDepth);
    }
  }
  target_.out = to->out, target_.out_frame = to->frame;
  compose(p, *l);
  to->picture = p.number, to->layers = l->number, to->used = turn_;
  return to->out;
}

bool Gpu::draw(const GpuPicture& p, const float* places, int filter, int wide, int tall, bool show, const Repeated* repeated) {
  if (!context_ || !p.layers) return false;
  const Layers& l = *p.layers;
  using Clock = std::chrono::steady_clock;
  const auto since = [](Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); };
  const auto start = Clock::now();
  constexpr GLenum kElapsed = 0x88BF, kDisjoint = 0x8FBB;  // GL_EXT_disjoint_timer_query's
  bool asks = false;
  if (tells_) {
    while (answered_ != asked_) {
      GLuint there = 0, took = 0;
      glGetQueryObjectuiv(clocks_[answered_ % 4], GL_QUERY_RESULT_AVAILABLE, &there);
      if (!there) break;
      glGetQueryObjectuiv(clocks_[answered_++ % 4], GL_QUERY_RESULT, &took);
      GLint broken = 0;
      glGetIntegerv(kDisjoint, &broken);
      if (!broken) chip = took / 1e6;
    }
    if (asked_ - answered_ < 4) glBeginQuery(kElapsed, clocks_[asked_ % 4]), asks = true;
  }
  ++turn_;
  if (turn_ % 256 == 0)
    for (auto it = textures_.begin(); it != textures_.end();) {
      if (it->second.used + 1200 >= turn_) {
        ++it;
        continue;
      }
      glDeleteTextures(1, &it->second.name), it = textures_.erase(it);
    }
  const int across = 256 + 2 * p.side, part = p.edges ? 2 : 1;
  const bool repeats = l.repeated && repeated && repeated->picture && repeated->layers && repeated->picture->scale == p.scale && repeated->picture->side == p.side && repeated->picture->edges == p.edges;
  if (l.screen || repeats) {
    if (!resize(across * p.scale * part, 192 * p.scale * part, across * p.scale, 192 * p.scale)) {
      if (asks) glEndQuery(kElapsed);
      return false;
    }
  }
  const GLuint earlier = repeats ? done(*repeated->picture, repeated->layers) : 0;
  const GLuint its = l.screen ? done(p, p.layers) : 0;
  upload(p.layers);
  if (repeats) {
    if (!join_.name) join_.name = compiled("", kAllVertex, kJoinFragment);
    if (!joined_.out) {
      glGenTextures(1, &joined_.out), plain_texture(joined_.out, GL_NEAREST), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 256 * p.scale, 192 * p.scale);
      glGenFramebuffers(1, &joined_.frame), glBindFramebuffer(GL_FRAMEBUFFER, joined_.frame), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, joined_.out, 0);
    }
    onto(joined_.frame), glViewport(0, 0, 256 * p.scale, 192 * p.scale);
    glUseProgram(join_.name), glBindVertexArray(empty_);
    glActiveTexture(GL_TEXTURE1), glBindTexture(GL_TEXTURE_2D, earlier), glActiveTexture(GL_TEXTURE0), glBindTexture(GL_TEXTURE_2D, layers_[set_][4]);
    glUniform1i(place(join_, "both"), 0), glUniform1i(place(join_, "sharp"), 1), glUniform1i(place(join_, "each"), p.scale), glUniform1i(place(join_, "side"), p.side);
    glUniform1i(place(join_, "first"), l.repeated == 2 ? 192 : 0);
    glUniform4f(place(join_, "to"), -1, -1, 1, 1), glUniform4f(place(join_, "from"), 0, 0, 1, 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0), glViewport(0, 0, wide, tall);
  glClearColor(0, 0, 0, 1), glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(copy_.name), glBindVertexArray(empty_), glUniform1i(place(copy_, "picture"), 0), glActiveTexture(GL_TEXTURE0);
  for (int i = 0; i < 2; ++i) {
    float left = places[i * 4], right = places[i * 4 + 2];
    const float top = places[i * 4 + 1], bottom = places[i * 4 + 3];
    if (right <= left || bottom <= top) continue;
    // a picture and its place may not be of the same width: the wide view is only for the upper screen
    const bool joined = repeats && l.repeated == i + 1, finer = l.screen == i + 1 || joined;
    const float has = float(finer && !joined ? across : 256), room = (right - left) * 192 / (bottom - top);
    float cut = 0;
    if (has > room + 1) cut = (1 - room / has) / 2;
    else if (has < room - 1) {
      const float off = (right - left) * (1 - has / room) / 2;
      left += off, right -= off;
    }
    glBindTexture(GL_TEXTURE_2D, joined ? joined_.out : finer ? its : layers_[set_][4]);
    const GLint near = filter == Raw ? GL_NEAREST : GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, near), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, near);
    glUniform4f(place(copy_, "to"), left * 2 / float(wide) - 1, 1 - top * 2 / float(tall), right * 2 / float(wide) - 1, 1 - bottom * 2 / float(tall));
    const float rows = finer ? 192.f * p.scale : 192, first = finer || !i ? 0 : rows;
    glUniform2f(place(copy_, "rows"), first + .5f, first + rows - .5f);
    glUniform1f(place(copy_, "larger"), filter == Even ? std::max(1.f, (bottom - top) / rows) : 0);
    glUniform4f(place(copy_, "from"), cut, finer || !i ? 0 : .5f, 1 - cut, finer || i ? 1 : .5f);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }
  if (asks) glEndQuery(kElapsed), ++asked_;
  if (const GLenum wrong = glGetError(); wrong != GL_NO_ERROR) {
    std::fprintf(stderr, "gpu: error %x\n", wrong);
    return false;
  }
  drawing = since(start);
  const auto drawn = Clock::now();
  const bool good = !show || eglSwapBuffers(display_, surface_);
  waiting = since(drawn);
  return good;
}

}  // namespace ds
