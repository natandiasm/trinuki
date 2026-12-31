// The 3D part: the commands a game sends, the polygons they make, and the picture of them, once a frame.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "ds.hpp"
#include "gpu.hpp"

namespace ds {

std::array<uint32_t, 256 * 192> solid;  // 5 bits a color, red lowest; the opacity (0 to 31) from bit 16
std::vector<uint32_t> solid_fine;
int fineness = 1;
bool smooth_textures, clean_far, smooth_edges, round_models;
int side;
int pictures_each;
int solid_views = 1;
bool to_gpu;
int gpu_scale = 1;
float gpu_beyond;
std::array<std::shared_ptr<GpuPicture>, 4> gpu_pictures;
std::array<const std::vector<uint32_t>*, kMostPictures> solid_view = {&solid_fine};
std::array<std::vector<uint32_t>, kMostPictures> solid_between;

namespace {

using Matrix = std::array<int32_t, 16>;  // rows of 4, 12 bits after the point; a vector stands to the left
constexpr Matrix kSame = {4096, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 4096};

struct Vertex {
  int32_t at[4];  // in clip space
  int32_t color[3];  // 0 to 63
  int32_t s, t;   // 4 bits after the point
  uint64_t model = 0;  // where it is in its model, whatever the matrices
};
struct Corner {
  int x, y;        // in 256ths of a point
  float z, w;      // depth as it is compared, and 1/w
  float color[3], s, t;  // already times 1/w
};
struct Polygon {
  uint32_t attributes, texture, palette;
  int count, top, bottom;  // (in points)
  int first, last;         // the same, of what it is a piece of: they say which is drawn before which
  bool see_through;
  bool piece = false;
  Corner corners[10];
};
struct Figure {  // a polygon as the game sent it, nothing cut off yet
  uint32_t attributes, texture, palette;
  int count, view[4], beyond, matrix;  // the matrix: which of `matrices`
  bool deep;       // seen in perspective
  Vertex corners[4];
  uint64_t model;  // the same from one picture to the next, unless the game makes its points anew
};
struct Turned {  // a corner before it is seen, for the way its surface bends
  std::array<float, 3> at, normal;
  bool lit;        // its color comes from its normal
  int projection;  // which of `projections`
};
struct Bow {  // how far a figure's curve is from it, across, down and in w, at the points between its corners
  struct Part { std::array<float, 3> sides[3][2], middle; } parts[2];
};
struct Scene {
  std::vector<Figure> figures;
  std::vector<Matrix> matrices, projections;
  std::vector<std::array<Turned, 4>> turned;  // only for rounder models: of each figure; and which of `bows`, or -1
  std::vector<int> bow;
  std::vector<Bow> bows;
  int screen = -1;   // where it was shown: 1 the upper; and since which picture
  int64_t from = 0;
  void clear() { figures.clear(), matrices.clear(), projections.clear(), turned.clear(), bow.clear(), bows.clear(); }
};

// ---- what the commands change
int mode, stack_at, projection_stack_at;
bool stack_error, box_seen;
Matrix projection, position, direction, texturing, projection_kept, texturing_kept, position_stack[32], direction_stack[32], clip;
bool clip_old;
uint32_t color_now[3], attributes, attributes_next, texture, palette;
int32_t tex_s, tex_t, raw_s, raw_t;
int32_t last[3];
int32_t light_direction[4][3], light_half[4][3];
uint8_t light_color[4][3], diffuse[3], ambient[3], specular[3], emission[3], shine[128];
bool shine_table;
int figure, corners;
Vertex pending[4];
Turned pending_turned[4], turned_now;
bool strip_odd;
int view[4];
int32_t test_position[4];
int16_t test_direction[3];

std::vector<Polygon> made, shown;
Scene scene_made, scene_shown, scene_before, scene_older;  // only for the pictures in between
const Scene* earlier = &scene_before;  // the one the scene shown comes from
int matrix_number, matrix_kept = -1;
int vertices_made;
uint32_t swap_with;
bool swap_asked, shown_changed;

uint32_t packed;                // commands of a word sent at 0x04000400 that still wait
uint32_t parameters[32];
int parameters_got, single = -1;  // or the command written at its own address

int parameters_of(int command) {
  switch (command) {
    case 0x16: case 0x18: return 16;
    case 0x17: case 0x19: return 12;
    case 0x1A: return 9;
    case 0x1B: case 0x1C: case 0x70: return 3;
    case 0x23: case 0x71: return 2;
    case 0x34: return 32;
    case 0x11: case 0x15: case 0x41: return 0;
  }
  if (command < 0x10 || (command > 0x1C && command < 0x20) || (command > 0x2B && command < 0x30) || (command > 0x34 && command < 0x40) ||
      (command > 0x41 && command != 0x50 && command != 0x60 && command != 0x72))
    return -1;
  return 1;
}

Matrix times(const Matrix& a, const Matrix& b) {
  Matrix r;
  for (size_t i = 0; i < 4; ++i)
    for (size_t j = 0; j < 4; ++j) {
      int64_t v = 0;
      for (size_t k = 0; k < 4; ++k) v += int64_t(a[i * 4 + k]) * b[k * 4 + j];
      r[i * 4 + j] = int32_t(v >> 12);
    }
  return r;
}

void change(const Matrix& m, bool load) {
  clip_old = true;
  const auto on = [&](Matrix& to) { to = load ? m : times(m, to); };
  if (mode == 0) on(projection);
  else if (mode == 3) on(texturing);
  else {
    on(position);
    if (mode == 2) on(direction);
  }
}

const Matrix& clip_matrix() {
  if (clip_old) clip = times(position, projection), clip_old = false, ++matrix_number;
  return clip;
}

int32_t dot(const int32_t* a, const int32_t* b) {
  return int32_t((int64_t(a[0]) * b[0] + int64_t(a[1]) * b[1] + int64_t(a[2]) * b[2]) >> 12);
}
void turn(const int32_t* v, int32_t* out) {
  for (size_t j = 0; j < 3; ++j)
    out[j] = int32_t((int64_t(v[0]) * direction[j] + int64_t(v[1]) * direction[4 + j] + int64_t(v[2]) * direction[8 + j]) >> 12);
}
// ten bits, 9 of them after the point, to 12 after the point
int32_t tenth(uint32_t v, int at) { return int32_t(v << (22 - at)) >> 22 << 3; }

void unpack(uint32_t v, uint8_t* out) {
  for (int i = 0; i < 3; ++i) out[i] = v >> (5 * i) & 31;
}

void set_normal(uint32_t v) {
  const int32_t n[3] = {tenth(v, 0), tenth(v, 10), tenth(v, 20)};
  if (texture >> 30 == 2) {
    tex_s = raw_s + int32_t((int64_t(n[0]) * texturing[0] + int64_t(n[1]) * texturing[4] + int64_t(n[2]) * texturing[8]) >> 20);
    tex_t = raw_t + int32_t((int64_t(n[0]) * texturing[1] + int64_t(n[1]) * texturing[5] + int64_t(n[2]) * texturing[9]) >> 20);
  }
  int32_t t[3];
  turn(n, t);
  turned_now.normal = {float(t[0]), float(t[1]), float(t[2])}, turned_now.lit = attributes & 15;
  int32_t sum[3] = {emission[0] << 12, emission[1] << 12, emission[2] << 12};
  for (int l = 0; l < 4; ++l) {
    if (!(attributes >> l & 1)) continue;
    const int32_t lit = std::clamp(-dot(light_direction[l], t), 0, 4096);
    int32_t gloss = std::clamp(-dot(light_half[l], t), 0, 4096);
    gloss = gloss * gloss >> 12;
    if (shine_table) gloss = shine[std::min(127, gloss >> 5)] << 4;
    for (int c = 0; c < 3; ++c) sum[c] += light_color[l][c] * (diffuse[c] * lit + specular[c] * gloss + ambient[c] * 4096) / 32;
  }
  for (int c = 0; c < 3; ++c) color_now[c] = uint32_t(std::min(31, sum[c] >> 12));
}

void set_coordinates(uint32_t v) {
  raw_s = int16_t(v), raw_t = int16_t(v >> 16);
  tex_s = raw_s, tex_t = raw_t;
  if (texture >> 30 == 1) {
    tex_s = int32_t((int64_t(raw_s) * texturing[0] + int64_t(raw_t) * texturing[4] + texturing[8] + texturing[12]) >> 12);
    tex_t = int32_t((int64_t(raw_s) * texturing[1] + int64_t(raw_t) * texturing[5] + texturing[9] + texturing[13]) >> 12);
  }
}

// ---- from corners to polygons
Vertex between(const Vertex& a, const Vertex& b, int64_t da, int64_t db) {
  Vertex v;
  const double k = double(da) / double(da - db);
  const auto mix = [k](int32_t x, int32_t y) { return int32_t(std::lround(x + (double(y) - x) * k)); };
  for (int i = 0; i < 4; ++i) v.at[i] = mix(a.at[i], b.at[i]);
  for (int i = 0; i < 3; ++i) v.color[i] = mix(a.color[i], b.color[i]);
  v.s = mix(a.s, b.s), v.t = mix(a.t, b.t);
  return v;
}

// `more`: how far that side is, in 256ths of the screen's half
int cut(Vertex* v, int n, int axis, int sign, int64_t more = 256) {
  Vertex out[10];
  int m = 0;
  const auto inside = [&](const Vertex& a) { return a.at[3] * more - int64_t(sign) * a.at[axis] * 256; };
  if (std::all_of(v, v + n, [&](const Vertex& a) { return inside(a) >= 0; })) return n;
  for (int i = 0; i < n; ++i) {
    const Vertex &a = v[i], &b = v[(i + 1) % n];
    const int64_t da = inside(a), db = inside(b);
    if (da >= 0 && m < 10) out[m++] = a;
    if ((da >= 0) != (db >= 0) && m < 10) {
      out[m] = between(a, b, da, db);
      out[m].at[axis] = int32_t(sign * (out[m].at[3] * more / 256));
      ++m;
    }
  }
  std::copy(out, out + m, v);
  return m;
}

bool sees_wider() {
  if (!side || view[0] || view[2] != 255) return false;
  const Matrix& m = clip_matrix();
  return m[3] || m[7] || m[11];
}

// What is left of a figure on the screen, if anything
bool fit(const Figure& f, Polygon& p) {
  const uint32_t attributes = f.attributes, texture = f.texture;
  const int* const view = f.view;
  int n = f.count;
  Vertex v[10];
  std::copy(f.corners, f.corners + n, v);

  // which side is seen: the sign of the area as projected
  const auto cross = [&](int a, int b, int c) {
    const double ax = v[a].at[0], ay = v[a].at[1], aw = v[a].at[3], bx = v[b].at[0], by = v[b].at[1], bw = v[b].at[3], cx = v[c].at[0], cy = v[c].at[1], cw = v[c].at[3];
    return ax * (by * cw - cy * bw) - ay * (bx * cw - cx * bw) + aw * (bx * cy - cx * by);
  };
  double side = cross(0, 1, 2);
  if (side == 0 && n == 4) side = cross(0, 2, 3);
  if (side > 0 ? !(attributes & 0x80) : side < 0 ? !(attributes & 0x40) : false) return false;

  if (!(attributes & 0x1000))  // beyond the far side: whole or not at all
    for (int i = 0; i < n; ++i)
      if (v[i].at[2] > v[i].at[3]) return false;
  // what is seen in depth goes on beyond the sides; a flat menu or a score stays where it is
  const int beyond = f.beyond;
  for (int axis = 2; axis >= 0; --axis)
    for (int sign : {1, -1})
      if (n = cut(v, n, axis, sign, axis ? 256 : 256 + 2 * beyond); n < 3) return false;

  p.attributes = attributes, p.texture = texture, p.palette = f.palette, p.count = n;
  p.top = 1000, p.bottom = -1000;
  const int format = texture >> 26 & 7, alpha = attributes >> 16 & 31;
  p.see_through = (alpha > 0 && alpha < 31) || ((format == 1 || format == 6) && (attributes >> 4 & 3) != 1);
  const int wide = (view[2] - view[0] + 1) & 511, tall = (view[3] - view[1] + 1) & 255;
  for (int i = 0; i < n; ++i) {
    const int64_t w = std::max(1, v[i].at[3]);
    Corner& c = p.corners[i];
    c.x = int(((v[i].at[0] + w) * wide * 256 + 2 * w * beyond * 256) / (2 * w)) + (view[0] - beyond) * 256;
    c.y = int((w - v[i].at[1]) * tall * 256 / (2 * w)) + (191 - view[3]) * 256;
    c.x = std::clamp(c.x, -beyond * 256, (256 + beyond) * 256), c.y = std::clamp(c.y, 0, 192 * 256);
    c.w = 1.0f / float(w);
    c.z = float((v[i].at[2] * 0x4000ll / w + 0x3FFF) * 0x200);
    for (int k = 0; k < 3; ++k) c.color[k] = float(v[i].color[k]) * c.w;
    c.s = float(v[i].s) * c.w, c.t = float(v[i].t) * c.w;
    p.top = std::min(p.top, c.y >> 8), p.bottom = std::max(p.bottom, c.y >> 8);
  }
  p.first = p.top, p.last = p.bottom;
  return true;
}

// ---- rounder models: a surface lit by normals says how it bends. Each of its polygons becomes a curved patch (PN triangles,
// Vlachos and others, 2001) made of small ones. Only where they are on the screen changes: how deep they are does not, so
// what lies on a surface, as an eye on a face, stays on it.
// The idea of doing so to a DS game, and of leaving hard edges as they are, is SM64DS DX's (MIT)
constexpr int kPieces = 3;  // of each side

using Three = std::array<float, 3>;
Three operator-(const Three& a, const Three& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Three operator*(const Three& a, float k) { return {a[0] * k, a[1] * k, a[2] * k}; }
float along(const Three& a, const Three& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Three across(const Three& a, const Three& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
bool make_unit(Three& v) {
  const float l = std::sqrt(along(v, v));
  if (l < 1e-6f) return false;
  v = v * (1 / l);
  return true;
}

// Corners that are at one place are one, whatever strip or bone they came from
class Places {
 public:
  void clear() { all_.clear(), first_.clear(); }
  int of(const Three& p) {
    constexpr float kCell = 32, kNear = 4;
    int from[3], to[3];
    for (size_t i = 0; i < 3; ++i) from[i] = int(std::floor((p[i] - kNear) / kCell)), to[i] = int(std::floor((p[i] + kNear) / kCell));
    for (int x = from[0]; x <= to[0]; ++x)
      for (int y = from[1]; y <= to[1]; ++y)
        for (int z = from[2]; z <= to[2]; ++z)
          if (const auto it = first_.find(key(x, y, z)); it != first_.end())
            for (int i = it->second; i >= 0; i = all_[size_t(i)].next) {
              const Three d = all_[size_t(i)].at - p;
              if (std::fabs(d[0]) <= kNear && std::fabs(d[1]) <= kNear && std::fabs(d[2]) <= kNear) return i;
            }
    const int n = int(all_.size());
    const auto [it, added] = first_.try_emplace(key(int(std::floor(p[0] / kCell)), int(std::floor(p[1] / kCell)), int(std::floor(p[2] / kCell))), n);
    all_.push_back({p, added ? -1 : it->second}), it->second = n;
    return n;
  }

 private:
  static uint64_t key(int x, int y, int z) { return uint64_t(uint32_t(x) & 0x1FFFFF) | uint64_t(uint32_t(y) & 0x1FFFFF) << 21 | uint64_t(uint32_t(z) & 0x1FFFFF) << 42; }
  struct One { Three at; int next; };
  std::vector<One> all_;
  std::unordered_map<uint64_t, int> first_;
};

// Finds how the figures of a scene bend
void find_bows(Scene& scene) {
  scene.bows.clear(), scene.bow.assign(scene.figures.size(), -1);
  if (scene.turned.size() != scene.figures.size()) return;  // it was asked for midway
  struct Side { int users; float bends; Three normal[2]; };  // an edge, by the corners it goes between
  struct Known { int at[4]; Three normal[4]; bool can; };
  static Places places;
  static std::vector<Known> known;
  static std::unordered_map<uint64_t, Side> sides;
  places.clear(), sides.clear(), known.resize(scene.figures.size());
  const auto side_of = [](int a, int b) { return uint64_t(uint32_t(std::min(a, b))) << 32 | uint32_t(std::max(a, b)); };
  for (size_t i = 0; i < scene.figures.size(); ++i) {
    const Figure& f = scene.figures[i];
    const auto& t = scene.turned[i];
    Known& k = known[i];
    k.can = f.deep && (f.attributes >> 4 & 3) != 3 && f.attributes >> 16 & 31;
    if (!f.deep) continue;
    for (int c = 0; c < f.count; ++c) k.at[c] = places.of(t[size_t(c)].at), k.normal[c] = t[size_t(c)].normal, k.can = k.can && t[size_t(c)].lit && f.corners[c].at[3] > 64 && make_unit(k.normal[c]);
    float bends[4] = {};
    Three face = across(t[1].at - t[0].at, t[2].at - t[0].at);
    if (f.count == 4) face = face - across(t[3].at - t[0].at, t[2].at - t[0].at);
    if (k.can = k.can && make_unit(face); k.can)  // a box lit as if it were a ball stays a box
      for (int c = 0; c < f.count; ++c) bends[c] = std::clamp((std::fabs(along(k.normal[c], face)) - 0.55f) * 6, 0.f, 1.f);
    for (int c = 0; c < f.count; ++c) {
      int a = c, b = (c + 1) % f.count;
      if (k.at[a] > k.at[b]) std::swap(a, b);
      const auto [it, added] = sides.try_emplace(side_of(k.at[a], k.at[b]), Side{0, 1, {k.normal[a], k.normal[b]}});
      Side& s = it->second;
      ++s.users, s.bends = k.can ? std::min({s.bends, bends[a], bends[b]}) : 0;
      if (!added && s.bends > 0)  // a hard edge, or a seam, stays straight
        for (const auto& [mine, its] : {std::pair(k.normal[a], s.normal[0]), std::pair(k.normal[b], s.normal[1])})
          if (along(mine, its) < 0.995f) s.bends = 0;
    }
  }
  for (size_t i = 0; i < scene.figures.size(); ++i) {
    const Figure& f = scene.figures[i];
    const Known& k = known[i];
    if (!k.can) continue;
    const auto& t = scene.turned[i];
    const Matrix& eye = scene.projections[size_t(t[0].projection)];
    // how far the point a third of the way from a to b goes, on the screen's scale; 0: less than a quarter of a point, not seen
    const auto pull = [&](int a, int b, bool inside) {
      const Side* s = inside ? nullptr : &sides[side_of(k.at[a], k.at[b])];
      if (s && (s->users < 2 || s->bends <= 0)) return Three{0, 0, 0};
      const Three& n = s ? s->normal[k.at[a] > k.at[b]] : k.normal[a];
      const Three d = n * (-along(t[size_t(b)].at - t[size_t(a)].at, n) / 3 * (s ? s->bends : 1));
      Three out;
      for (size_t j = 0; j < 3; ++j) {
        const size_t to = j == 2 ? 3 : j;
        out[j] = (d[0] * float(eye[to]) + d[1] * float(eye[4 + to]) + d[2] * float(eye[8 + to])) / 4096;
      }
      const float least = float(std::min(f.corners[a].at[3], f.corners[b].at[3])) / 512;
      return std::fabs(out[0]) + std::fabs(out[1]) + std::fabs(out[2]) < least ? Three{0, 0, 0} : out;
    };
    Bow bow;
    bool any = false;
    for (int n = 0; n < f.count - 2; ++n) {
      const int corner[3] = {0, 1 + n, 2 + n};
      Bow::Part& p = bow.parts[n];
      p.middle = {0, 0, 0};
      for (int s = 0; s < 3; ++s) {
        const int a = corner[s], b = corner[(s + 1) % 3];
        const bool inside = f.count == 4 && (n ? s == 0 : s == 2);  // where a square is cut in two
        p.sides[s][0] = pull(a, b, inside), p.sides[s][1] = pull(b, a, inside);
        for (size_t j = 0; j < 3; ++j) {
          p.middle[j] += (p.sides[s][0][j] + p.sides[s][1][j]) / 4;
          any = any || (!inside && (p.sides[s][0][j] != 0 || p.sides[s][1][j] != 0));
        }
      }
    }
    if (any) scene.bow[i] = int(scene.bows.size()), scene.bows.push_back(bow);
  }
}

// The small ones of a figure that bends. Whether any is seen
bool add_pieces(const Figure& f, const Bow& bow, std::vector<Polygon>& out) {
  Polygon whole;
  const bool seen = fit(f, whole);
  const size_t before = out.size();
  Figure piece = f;
  piece.count = 3;
  for (int n = 0; n < f.count - 2; ++n) {
    const Vertex* const corner[3] = {&f.corners[0], &f.corners[1 + n], &f.corners[2 + n]};
    const Bow::Part& p = bow.parts[n];
    Vertex points[kPieces + 1][kPieces + 1];
    for (int y = 0; y <= kPieces; ++y)
      for (int x = 0; x + y <= kPieces; ++x) {
        Vertex& v = points[y][x];
        if (!x && !y) v = *corner[0];
        else if (x == kPieces) v = *corner[1];
        else if (y == kPieces) v = *corner[2];
        else {
          const float part[3] = {float(kPieces - x - y) / kPieces, float(x) / kPieces, float(y) / kPieces};
          const auto mix = [&](auto of) { return float(of(*corner[0])) * part[0] + float(of(*corner[1])) * part[1] + float(of(*corner[2])) * part[2]; };
          Three off = p.middle * (6 * part[0] * part[1] * part[2]);
          for (int s = 0; s < 3; ++s) {
            const float a = part[s], b = part[(s + 1) % 3];
            for (size_t j = 0; j < 3; ++j) off[j] += 3 * a * b * (a * p.sides[s][0][j] + b * p.sides[s][1][j]);
          }
          const float w = mix([](const Vertex& c) { return c.at[3]; }), bent = w + off[2], by = bent > 1 ? w / bent : 1;
          v.at[0] = int32_t(std::lround((mix([](const Vertex& c) { return c.at[0]; }) + off[0]) * by));
          v.at[1] = int32_t(std::lround((mix([](const Vertex& c) { return c.at[1]; }) + off[1]) * by));
          v.at[2] = int32_t(std::lround(mix([](const Vertex& c) { return c.at[2]; }))), v.at[3] = int32_t(std::lround(w));
          for (int i = 0; i < 3; ++i) v.color[i] = int32_t(std::lround(mix([i](const Vertex& c) { return c.color[i]; })));
          v.s = int32_t(std::lround(mix([](const Vertex& c) { return c.s; }))), v.t = int32_t(std::lround(mix([](const Vertex& c) { return c.t; })));
        }
      }
    const auto add = [&](const Vertex& a, const Vertex& b, const Vertex& c) {
      piece.corners[0] = a, piece.corners[1] = b, piece.corners[2] = c;
      Polygon& made_one = out.emplace_back();
      if (!fit(piece, made_one)) return out.pop_back();
      made_one.piece = true;
      if (seen) made_one.first = whole.first, made_one.last = whole.last;  // drawn when the whole would be
    };
    for (int y = 0; y < kPieces; ++y)
      for (int x = 0; x + y < kPieces; ++x) {
        add(points[y][x], points[y][x + 1], points[y + 1][x]);
        if (x + y < kPieces - 1) add(points[y][x + 1], points[y + 1][x + 1], points[y + 1][x]);
      }
  }
  return out.size() > before;
}

void finish(const Vertex* from, const Turned* turned, int n) {
  if (made.size() >= 2048 || vertices_made + n > 6144) return;
  Figure f;
  f.attributes = attributes, f.texture = texture, f.palette = palette, f.count = n, f.beyond = sees_wider() ? ds::side : 0;
  std::copy(view, view + 4, f.view), std::copy(from, from + n, f.corners);
  if (Polygon p; fit(f, p)) vertices_made += p.count, made.push_back(p);
  if (!(pictures_each || round_models) || scene_made.figures.size() >= 8192) return;
  const Matrix& m = clip_matrix();
  if (matrix_kept != matrix_number) scene_made.matrices.push_back(m), matrix_kept = matrix_number;
  f.matrix = int(scene_made.matrices.size()) - 1, f.deep = m[3] || m[7] || m[11];
  f.model = uint64_t(n) << 32 | (texture >> 20 & 0x3FF);  // (the picture on it may change)
  for (int i = 0; i < n; ++i) f.model = (f.model ^ f.corners[i].model) * 0x9E3779B97F4A7C15u, f.model ^= f.model >> 29;
  scene_made.figures.push_back(f);
  if (!round_models) return;
  if (scene_made.projections.empty() || scene_made.projections.back() != projection) scene_made.projections.push_back(projection);
  auto& t = scene_made.turned.emplace_back();
  std::copy(turned, turned + n, t.begin());
  t[0].projection = int(scene_made.projections.size()) - 1;
}

void vertex() {
  const Matrix& m = clip_matrix();
  if (texture >> 30 == 3) {
    tex_s = raw_s + int32_t((int64_t(last[0]) * texturing[0] + int64_t(last[1]) * texturing[4] + int64_t(last[2]) * texturing[8]) >> 24);
    tex_t = raw_t + int32_t((int64_t(last[0]) * texturing[1] + int64_t(last[1]) * texturing[5] + int64_t(last[2]) * texturing[9]) >> 24);
  }
  Vertex v;
  for (size_t j = 0; j < 4; ++j)
    v.at[j] = int32_t((int64_t(last[0]) * m[j] + int64_t(last[1]) * m[4 + j] + int64_t(last[2]) * m[8 + j] + (int64_t(m[12 + j]) << 12)) >> 12);
  for (int i = 0; i < 3; ++i) v.color[i] = color_now[i] ? int32_t(color_now[i] * 2 + 1) : 0;
  v.s = tex_s, v.t = tex_t;
  v.model = uint64_t(uint16_t(last[0])) | uint64_t(uint16_t(last[1])) << 16 | uint64_t(uint16_t(last[2])) << 32;
  if (round_models) {
    Turned& t = pending_turned[corners] = turned_now;
    for (size_t j = 0; j < 3; ++j) t.at[j] = float((double(last[0]) * position[j] + double(last[1]) * position[4 + j] + double(last[2]) * position[8 + j]) / 4096 + position[12 + j]);
  }
  pending[corners++] = v;
  switch (figure) {
    case 0:
      if (corners == 3) finish(pending, pending_turned, 3), corners = 0;
      break;
    case 1:
      if (corners == 4) finish(pending, pending_turned, 4), corners = 0;
      break;
    case 2:
      if (corners == 3) {
        const Vertex other[3] = {pending[1], pending[0], pending[2]};
        const Turned turned[3] = {pending_turned[1], pending_turned[0], pending_turned[2]};
        finish(strip_odd ? other : pending, strip_odd ? turned : pending_turned, 3);
        strip_odd = !strip_odd;
        pending[0] = pending[1], pending[1] = pending[2], pending_turned[0] = pending_turned[1], pending_turned[1] = pending_turned[2], corners = 2;
      }
      break;
    case 3:
      if (corners == 4) {
        const Vertex other[4] = {pending[0], pending[1], pending[3], pending[2]};
        const Turned turned[4] = {pending_turned[0], pending_turned[1], pending_turned[3], pending_turned[2]};
        finish(other, turned, 4);
        pending[0] = pending[2], pending[1] = pending[3], pending_turned[0] = pending_turned[2], pending_turned[1] = pending_turned[3], corners = 2;
      }
      break;
  }
}

void run(int command, const uint32_t* p) {
  const auto matrix = [&](int rows, int columns) {
    Matrix m = kSame;
    for (int i = 0; i < rows; ++i)
      for (int j = 0; j < columns; ++j) m[size_t(i * 4 + j)] = int32_t(*p++);
    return m;
  };
  const auto low = [](uint32_t v) { return int32_t(int16_t(v)); };
  const auto high = [](uint32_t v) { return int32_t(int16_t(v >> 16)); };
  switch (command) {
    case 0x10: mode = p[0] & 3; break;
    case 0x11:
      if (mode == 0) stack_error |= projection_stack_at != 0, projection_kept = projection, projection_stack_at = 1;
      else if (mode == 3) texturing_kept = texturing;
      else {
        stack_error |= stack_at >= 31;
        position_stack[stack_at & 31] = position, direction_stack[stack_at & 31] = direction, stack_at = (stack_at + 1) & 63;
      }
      break;
    case 0x12:
      if (mode == 0) stack_error |= projection_stack_at == 0, projection = projection_kept, projection_stack_at = 0;
      else if (mode == 3) texturing = texturing_kept;
      else {
        stack_at = (stack_at - (int32_t(p[0] << 26) >> 26)) & 63;
        stack_error |= stack_at >= 31;
        position = position_stack[stack_at & 31], direction = direction_stack[stack_at & 31];
      }
      clip_old = true;
      break;
    case 0x13:
      if (mode == 0) projection_kept = projection;
      else if (mode == 3) texturing_kept = texturing;
      else position_stack[p[0] & 31] = position, direction_stack[p[0] & 31] = direction;
      break;
    case 0x14:
      if (mode == 0) projection = projection_kept;
      else if (mode == 3) texturing = texturing_kept;
      else position = position_stack[p[0] & 31], direction = direction_stack[p[0] & 31];
      clip_old = true;
      break;
    case 0x15: change(kSame, true); break;
    case 0x16: change(matrix(4, 4), true); break;
    case 0x17: change(matrix(4, 3), true); break;
    case 0x18: change(matrix(4, 4), false); break;
    case 0x19: change(matrix(4, 3), false); break;
    case 0x1A: change(matrix(3, 3), false); break;
    case 0x1B: {
      Matrix m = kSame;
      m[0] = int32_t(p[0]), m[5] = int32_t(p[1]), m[10] = int32_t(p[2]);
      const int was = mode;
      if (mode == 2) mode = 1;  // directions keep their length
      change(m, false);
      mode = was;
      break;
    }
    case 0x1C: {
      Matrix m = kSame;
      m[12] = int32_t(p[0]), m[13] = int32_t(p[1]), m[14] = int32_t(p[2]);
      change(m, false);
      break;
    }
    case 0x20:
      for (int i = 0; i < 3; ++i) color_now[i] = p[0] >> (5 * i) & 31;
      turned_now.lit = false;
      break;
    case 0x21: set_normal(p[0]); break;
    case 0x22: set_coordinates(p[0]); break;
    case 0x23: last[0] = low(p[0]), last[1] = high(p[0]), last[2] = low(p[1]), vertex(); break;
    case 0x24:
      for (int i = 0; i < 3; ++i) last[i] = int32_t(p[0] << (22 - 10 * i)) >> 22 << 6;
      vertex();
      break;
    case 0x25: last[0] = low(p[0]), last[1] = high(p[0]), vertex(); break;
    case 0x26: last[0] = low(p[0]), last[2] = high(p[0]), vertex(); break;
    case 0x27: last[1] = low(p[0]), last[2] = high(p[0]), vertex(); break;
    case 0x28:
      for (int i = 0; i < 3; ++i) last[i] = int16_t(last[i] + (int32_t(p[0] << (22 - 10 * i)) >> 22));
      vertex();
      break;
    case 0x29: attributes_next = p[0]; break;
    case 0x2A: texture = p[0]; break;
    case 0x2B: palette = p[0] & 0x1FFF; break;
    case 0x30:
      unpack(p[0], diffuse), unpack(p[0] >> 16, ambient);
      if (p[0] & 0x8000) {
        for (int i = 0; i < 3; ++i) color_now[i] = diffuse[i];
        turned_now.lit = false;
      }
      break;
    case 0x31: unpack(p[0], specular), unpack(p[0] >> 16, emission), shine_table = p[0] & 0x8000; break;
    case 0x32: {
      const int l = p[0] >> 30;
      const int32_t v[3] = {tenth(p[0], 0), tenth(p[0], 10), tenth(p[0], 20)};
      turn(v, light_direction[l]);
      for (int i = 0; i < 3; ++i) light_half[l][i] = (light_direction[l][i] - (i == 2 ? 4096 : 0)) / 2;
      break;
    }
    case 0x33: unpack(p[0], light_color[p[0] >> 30]); break;
    case 0x34: std::memcpy(shine, p, 128); break;
    case 0x40: figure = p[0] & 3, corners = 0, strip_odd = false, attributes = attributes_next; break;
    case 0x41: break;
    case 0x50: swap_with = p[0] & 3, swap_asked = true; break;
    case 0x60:
      for (int i = 0; i < 4; ++i) view[i] = p[0] >> (8 * i) & 255;
      break;
    case 0x70: {
      const int32_t from[3] = {low(p[0]), high(p[0]), low(p[1])}, size[3] = {high(p[1]), low(p[2]), high(p[2])};
      const Matrix& m = clip_matrix();
      int outside = 63;  // the sides all of its corners are beyond of
      for (int c = 0; c < 8; ++c) {
        int64_t v[4];
        for (size_t j = 0; j < 4; ++j) {
          int64_t sum = int64_t(m[12 + j]) << 12;
          for (size_t i = 0; i < 3; ++i) sum += int64_t(from[i] + (c >> i & 1 ? size[i] : 0)) * m[i * 4 + j];
          v[j] = sum >> 12;
        }
        int here = 0;
        if (sees_wider()) v[0] = v[0] * 256 / (256 + 2 * side);  // what a wider view shows is not to be left out
        for (int i = 0; i < 3; ++i) here |= (v[i] > v[3]) << (i * 2) | (v[i] < -v[3]) << (i * 2 + 1);
        outside &= here;
      }
      box_seen = !outside;
      break;
    }
    case 0x71: {
      last[0] = low(p[0]), last[1] = high(p[0]), last[2] = low(p[1]);
      const Matrix& m = clip_matrix();
      for (size_t j = 0; j < 4; ++j)
        test_position[j] = int32_t((int64_t(last[0]) * m[j] + int64_t(last[1]) * m[4 + j] + int64_t(last[2]) * m[8 + j] + (int64_t(m[12 + j]) << 12)) >> 12);
      break;
    }
    case 0x72: {
      const int32_t v[3] = {tenth(p[0], 0), tenth(p[0], 10), tenth(p[0], 20)};
      int32_t t[3];
      turn(v, t);
      for (int i = 0; i < 3; ++i) test_direction[i] = int16_t(int32_t(uint32_t(t[i]) << 19) >> 19);
      break;
    }
  }
}

// ---- the picture
struct Texture {
  std::shared_ptr<const Pixels> pixels;
  uint32_t version = 0, colors_end = 0;  // of video memory when last looked at; how far its colors go
  uint64_t made_of = 0;                  // the sum of the bytes it comes from
};
std::unordered_map<uint64_t, Texture> textures;

uint32_t wider(uint16_t c, uint32_t alpha) {
  uint32_t out = alpha << 24;
  for (int i = 0; i < 3; ++i) {
    const uint32_t v = c >> (5 * i) & 31;
    out |= (v ? v * 2 + 1 : 0) << (8 * i);
  }
  return out;
}

uint8_t texture_byte(uint32_t at) {
  const int32_t base = views.textures[at >> 17 & 3];
  return base < 0 ? 0 : memory[uint32_t(base) + (at & 0x1FFFF)];
}
uint16_t palette_color(uint32_t at) {
  const uint32_t slot = at >> 14 & 7;
  const int32_t base = slot < 6 ? views.texture_palettes[slot] : -1;
  if (base < 0) return 0;
  uint16_t v;
  std::memcpy(&v, memory + base + (at & 0x3FFE), 2);
  return v;
}

// A sum of `size` bytes as the 3D part sees them, in the textures or in their palettes
uint64_t sum_of(uint64_t sum, uint32_t at, uint32_t size, bool palettes) {
  const uint32_t whole = palettes ? 0x4000 : 0x20000;
  for (uint32_t end = at + size; at < end;) {
    const uint32_t slot = palettes ? at >> 14 & 7 : at >> 17 & 3, n = std::min(end - at, whole - (at & (whole - 1)));
    const int32_t base = !palettes ? views.textures[slot] : slot < 6 ? views.texture_palettes[slot] : -1;
    if (base < 0) sum = (sum ^ n) * 0x9E3779B97F4A7C15u;
    for (uint32_t i = 0; base >= 0 && i < n; i += 8) {
      uint64_t v = 0;
      std::memcpy(&v, memory + base + (at & (whole - 1)) + i, std::min(8u, n - i));
      sum = (sum ^ v) * 0x9E3779B97F4A7C15u, sum ^= sum >> 32;
    }
    at += n;
  }
  return sum;
}

const Texture& texture_of(uint32_t what, uint32_t colors) {
  const uint64_t key = uint64_t(colors) << 32 | (what & 0x3FF0FFFF);
  Texture& t = textures[key];
  if (t.pixels && t.version == texture_version) return t;
  const int wide = 8 << (what >> 20 & 7), tall = 8 << (what >> 23 & 7);
  const uint32_t from = (what & 0xFFFF) * 8, format = what >> 26 & 7, first = colors * (format == 2 ? 8 : 16);
  const bool hole = what >> 29 & 1;
  // games put textures in video memory all the time, most of them somewhere else: made again only if its own bytes changed
  static constexpr uint32_t kBits[8] = {0, 8, 2, 4, 8, 2, 8, 16}, kColors[8] = {0, 32, 4, 16, 256, 0, 8, 0};
  const uint32_t points = uint32_t(wide * tall), second_from = 0x20000 + ((from & 0x1FFFF) >> 1) + (from >= 0x40000 ? 0x10000 : 0);
  const auto look = [&] {
    uint64_t sum = sum_of(1, from, points * kBits[format] / 8, false);
    if (format == 5) sum = sum_of(sum, second_from, points / 8, false);
    return sum_of(sum, first, t.colors_end - first, true);
  };
  if (!t.colors_end) t.colors_end = first + kColors[format] * 2;
  t.version = texture_version;
  if (t.pixels && look() == t.made_of) return t;
  t.colors_end = first + kColors[format] * 2;
  static uint64_t number;
  const auto made = std::make_shared<Pixels>();
  made->wide = wide, made->tall = tall, made->number = ++number;
  made->texels.resize(points);
  for (uint32_t y = 0; y < uint32_t(tall); ++y)
    for (uint32_t x = 0; x < uint32_t(wide); ++x) {
      const uint32_t n = y * uint32_t(wide) + x;
      uint32_t out = 0;
      switch (format) {
        case 1: {
          const uint8_t v = texture_byte(from + n);
          const uint32_t a = v >> 5;
          out = wider(palette_color(first + (v & 31) * 2), a * 4 + a / 2);
          break;
        }
        case 2: case 3: case 4: {
          const int bits = format == 2 ? 2 : format == 3 ? 4 : 8;
          const uint32_t v = texture_byte(from + n * uint32_t(bits) / 8) >> (n * uint32_t(bits) & 7) & ((1u << bits) - 1);
          if (v || !hole) out = wider(palette_color(first + v * 2), 31);
          break;
        }
        case 5: {
          const uint32_t block = (y / 4) * uint32_t(wide / 4) + x / 4, at = from + block * 4;
          const uint32_t v = texture_byte(at + (y & 3)) >> ((x & 3) * 2) & 3;
          const uint32_t second = 0x20000 + ((at & 0x1FFFF) >> 1) + (at >= 0x40000 ? 0x10000 : 0);
          const uint32_t info = uint32_t(texture_byte(second) | texture_byte(second + 1) << 8), base = first + (info & 0x3FFF) * 4;
          t.colors_end = std::max(t.colors_end, base + 8);
          const uint16_t c0 = palette_color(base), c1 = palette_color(base + 2);
          const auto mix = [&](uint32_t a, uint32_t b, int shift) {
            uint16_t r = 0;
            for (int i = 0; i < 15; i += 5) r |= uint16_t(((c0 >> i & 31) * a + (c1 >> i & 31) * b) >> shift << i);
            return r;
          };
          switch (info >> 14) {
            case 0: out = v == 3 ? 0 : wider(palette_color(base + v * 2), 31); break;
            case 1: out = v == 3 ? 0 : wider(v == 0 ? c0 : v == 1 ? c1 : mix(1, 1, 1), 31); break;
            case 2: out = wider(palette_color(base + v * 2), 31); break;
            case 3: out = wider(v == 0 ? c0 : v == 1 ? c1 : v == 2 ? mix(5, 3, 3) : mix(3, 5, 3), 31); break;
          }
          break;
        }
        case 6: {
          const uint8_t v = texture_byte(from + n);
          out = wider(palette_color(first + (v & 7) * 2), v >> 3);
          break;
        }
        case 7: {
          const uint16_t v = uint16_t(texture_byte(from + n * 2) | texture_byte(from + n * 2 + 1) << 8);
          out = v & 0x8000 ? wider(v, 31) : 0;
          break;
        }
      }
      made->texels[n] = out, made->whole &= out >> 24 == 31;
    }
  t.pixels = made, t.made_of = look();
  return t;
}

struct Dot {
  uint32_t color;  // 6 bits a color, the opacity from bit 24
  float depth;
  uint8_t solid_id, clear_id;  // of the polygon that is there; of the last see-through one (255: none)
  bool fog, stencil;
};
std::vector<Dot> dots;  // fineness * fineness for each point

int below(float v) {  // the whole number under it
  const int n = int(v);
  return n - (float(n) > v);
}

int wrapped(int v, int size, bool repeats, bool flips) {
  if (!repeats) return std::clamp(v, 0, size - 1);
  if (flips && v & size) return size - 1 - (v & (size - 1));
  return v & (size - 1);
}

// The color between four texels. What is see-through gives none, and a hard outline stays one.
struct Smooth {
  int s0 = INT32_MIN, s1 = INT32_MAX, t0 = INT32_MIN, t1 = INT32_MAX;  // the texels it may take
  explicit Smooth(const Polygon& p) {
    if (p.piece) return;
    // a flat picture (a button, a letter) is often one of many in its texture: its neighbors stay out
    for (int i = 1; i < p.count; ++i)
      if (p.corners[i].w != p.corners[0].w) return;
    float a = 1e9f, b = -1e9f, c = 1e9f, d = -1e9f;
    for (int i = 0; i < p.count; ++i) {
      const float s = p.corners[i].s / p.corners[i].w / 16, t = p.corners[i].t / p.corners[i].w / 16;
      a = std::min(a, s), b = std::max(b, s), c = std::min(c, t), d = std::max(d, t);
    }
    s0 = int(std::floor(a + .01f)), s1 = std::max(s0, int(std::ceil(b - .01f)) - 1), t0 = int(std::floor(c + .01f)), t1 = std::max(t0, int(std::ceil(d - .01f)) - 1);
  }
  [[gnu::always_inline]] uint32_t of(const Pixels& t, uint32_t how, float s, float v) const {
    constexpr int kFar = 1 << 20;  // more than any texel in 16ths: what is rounded is never negative
    const int in_16ths = int(s * 16 + float(kFar - 8)) - kFar, down_16ths = int(v * 16 + float(kFar - 8)) - kFar;
    const int x = in_16ths >> 4, y = down_16ths >> 4, fx = in_16ths & 15, fy = down_16ths & 15;
    const int xs[2] = {wrapped(std::clamp(x, s0, s1), t.wide, how >> 16 & 1, how >> 18 & 1), wrapped(std::clamp(x + 1, s0, s1), t.wide, how >> 16 & 1, how >> 18 & 1)};
    const int ys[2] = {wrapped(std::clamp(y, t0, t1), t.tall, how >> 17 & 1, how >> 19 & 1), wrapped(std::clamp(y + 1, t0, t1), t.tall, how >> 17 & 1, how >> 19 & 1)};
    const uint32_t *const a = &t.texels[size_t(ys[0] * t.wide)], *const b = &t.texels[size_t(ys[1] * t.wide)];
    const uint32_t texels[4] = {a[xs[0]], a[xs[1]], b[xs[0]], b[xs[1]]}, part[4] = {uint32_t((16 - fx) * (16 - fy)), uint32_t(fx * (16 - fy)), uint32_t((16 - fx) * fy), uint32_t(fx * fy)};
    if ((texels[0] & texels[1] & texels[2] & texels[3]) >> 24 == 31) {  // nearly all of them: the same sums, two colors at once
      uint32_t two = 0x800080, one = 0x80;
      for (int i = 0; i < 4; ++i) two += (texels[i] & 0x3F003F) * part[i], one += (texels[i] >> 8 & 0x3F) * part[i];
      return (two >> 8 & 0x3F003F) | (one >> 8) << 8 | 31u << 24;
    }
    uint32_t color[3] = {0, 0, 0}, all = 0;
    for (int i = 0; i < 4; ++i) {
      const uint32_t texel = texels[i], much = part[i] * (texel >> 24);
      for (int n = 0; n < 3; ++n) color[n] += (texel >> (8 * n) & 63) * much;
      all += much;
    }
    if (!all) return 0;
    const uint32_t format = how >> 26 & 7;
    const uint32_t alpha = format == 1 || format == 6 ? (all + 128) / 256 : all >= 128 * 31 ? 31 : 0;
    return (color[0] + all / 2) / all | (color[1] + all / 2) / all << 8 | (color[2] + all / 2) / all << 16 | alpha << 24;
  }
};

using Four = float __attribute__((vector_size(16)));
using FourWhole = int32_t __attribute__((vector_size(16)));

// The lines from `first` to before `end`, of the finer ones. `plain`: a solid polygon with a texture and no effects,
// as nearly all are: the same, with less to ask at each point
template <bool plain> void draw_as(const Polygon& p, const Pixels* t, uint32_t control, bool by_w, int first, int end) {
  if (p.top * fineness >= end || (p.bottom + 1) * fineness < first) return;
  const uint16_t* toon = io[0] + 0x380 / 2;
  const int kind = plain ? 0 : p.attributes >> 4 & 3;
  const uint32_t opacity = plain ? 31 : p.attributes >> 16 & 31;
  const bool wire = opacity == 0, same_depth = !plain && p.attributes & 0x4000;
  const uint8_t id = p.attributes >> 24 & 63;
  const uint32_t least = control & 4 ? io[0][0x340 / 2] & 31 : 0;

  const int fine = fineness, line = (256 + 2 * side) * fine;
  const bool smooth = smooth_textures && (plain || t);
  const float middle = fine > 1 || smooth ? .5f : 0;  // of a point; the console takes its corner
  const Smooth filter = smooth ? Smooth(p) : Smooth(Polygon{});
  struct { int x, y; } at[10];
  int top = INT32_MAX, bottom = INT32_MIN;
  for (int i = 0; i < p.count; ++i) {
    at[i] = {(p.corners[i].x + side * 256) * fine >> 8, p.corners[i].y * fine >> 8};
    top = std::min(top, at[i].y), bottom = std::max(bottom, at[i].y);
  }

  for (int y = std::max(top, first); y < std::max(bottom, top + 1) && y < end; ++y) {
    // where the line meets the sides
    Corner left{}, right{};
    int found = 0;
    for (int i = 0; i < p.count; ++i) {
      int m = i, o = (i + 1) % p.count;
      if (top == bottom) {
        Corner c = p.corners[i];
        c.x = at[i].x;
        if (!found || c.x < left.x) left = c;
        if (!found || c.x > right.x) right = c;
        ++found;
        continue;
      }
      if (at[m].y > at[o].y) std::swap(m, o);
      if (y < at[m].y || y >= at[o].y) continue;
      const Corner *a = &p.corners[m], *b = &p.corners[o];
      const float k = (float(y - at[m].y) + middle) / float(at[o].y - at[m].y);
      const auto mix = [k](float x, float z) { return x + (z - x) * k; };
      Corner c;
      c.x = at[m].x + (at[o].x - at[m].x) * (y - at[m].y) / (at[o].y - at[m].y), c.y = y;
      c.z = mix(a->z, b->z), c.w = mix(a->w, b->w), c.s = mix(a->s, b->s), c.t = mix(a->t, b->t);
      for (int n = 0; n < 3; ++n) c.color[n] = mix(a->color[n], b->color[n]);
      if (!found || c.x < left.x) left = c;
      if (!found || c.x > right.x) right = c;
      ++found;
    }
    if (!found) continue;
    const int width = std::max(1, right.x - left.x);
    const float each = 1.0f / float(width);
    const Four color = {left.color[0], left.color[1], left.color[2], 0}, more = Four{right.color[0], right.color[1], right.color[2], 0} - color;
    Dot* const dots_here = &dots[size_t(y * line)];
    for (int x = std::max(left.x, 0), last = std::min(left.x + width, line); x < last; ++x) {
      if (wire && y >= top + fine && y < bottom - fine && x >= left.x + fine && x < left.x + width - fine) continue;
      const float k = (float(x - left.x) + middle) * each;
      Dot& d = dots_here[x];
      const float z = left.z + (right.z - left.z) * k;
      if (plain && !by_w && !(z < d.depth)) continue;
      const float w = 1.0f / (left.w + (right.w - left.w) * k);
      const float depth = by_w ? w : z;
      const bool near = same_depth ? std::fabs(depth - d.depth) <= 0x200 : depth < d.depth;
      if (kind == 3 && id == 0) {  // where a shadow falls: behind of what is there
        if (!near) d.stencil = true;
        continue;
      }
      if (kind == 3) {
        const bool falls = d.stencil;
        d.stencil = false;
        if (!falls || d.solid_id == id) continue;
      }
      if (!near) continue;
      const FourWhole lit = __builtin_convertvector((color + more * k) * w + 0.5f, FourWhole);
      int32_t c[3] = {std::clamp(lit[0], 0, 63), std::clamp(lit[1], 0, 63), std::clamp(lit[2], 0, 63)};
      int32_t extra[3] = {0, 0, 0};
      if (kind == 2) {
        const uint32_t shade = wider(toon[c[0] >> 1], 0);
        for (int n = 0; n < 3; ++n) {
          const int32_t v = int32_t(shade >> (8 * n) & 63);
          if (control & 2) extra[n] = v, c[n] = n ? c[0] : c[n];
          else c[n] = v;
        }
      }
      uint32_t alpha = wire ? 31 : opacity;
      if (plain || t) {
        const float s = (left.s + (right.s - left.s) * k) * w / 16.0f, v = (left.t + (right.t - left.t) * k) * w / 16.0f;
        const uint32_t texel = smooth ? filter.of(*t, p.texture, s, v)
            : t->texels[size_t(wrapped(below(v + 1e-4f), t->tall, p.texture >> 17 & 1, p.texture >> 19 & 1) * t->wide + wrapped(below(s + 1e-4f), t->wide, p.texture >> 16 & 1, p.texture >> 18 & 1))];
        const uint32_t ta = texel >> 24;
        for (int n = 0; n < 3; ++n) {
          const int32_t tc = int32_t(texel >> (8 * n) & 63);
          if (kind == 1) c[n] = ta == 31 ? tc : ta == 0 ? c[n] : (tc * int32_t(ta) + c[n] * int32_t(31 - ta)) / 32;
          else c[n] = ((tc + 1) * (c[n] + 1) - 1) / 64;
        }
        if (kind != 1) alpha = ((ta + 1) * (alpha + 1) - 1) / 32;
      }
      if (kind == 2)
        for (int n = 0; n < 3; ++n) c[n] = std::min(63, c[n] + extra[n]);
      if (alpha <= least) continue;
      if (alpha < 31) {
        if (d.clear_id == id) continue;
        const uint32_t under = d.color >> 24;
        if (under && control & 8)
          for (int n = 0; n < 3; ++n) c[n] = (c[n] * int32_t(alpha + 1) + int32_t(d.color >> (8 * n) & 63) * int32_t(31 - alpha)) / 32;
        d.clear_id = id;
        d.fog = d.fog && p.attributes & 0x8000;
        if (p.attributes & 0x800) d.depth = depth;
        alpha = std::max(alpha, under);
      } else {
        d.depth = depth, d.solid_id = id, d.clear_id = 255, d.fog = p.attributes & 0x8000;
      }
      d.color = uint32_t(c[0] | c[1] << 8 | c[2] << 16) | alpha << 24;
    }
  }
}

void draw(const Polygon& p, const Pixels* t, uint32_t control, bool by_w, int first, int end) {
  const bool plain = t && !(p.attributes & 0x4030) && (p.attributes >> 16 & 31) == 31;
  (plain ? draw_as<true> : draw_as<false>)(p, t, control, by_w, first, end);
}

// The picture is made in bands, by a few threads at once: `work` is given each one's number.
class Hands {
 public:
  void share(int parts, const std::function<void(int)>& work) {
    if (threads_.empty()) {
      const int n = std::clamp(int(std::thread::hardware_concurrency()) / 2 - 1, 0, 3);
      for (int i = 0; i < n; ++i) threads_.emplace_back([this] { wait(); });
    }
    {
      std::lock_guard<std::mutex> l(lock_);
      work_ = &work, parts_ = parts, next_ = 0, busy_ = int(threads_.size()), ++turn_;
    }
    begins_.notify_all();
    for (int i; (i = next_++) < parts;) work(i);
    std::unique_lock<std::mutex> l(lock_);
    ends_.wait(l, [this] { return busy_ == 0; });
  }
  ~Hands() {
    {
      std::lock_guard<std::mutex> l(lock_);
      over_ = true;
    }
    begins_.notify_all();
    for (auto& t : threads_) t.join();
  }

 private:
  void wait() {
    uint64_t seen = 0;
    std::unique_lock<std::mutex> l(lock_);
    while (true) {
      begins_.wait(l, [&] { return over_ || turn_ != seen; });
      if (over_) return;
      seen = turn_;
      const auto& work = *work_;
      const int parts = parts_;
      l.unlock();
      for (int i; (i = next_++) < parts;) work(i);
      l.lock();
      if (--busy_ == 0) ends_.notify_one();
    }
  }
  std::vector<std::thread> threads_;
  std::mutex lock_;
  std::condition_variable begins_, ends_;
  const std::function<void(int)>* work_ = nullptr;
  std::atomic<int> next_{0};
  int parts_ = 0, busy_ = 0;
  uint64_t turn_ = 0;
  bool over_ = false;
} hands;

// ---- the pictures in between: each figure part of the way from where it was to where it is
int still, since_swap, swap_every = 1;  // in the console's pictures
bool paired, fresh;       // fresh: the scene shown was not drawn yet
int period;               // from the scene it comes from to this one
// A game with 3D on both screens draws one, then the other, and shows a copy of the one before: a scene comes from the
// one before the last
bool turns;
std::vector<int> partner;  // of each figure shown: the one it was, or -1
bool camera_known;
using Wide = std::array<double, 16>;
Wide camera, camera_back;  // what the points of all that stands still are multiplied by, from the picture before to this one; the opposite

void in_order(std::vector<Polygon>& list) {
  static std::vector<std::pair<uint64_t, uint32_t>> order;
  static std::vector<Polygon> sorted;
  order.clear(), sorted.clear();
  for (const Polygon& p : list) {
    const bool as_sent = p.see_through && swap_with & 1;
    order.emplace_back(uint64_t(p.see_through) << 40 | (as_sent ? 0 : uint64_t(p.last + 2000) << 20 | uint64_t(p.first + 2000)), uint32_t(order.size()));
  }
  std::sort(order.begin(), order.end());
  for (const auto& [key, i] : order) sorted.push_back(list[i]);
  list.swap(sorted);
}

bool inverse(const Matrix& from, Wide& out) {
  double a[4][8] = {};
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) a[i][j] = from[size_t(i * 4 + j)] / 4096.0;
    a[i][4 + i] = 1;
  }
  for (int c = 0; c < 4; ++c) {
    int best = c;
    for (int i = c + 1; i < 4; ++i)
      if (std::fabs(a[i][c]) > std::fabs(a[best][c])) best = i;
    if (std::fabs(a[best][c]) < 1e-7) return false;
    std::swap_ranges(a[c], a[c] + 8, a[best]);
    const double by = 1 / a[c][c];
    for (double& v : a[c]) v *= by;
    for (int i = 0; i < 4; ++i)
      if (const double k = a[i][c]; i != c)
        for (int j = 0; j < 8; ++j) a[i][j] -= k * a[c][j];
  }
  for (int i = 0; i < 16; ++i) out[size_t(i)] = a[i / 4][4 + i % 4];
  return true;
}

// from what one matrix gives to what the other does
bool way(const Matrix& from, const Matrix& to, Wide& out) {
  Wide back;
  if (!inverse(from, back)) return false;
  for (size_t i = 0; i < 4; ++i)
    for (size_t j = 0; j < 4; ++j) {
      out[i * 4 + j] = 0;
      for (size_t k = 0; k < 4; ++k) out[i * 4 + j] += back[i * 4 + k] * to[k * 4 + j] / 4096.0;
    }
  return true;
}

using Place = std::array<double, 4>;

Place moved(const Place& p, const Wide& m) {
  Place out;
  for (size_t j = 0; j < 4; ++j) out[j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + p[3] * m[12 + j];
  return out;
}

Place middle(const Figure& f) {
  Place p = {0, 0, 0, 0};
  for (int i = 0; i < f.count; ++i)
    for (size_t j = 0; j < 4; ++j) p[j] += double(f.corners[i].at[j]) / f.count;
  return p;
}

// about how far apart on the screen, whose half is 1
double apart(const Place& a, const Place& b) {
  return (std::fabs(a[0] - b[0]) + std::fabs(a[1] - b[1]) + std::fabs(a[3] - b[3])) / std::max({std::fabs(a[3]), std::fabs(b[3]), 1.0});
}

double half_of(std::vector<double>& v) {
  std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end());
  return v[v.size() / 2];
}

// Finds what each figure was in the picture before. The game says nothing of it: the same points of a model are the same
// figure, and among copies of a model, the one that is where the camera's move takes it
void pair_up() {
  const auto &was = earlier->figures, &is = scene_shown.figures;
  paired = camera_known = false;
  partner.assign(is.size(), -1);
  if (was.empty() || is.empty()) return;
  static std::vector<std::pair<uint64_t, int>> models, models_now;
  const auto list = [](const std::vector<Figure>& from, auto& to) {
    to.clear();
    for (size_t i = 0; i < from.size(); ++i) to.emplace_back(from[i].model, int(i));
    std::sort(to.begin(), to.end());
  };
  list(was, models), list(is, models_now);
  static std::vector<Place> places_was, places;
  places_was.clear(), places.clear();
  for (const Figure& f : was) places_was.push_back(middle(f));
  for (const Figure& f : is) places.push_back(middle(f));

  // the camera's move: the one most of what is there once agrees with
  static std::vector<std::pair<int, int>> sure;
  sure.clear();
  for (size_t i = 0, j = 0; i < models_now.size();) {
    const uint64_t model = models_now[i].first;
    size_t i2 = i, j2;
    while (i2 < models_now.size() && models_now[i2].first == model) ++i2;
    while (j < models.size() && models[j].first < model) ++j;
    for (j2 = j; j2 < models.size() && models[j2].first == model;) ++j2;
    if (i2 - i == 1 && j2 - j == 1 && is[size_t(models_now[i].second)].deep && was[size_t(models[j].second)].deep) sure.emplace_back(models[j].second, models_now[i].second);
    i = i2, j = j2;
  }
  std::sort(sure.begin(), sure.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
  if (sure.size() >= 8) {
    std::vector<double> off;
    double best = 1e9;
    for (size_t k = 0; k < 12; ++k) {
      const auto [from, to] = sure[k * (sure.size() - 1) / 11];
      Wide m;
      if (!way(earlier->matrices[size_t(was[size_t(from)].matrix)], scene_shown.matrices[size_t(is[size_t(to)].matrix)], m)) continue;
      off.clear();
      for (size_t n = 0, step = std::max<size_t>(1, sure.size() / 64); n < sure.size(); n += step)
        off.push_back(apart(moved(places_was[size_t(sure[n].first)], m), places[size_t(sure[n].second)]));
      if (const double d = half_of(off); d < best) {
        Wide back;
        if (!way(scene_shown.matrices[size_t(is[size_t(to)].matrix)], earlier->matrices[size_t(was[size_t(from)].matrix)], back)) continue;
        best = d, camera = m, camera_back = back;
      }
    }
    camera_known = best < 0.02;
  }
  if (camera_known)
    for (size_t i = 0; i < was.size(); ++i)
      if (was[i].deep) places_was[i] = moved(places_was[i], camera);

  static std::vector<char> taken;
  taken.assign(was.size(), 0);
  const auto take = [&](size_t i, int j) { partner[i] = j, taken[size_t(j)] = 1; };
  for (size_t i = 0; i < is.size(); ++i) {
    // the next one of the same object
    if (i && partner[i - 1] >= 0 && is[i].matrix == is[i - 1].matrix)
      if (const size_t j = size_t(partner[i - 1]) + 1; j < was.size() && !taken[j] && was[j].model == is[i].model && was[j].matrix == was[j - 1].matrix) {
        take(i, int(j));
        continue;
      }
    double nearest = 0.5;
    int best = -1, seen = 0;
    for (auto it = std::lower_bound(models.begin(), models.end(), std::pair<uint64_t, int>(is[i].model, -1)); it != models.end() && it->first == is[i].model && seen < 256; ++it)
      if (const size_t j = size_t(it->second); !taken[j] && ++seen)
        if (const double d = apart(places_was[j], places[i]); d < nearest) nearest = d, best = int(j);
    if (best >= 0) take(i, best);
  }
  // points the game made anew: the one after its neighbor's, if it looks the same and is about there, or went where its
  // neighbor did; or the only one that looks so, now and before
  const auto looks = [](const Figure& f) { return ((uint64_t(f.texture) << 32 | f.palette) ^ uint64_t(f.count) << 61) + f.deep; };
  static std::vector<std::pair<uint64_t, int>> left, left_now;
  left.clear(), left_now.clear();
  for (size_t j = 0; j < was.size(); ++j) left.emplace_back(looks(was[j]), int(j));
  for (size_t i = 0; i < is.size(); ++i) left_now.emplace_back(looks(is[i]), int(i));
  std::sort(left.begin(), left.end()), std::sort(left_now.begin(), left_now.end());
  const auto only = [](const std::vector<std::pair<uint64_t, int>>& in, uint64_t look) {
    const auto it = std::lower_bound(in.begin(), in.end(), std::pair<uint64_t, int>(look, -1));
    return it != in.end() && it->first == look && (it + 1 == in.end() || it[1].first != look) ? it->second : -1;
  };
  for (size_t i = 0; i < is.size(); ++i) {
    if (partner[i] >= 0) continue;
    const uint64_t look = looks(is[i]);
    const size_t j = i ? size_t(partner[i - 1] + 1) : 0;
    if ((!i || j) && j < was.size() && !taken[j] && looks(was[j]) == look) {
      Place there = places_was[j];
      if (i) {
        const Place &a = places_was[j - 1], &b = places[i - 1];
        if (a[3] >= 1 && b[3] >= 1)
          for (size_t k = 0; k < 2; ++k) there[k] += (b[k] / b[3] - a[k] / a[3]) * there[3];
      }
      if (apart(places_was[j], places[i]) < 0.15 || (apart(there, places[i]) < 0.15 && apart(places_was[j], places[i]) < 0.6)) {
        take(i, int(j));
        continue;
      }
    }
    if (is[i].texture >> 26 & 7 && only(left_now, look) >= 0)
      if (const int one = only(left, look); one >= 0 && !taken[size_t(one)] && apart(places_was[size_t(one)], places[i]) < 0.6) take(i, one);
  }

  // another place, or another camera: nothing goes from one to the other
  size_t deep = 0, known = 0;
  std::vector<double> far;
  for (size_t i = 0; i < is.size(); ++i)
    if (is[i].deep) {
      ++deep;
      if (partner[i] >= 0) ++known, far.push_back(apart(middle(was[size_t(partner[i])]), places[i]));
    }
  // a flat game's ground is of the 2D part, which only moves with the game: its figures would slide on it
  paired = deep * 4 >= is.size() && known * 3 >= deep && !far.empty() && half_of(far) < 0.6;
}

// A figure, or its pieces when it bends, if any of it is seen
bool count_seen(const Figure& f, const Bow* bow, std::vector<Polygon>& out) {
  if (bow) return add_pieces(f, *bow, out);
  if (!fit(f, out.emplace_back())) return out.pop_back(), false;
  return true;
}

// How a figure of the scene shown bends part of the way from what it was
const Bow* bow_between(size_t i, double k) {
  if (i >= scene_shown.bow.size()) return nullptr;
  const int now = scene_shown.bow[i], was = partner[i] >= 0 && size_t(partner[i]) < earlier->bow.size() ? earlier->bow[size_t(partner[i])] : -1;
  if (now < 0 && was < 0) return nullptr;
  if (partner[i] < 0) return &scene_shown.bows[size_t(now)];
  static Bow out;
  static const Bow straight{};
  const Bow &from = was < 0 ? straight : earlier->bows[size_t(was)], &to = now < 0 ? straight : scene_shown.bows[size_t(now)];
  const auto mix = [k](const Three& a, const Three& b) {
    Three m;
    for (size_t j = 0; j < 3; ++j) m[j] = a[j] + (b[j] - a[j]) * float(k);
    return m;
  };
  for (int n = 0; n < 2; ++n) {
    for (int s = 0; s < 3; ++s)
      for (int e = 0; e < 2; ++e) out.parts[n].sides[s][e] = mix(from.parts[n].sides[s][e], to.parts[n].sides[s][e]);
    out.parts[n].middle = mix(from.parts[n].middle, to.parts[n].middle);
  }
  return &out;
}

// The polygons as they are at `k`, from 0 (the picture before) to 1 (this one)
void part_way(double k, std::vector<Polygon>& out) {
  out.clear();
  int vertices = 0, shown_ones = 0;
  for (size_t i = 0; i < scene_shown.figures.size() && shown_ones < 2048 && vertices < 6144; ++i) {
    Figure f = scene_shown.figures[i];
    const auto toward = [k](double from, int32_t to) { return int32_t(std::lround(from + (to - from) * k)); };
    if (partner[i] >= 0) {
      const Figure& was = earlier->figures[size_t(partner[i])];
      // a texture that starts over does not run back
      bool slides = true;
      for (int c = 0; c < f.count; ++c)
        slides &= std::abs(f.corners[c].s - was.corners[c].s) <= 32 << (f.texture >> 20 & 7) && std::abs(f.corners[c].t - was.corners[c].t) <= 32 << (f.texture >> 23 & 7);
      for (int c = 0; c < f.count; ++c) {
        Vertex& v = f.corners[c];
        const Vertex& from = was.corners[c];
        for (int j = 0; j < 4; ++j) v.at[j] = toward(from.at[j], v.at[j]);
        for (int j = 0; j < 3; ++j) v.color[j] = toward(from.color[j], v.color[j]);
        if (slides) v.s = toward(from.s, v.s), v.t = toward(from.t, v.t);
      }
    } else if (camera_known && f.deep) {  // just come into sight: it was there, and stood still
      for (int c = 0; c < f.count; ++c) {
        Vertex& v = f.corners[c];
        const Place from = moved({double(v.at[0]), double(v.at[1]), double(v.at[2]), double(v.at[3])}, camera_back);
        for (size_t j = 0; j < 4; ++j) v.at[j] = toward(from[j], v.at[j]);
      }
    }
    if (!count_seen(f, bow_between(i, k), out)) continue;
    ++shown_ones, vertices += f.count;
  }
  in_order(out);
}

// The scene shown with its models rounder, in place of its polygons
void round_shown() {
  find_bows(scene_shown);
  if (scene_shown.bows.empty()) return;
  shown.clear();
  for (size_t i = 0; i < scene_shown.figures.size(); ++i) {
    const int n = scene_shown.bow[i];
    count_seen(scene_shown.figures[i], n < 0 ? nullptr : &scene_shown.bows[size_t(n)], shown);
  }
}

}  // namespace

void solid_reset() {
  mode = stack_at = projection_stack_at = 0, stack_error = box_seen = false;
  projection = position = direction = texturing = projection_kept = texturing_kept = kSame;
  for (auto* s : {position_stack, direction_stack}) std::fill(s, s + 32, kSame);
  clip_old = true;
  attributes = attributes_next = texture = palette = 0, figure = corners = 0;
  std::memset(color_now, 0, sizeof color_now), std::memset(last, 0, sizeof last), std::memset(light_direction, 0, sizeof light_direction);
  std::memset(light_half, 0, sizeof light_half), std::memset(light_color, 0, sizeof light_color);
  std::memset(diffuse, 0, 3), std::memset(ambient, 0, 3), std::memset(specular, 0, 3), std::memset(emission, 0, 3);
  std::memset(view, 0, sizeof view), view[2] = 255, view[3] = 191;
  std::memset(test_position, 0, sizeof test_position), std::memset(test_direction, 0, sizeof test_direction);
  made.clear(), shown.clear(), textures.clear(), vertices_made = 0;
  for (Scene* s : {&scene_made, &scene_shown, &scene_before, &scene_older}) s->clear(), s->screen = -1, s->from = 0;
  fresh = turns = paired = false, gpu_planned = nullptr, solid_drawn = 0, matrix_kept = -1, still = 0, since_swap = 0, swap_every = 1;
  swap_asked = false, shown_changed = true, swap_with = 0, packed = 0, parameters_got = 0, single = -1;
  tex_s = tex_t = raw_s = raw_t = 0;
  solid.fill(0);
}

void solid_command(uint32_t at, uint32_t value) {
  if (at >= 0x440) {
    const int command = int(at - 0x400) / 4;
    const int n = parameters_of(command);
    if (n < 0) return;
    if (single != command) single = command, parameters_got = 0;
    if (n > 0) parameters[parameters_got++] = value;
    if (parameters_got >= n) run(command, parameters), parameters_got = 0, single = -1;
    return;
  }
  if (packed) parameters[parameters_got++] = value;
  else packed = value, parameters_got = 0;
  while (packed) {
    const int n = parameters_of(packed & 255);
    if (n > parameters_got) return;
    if (n >= 0) run(packed & 255, parameters);
    packed >>= 8, parameters_got = 0;
    // the next one waits for its own
    if (packed && parameters_of(packed & 255) > 0) return;
  }
}

uint32_t solid_status() {
  return uint32_t(box_seen) << 1 | uint32_t(stack_at & 31) << 8 | uint32_t(projection_stack_at) << 13 | uint32_t(stack_error) << 15 | 0x06000000;
}
void solid_clear_error() { stack_error = false, projection_stack_at = 0; }

uint32_t solid_read(uint32_t at) {
  if (at == 0x604) return uint32_t(made.size()) | uint32_t(vertices_made) << 16;
  if (at >= 0x620 && at < 0x630) return uint32_t(test_position[(at - 0x620) / 4]);
  if (at >= 0x630 && at < 0x638) {
    const uint32_t n = (at - 0x630) / 2;
    return uint16_t(test_direction[n]) | (n < 2 ? uint32_t(uint16_t(test_direction[n + 1])) << 16 : 0);
  }
  if (at >= 0x640 && at < 0x680) return uint32_t(clip_matrix()[(at - 0x640) / 4]);
  if (at >= 0x680 && at < 0x6A4) {
    const uint32_t n = (at - 0x680) / 4;
    return uint32_t(direction[n / 3 * 4 + n % 3]);
  }
  return 0;
}

// the screens begin to go blank: what was sent becomes what is shown
void solid_swap() {
  ++since_swap;
  if (!swap_asked) return;
  const bool rounds = round_models && scene_made.turned.size() == scene_made.figures.size();
  if (pictures_each || round_models || !scene_shown.figures.empty()) {
    std::swap(scene_older, scene_before), std::swap(scene_before, scene_shown), std::swap(scene_shown, scene_made), scene_made.clear(), matrix_kept = -1;
    swap_every = since_swap, fresh = true;
  }
  since_swap = 0;
  swap_asked = false, shown_changed = true;
  shown.swap(made);
  made.clear(), vertices_made = 0;
  if (rounds) round_shown();
  in_order(shown);
}

namespace {
// from the third and the fourth of the textures' banks
std::shared_ptr<const Behind> picture_behind() {
  const auto out = std::make_shared<Behind>();
  const uint32_t moved = io[0][0x356 / 2];
  const auto half = [](int slot, uint32_t at) {
    uint16_t v = 0;
    if (const int32_t base = views.textures[size_t(slot)]; base >= 0) std::memcpy(&v, memory + base + at * 2, 2);
    return v;
  };
  for (uint32_t y = 0; y < 192; ++y)
    for (uint32_t x = 0; x < 256; ++x) {
      const uint32_t at = ((y + (moved >> 8)) & 255) * 256 + ((x + moved) & 255), far = half(3, at);
      const uint16_t color = half(2, at);
      out->colors[y * 256 + x] = wider(color, color >> 15 ? 31 : 0) | (far >> 15) << 31;
      out->depths[y * 256 + x] = float((far & 0x7FFF) * 0x200 + ((far & 0x7FFF) == 0x7FFF ? 0x1FF : 0));
    }
  return out;
}

// The 3D part made of `shown`, into `out`. `kept`: into `solid` as well
void draw_all(const std::vector<Polygon>& shown, std::vector<uint32_t>& finer, bool better, bool kept) {
  const uint32_t control = io[0][0x60 / 2];
  if (textures.size() > 2048) textures.clear();  // (of places left long ago)
  const uint32_t clear = io[0][0x350 / 2] | uint32_t(io[0][0x352 / 2]) << 16, far = io[0][0x354 / 2] & 0x7FFF;
  Dot empty;
  empty.color = wider(uint16_t(clear), clear >> 16 & 31), empty.depth = float(far * 0x200 + (far == 0x7FFF ? 0x1FF : 0));
  empty.solid_id = clear >> 24 & 63, empty.clear_id = 255, empty.fog = clear & 0x8000, empty.stencil = false;
  const auto behind = control & 0x4000 ? picture_behind() : nullptr;
  const int fine = fineness, line = (256 + 2 * side) * fine;
  dots.resize(size_t(line * 192 * fine));
  if (better) finer.resize(dots.size());
  std::vector<const Pixels*> its;  // before the threads: this fills the table
  its.reserve(shown.size());
  for (const Polygon& p : shown) its.push_back(control & 1 && p.texture >> 26 & 7 ? texture_of(p.texture, p.palette).pixels.get() : nullptr);
  constexpr int kBand = 12;
  const auto bands = [&](const std::function<void(int)>& work) {
    if (shown.empty()) for (int i = 0; i < 192 / kBand; ++i) work(i);
    else hands.share(192 / kBand, work);
  };
  bands([&](int band) {
    const int from = band * kBand * fine, to = from + kBand * fine;
    std::fill(dots.begin() + from * line, dots.begin() + to * line, empty);
    if (behind)
      for (int n = from * line; n < to * line; ++n) {
        const size_t at = size_t(n / line / fine * 256 + std::clamp(n % line / fine - side, 0, 255));
        Dot& d = dots[size_t(n)];
        d.color = behind->colors[at] & 0x7FFFFFFF, d.fog = behind->colors[at] >> 31, d.depth = behind->depths[at];
      }
    for (size_t n = 0; n < shown.size(); ++n) draw(shown[n], its[n], control, swap_with & 2, from, to);
  });

  const auto far_from = [&](const Dot& d) { return std::min(0x7FFF, int(d.depth / 0x200)); };
  const uint32_t fog_color = wider(io[0][0x358 / 2], io[0][0x35A / 2] & 31);
  const uint8_t* fog_table = reinterpret_cast<const uint8_t*>(io[0] + 0x360 / 2);
  uint32_t* const out = better ? finer.data() : solid.data();
  bands([&](int band) {
  const size_t wide = size_t(line), thick_line = size_t(fine), high = 192 * thick_line;
  for (size_t n = size_t(band * kBand * fine) * wide, end = n + size_t(kBand * fine) * wide; n < end; ++n) {
    const Dot& d = dots[n];
    uint32_t color = d.color;
    if (control & 0x20 && d.clear_id == 255 && color >> 24 == 31) {
      const size_t x = n % wide, y = n / wide;
      const auto beyond = [&](bool there, size_t m) {
        const Dot& o = there ? dots[m] : empty;
        return o.solid_id != d.solid_id && d.depth < o.depth;
      };
      if (beyond(x >= thick_line, n - thick_line) || beyond(x + thick_line < wide, n + thick_line) || beyond(y >= thick_line, n - thick_line * wide) || beyond(y + thick_line < high, n + thick_line * wide))
        color = wider(io[0][(0x330 + d.solid_id / 8 * 2) / 2], color >> 24);
    }
    if (control & 0x80 && d.fog) {
      const int step = 0x400 >> (control >> 8 & 15), from = far_from(d) - (io[0][0x35C / 2] & 0x7FFF);
      const int at = from <= 0 || !step ? (from <= 0 ? 0 : 31) : std::min(31, from / step);
      int thick = fog_table[at] & 127;
      if (thick == 127) thick = 128;
      uint32_t mixed = 0;
      for (int i = 0; i < 32; i += 8) {
        const uint32_t was = color >> i & 63;
        mixed |= (control & 0x40 && i < 24 ? was : ((fog_color >> i & 63) * uint32_t(thick) + was * uint32_t(128 - thick)) / 128) << i;
      }
      color = mixed;
    }
    out[n] = (color >> 1 & 31) | (color >> 9 & 31) << 5 | (color >> 17 & 31) << 10 | (color >> 24 & 31) << 16;
  }
  if (!better || !kept) return;
  // the console's own picture of it, which a game may keep: each point the middle of its finer ones
  for (int y = band * kBand; y < (band + 1) * kBand; ++y)
    for (int x = 0; x < 256; ++x) {
      uint32_t sum[3] = {0, 0, 0}, all = 0;
      for (int i = 0; i < fine; ++i)
        for (int j = 0; j < fine; ++j) {
          const uint32_t v = out[size_t((y * fine + i) * line + (side + x) * fine + j)], a = v >> 16;
          for (int c = 0; c < 3; ++c) sum[c] += (v >> (5 * c) & 31) * a;
          all += a;
        }
      const uint32_t dots_in = uint32_t(fine * fine);
      uint32_t v = all ? std::max(1u, (all + dots_in / 2) / dots_in) << 16 : 0;
      for (int c = 0; c < 3 && all; ++c) v |= (sum[c] + all / 2) / all << (5 * c);
      solid[size_t(y * 256 + x)] = v;
    }
  });
}
}  // namespace

namespace {
// How much of the places beyond the screen's sides the polygons cover, from 0 to 1
float beyond_covered(const std::vector<Polygon>& list) {
  constexpr int kAcross = 4, kDown = 16;
  std::array<bool, 2 * kAcross * kDown> covered{};
  for (const Polygon& p : list) {
    int least = INT32_MAX, most = INT32_MIN;
    for (int i = 0; i < p.count; ++i) least = std::min(least, p.corners[i].x), most = std::max(most, p.corners[i].x);
    if (least >= 0 && most <= 256 * 256) continue;
    for (int n = 0; n < int(covered.size()); ++n) {
      const int row = n / (2 * kAcross), column = n % (2 * kAcross), off = (column / 2 * 2 + 1) * side * 128 / kAcross;
      const float x = float(column & 1 ? 256 * 256 + off : -off), y = float((row * 2 + 1) * 192 * 128 / kDown);
      bool left = false, right = false;
      for (int i = 0; i < p.count; ++i) {
        const Corner &a = p.corners[i], &b = p.corners[(i + 1) % p.count];
        const float turn = float(b.x - a.x) * (y - float(a.y)) - float(b.y - a.y) * (x - float(a.x));
        left |= turn > 0, right |= turn < 0;
      }
      covered[size_t(n)] |= left != right;
    }
  }
  return float(std::count(covered.begin(), covered.end(), true)) / float(covered.size());
}

// The polygons as the graphics chip takes them. They come in the order the game's are drawn: the solid ones may change
// places, so that those of one texture go together
std::shared_ptr<GpuPicture> hand_over(const std::vector<Polygon>& list) {
  const auto out = std::make_shared<GpuPicture>();
  GpuPicture& g = *out;
  const auto wide_one = [](uint32_t at) { return io[0][at / 2] | uint32_t(io[0][at / 2 + 1]) << 16; };
  g.scale = gpu_scale, g.side = side, g.smooth = smooth_textures, g.calm = clean_far, g.edges = smooth_edges;
  g.control = io[0][0x60 / 2], g.clear = wide_one(0x350), g.by_w = swap_with & 2;
  const uint32_t far = io[0][0x354 / 2] & 0x7FFF;
  g.far = far * 0x200 + (far == 0x7FFF ? 0x1FF : 0);
  g.least = g.control & 4 ? io[0][0x340 / 2] & 31 : 0;
  g.fog_color = wider(io[0][0x358 / 2], io[0][0x35A / 2] & 31), g.fog_from = io[0][0x35C / 2] & 0x7FFF;
  for (size_t i = 0; i < 32; ++i) g.toon[i] = wider(io[0][0x380 / 2 + i], 31);
  for (size_t i = 0; i < 8; ++i) g.outline[i] = wider(io[0][0x330 / 2 + i], 31);
  std::memcpy(g.fog.data(), io[0] + 0x360 / 2, 32);
  if (g.control & 0x4000) g.behind = picture_behind();
  if (textures.size() > 2048) textures.clear();

  struct One { uint64_t key; uint32_t polygon; Batch batch; };
  std::vector<One> solid, holes, through;
  std::unordered_map<const Pixels*, int> numbers;
  g.points.reserve(list.size() * 5);
  std::vector<uint32_t> first;
  const Pixels* t = nullptr;  // of the last, as most have the same as the one before
  int number = -1;
  uint32_t its_texture = 0, its_palette = 0;
  for (const Polygon& p : list) {
    const uint32_t n = uint32_t(first.size());
    first.push_back(uint32_t(g.points.size()));
    Batch b{};
    if (!(g.control & 1 && p.texture >> 26 & 7)) t = nullptr, number = -1;
    else if (!t || p.texture != its_texture || p.palette != its_palette) {
      const auto& its = texture_of(p.texture, p.palette).pixels;
      t = its.get(), its_texture = p.texture, its_palette = p.palette;
      const auto [it, added] = numbers.try_emplace(t, int(g.textures.size()));
      if (added) g.textures.push_back(its);
      number = it->second;
    }
    b.texture = number;
    const uint32_t opacity = p.attributes >> 16 & 31, kind = p.attributes >> 4 & 3, format = p.texture >> 26 & 7;
    b.wrap = p.texture >> 16 & 15, b.id = p.attributes >> 24 & 63, b.same_depth = p.attributes & 0x4000, b.keeps_depth = true;
    const uint64_t key = uint64_t(b.texture + 1) << 8 | uint64_t(b.wrap) << 1 | b.same_depth;
    if (kind == 3) b.way = b.id ? Way::Shadow : Way::Mask, b.keeps_depth = false, through.push_back({0, n, b});
    else if (!opacity) b.way = Way::Lines, solid.push_back({key | 1ull << 62, n, b});
    else if (!p.see_through) {
      const bool whole = !t || t->whole;
      b.way = whole ? Way::Whole : Way::Holes, solid.push_back({key | uint64_t(!whole) << 60 | uint64_t(b.same_depth) << 61, n, b});
    } else {
      const bool opaque = opacity == 31, all = opaque && t && t->whole;
      if (opaque) b.way = Way::Holes, holes.push_back({key, n, b});
      b.way = Way::Through, b.keeps_depth = p.attributes & 0x800, through.push_back({uint64_t(opaque) | uint64_t(all) << 1, n, b});
    }

    float least_s = -1e6f, most_s = 1e6f, least_t = -1e6f, most_t = 1e6f, by_s = 1, by_t = 1;
    if (t) {
      by_s = 1 / float(16 * t->wide), by_t = 1 / float(16 * t->tall);
      if (smooth_textures)
        if (const Smooth room(p); room.s0 != INT32_MIN)
          least_s = (float(room.s0) + .5f) / float(t->wide), most_s = (float(room.s1) + .5f) / float(t->wide), least_t = (float(room.t0) + .5f) / float(t->tall), most_t = (float(room.t1) + .5f) / float(t->tall);
    }
    for (int i = 0; i < p.count; ++i) {
      const Corner& c = p.corners[i];
      const float w = 1 / c.w, in_clip = w / 4096;
      const float z = std::max(c.z - (b.same_depth ? 512.f : 0.f), 0.f);
      GpuPoint v;
      v.x = (float(c.x + side * 256) / float((256 + 2 * side) * 128) - 1) * in_clip, v.y = (float(c.y) / (192 * 128) - 1) * in_clip, v.z = (z * 2 / 16777215 - 1) * in_clip, v.w = in_clip;
      v.s = c.s * w * by_s, v.t = c.t * w * by_t;
      v.least_s = least_s, v.least_t = least_t, v.most_s = most_s, v.most_t = most_t;
      for (int k = 0; k < 3; ++k) v.color[k] = uint8_t(std::clamp(c.color[k] * w * 255 / 63 + .5f, 0.f, 255.f));
      v.color[3] = uint8_t((opacity ? opacity : 31) * 255 / 31);
      v.kind = uint8_t(kind), v.id = b.id, v.fog = p.attributes & 0x8000 ? 1 : 0, v.bits = uint8_t((t ? 1 : 0) | (format == 1 || format == 6 ? 2 : 0));
      g.points.push_back(v);
    }
  }
  first.push_back(uint32_t(g.points.size()));

  const auto alike = [](const Batch& a, const Batch& b) {
    return a.texture == b.texture && a.wrap == b.wrap && a.way == b.way && a.same_depth == b.same_depth && a.keeps_depth == b.keeps_depth && (a.way < Way::Through || a.id == b.id);
  };
  // what is not see-through of these must also cover those that came before
  std::vector<One> in_order;
  for (size_t i = 0, end; i < through.size(); i = end) {
    for (end = i + 1; end < through.size() && through[end].key == through[i].key && alike(through[end].batch, through[i].batch);) ++end;
    if (through[i].key & 1 && i)
      for (size_t n = i; n < end; ++n) {
        in_order.push_back(through[n]);
        Batch& b = in_order.back().batch;
        b.way = Way::Again, b.same_depth = b.keeps_depth = true;
      }
    if (!(through[i].key & 2)) in_order.insert(in_order.end(), through.begin() + std::ptrdiff_t(i), through.begin() + std::ptrdiff_t(end));
  }
  through = std::move(in_order);
  for (auto* part : {&solid, &holes, &through}) {
    if (part != &through) std::stable_sort(part->begin(), part->end(), [](const One& a, const One& b) { return a.key < b.key; });
    for (const One& o : *part) {
      if (g.batches.empty() || !alike(g.batches.back(), o.batch)) g.batches.push_back(o.batch), g.batches.back().first = uint32_t(g.order.size()), g.batches.back().count = 0;
      const uint32_t from = first[o.polygon], n = first[o.polygon + 1] - from, was = uint32_t(g.order.size());
      if (o.batch.way == Way::Lines)
        for (uint32_t i = 0; i < n; ++i) g.order.push_back(from + i), g.order.push_back(from + (i + 1) % n);
      else
        for (uint32_t i = 2; i < n; ++i) g.order.push_back(from), g.order.push_back(from + i - 1), g.order.push_back(from + i);
      g.batches.back().count += uint32_t(g.order.size()) - was;
    }
  }
  return out;
}
}  // namespace

void solid_draw() {
  for (auto& p : gpu_pictures) p = nullptr;
  const int n = std::clamp(pictures_each, 1, kMostPictures);
  solid_views = 1, solid_view[0] = &solid_fine;
  if (io[0][0x66 / 2] & 0x8000) still = 30;  // a game that keeps its 3D shows it on both screens by turns, or stops it
  else if (still) --still;
  ++solid_drawn;
  if (fresh) {
    fresh = false, gpu_planned = nullptr;
    scene_shown.screen = power >> 15 & 1, scene_shown.from = solid_drawn;
    const int64_t all = solid_drawn - scene_older.from, half = solid_drawn - scene_before.from;
    turns = to_gpu && still && scene_older.screen == scene_shown.screen && scene_before.screen != scene_shown.screen && all == 2 * half && all <= 4 &&
            solid_drawn - copied_at[size_t(scene_shown.screen)] <= 8;
    earlier = turns ? &scene_older : &scene_before;
    period = turns ? int(all) : swap_every;
    if (pictures_each) pair_up();
    else paired = false;
    if (turns && pictures_each && paired) {
      // all of them now: half of them are shown as a copy, when the game may have changed the textures
      const auto all_of_it = std::make_shared<Planned>();
      const int of = period * n;
      static std::vector<Polygon> list;
      for (int i = 1; i < of; ++i) part_way(double(i) / of, list), all_of_it->pictures.push_back(hand_over(list));
      all_of_it->pictures.push_back(hand_over(shown)), all_of_it->from = solid_drawn, all_of_it->each = n;
      gpu_planned = all_of_it;
    }
  }
  if (gpu_planned && (!to_gpu || gpu_planned->each != pictures_each)) gpu_planned = nullptr;
  if (gpu_planned) {
    if (still) draw_all(shown, solid_fine, side, true);
    solid_views = n;
    for (int i = 0; i < n; ++i) gpu_pictures[size_t(i)] = gpu_planned->at(solid_drawn, i), solid_view[size_t(i)] = &solid_fine;
    gpu_beyond = side ? beyond_covered(shown) : 0;
    return;
  }
  bool real = !pictures_each || still || !paired || swap_every > 4;
  if (!real) {
    solid_views = n;
    int moved = 0;
    static std::vector<Polygon> list;
    for (int i = 0; i < n; ++i) {
      const int at = since_swap * n + i + 1, of = swap_every * n;
      if (at >= of) {
        solid_view[size_t(i)] = &solid_fine, real = true;
        continue;
      }
      part_way(double(at) / of, list);
      if (to_gpu) {
        gpu_pictures[size_t(i)] = hand_over(list), ++moved;
        continue;
      }
      draw_all(list, solid_between[size_t(moved)], true, false);
      solid_view[size_t(i)] = &solid_between[size_t(moved++)];
    }
    if (!moved) solid_views = 1;
  }
  if (!to_gpu) {
    if (real) draw_all(shown, solid_fine, fineness > 1 || side || pictures_each, true);
    return;
  }
  if (still) draw_all(shown, solid_fine, side, true);  // the game may read it back
  std::shared_ptr<GpuPicture> last;
  for (int i = 0; i < solid_views; ++i)
    if (auto& p = gpu_pictures[size_t(i)]; !p) p = last = last ? last : hand_over(shown);
  gpu_beyond = side ? beyond_covered(shown) : 0;
}

}  // namespace ds
