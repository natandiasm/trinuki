// The 3D part: the commands a game sends, the polygons they make, and the picture of them, once a frame.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

#include "ds.hpp"

namespace ds {

std::array<uint32_t, 256 * 192> solid;  // 5 bits a color, red lowest; the opacity (0 to 31) from bit 16

namespace {

using Matrix = std::array<int32_t, 16>;  // rows of 4, 12 bits after the point; a vector stands to the left
constexpr Matrix kSame = {4096, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 4096};

struct Vertex {
  int32_t at[4];  // in clip space
  int32_t color[3];  // 0 to 63
  int32_t s, t;   // 4 bits after the point
};
struct Corner {
  int x, y;
  float z, w;      // depth as it is compared, and 1/w
  float color[3], s, t;  // already times 1/w
};
struct Polygon {
  uint32_t attributes, texture, palette;
  int count, top, bottom;
  bool see_through;
  Corner corners[10];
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
bool strip_odd;
int view[4];
int32_t test_position[4];
int16_t test_direction[3];

std::vector<Polygon> made, shown;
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
  if (clip_old) clip = times(position, projection), clip_old = false;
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

int cut(Vertex* v, int n, int axis, int sign) {
  Vertex out[10];
  int m = 0;
  const auto inside = [&](const Vertex& a) { return int64_t(a.at[3]) - int64_t(sign) * a.at[axis]; };
  for (int i = 0; i < n; ++i) {
    const Vertex &a = v[i], &b = v[(i + 1) % n];
    const int64_t da = inside(a), db = inside(b);
    if (da >= 0 && m < 10) out[m++] = a;
    if ((da >= 0) != (db >= 0) && m < 10) {
      out[m] = between(a, b, da, db);
      out[m].at[axis] = sign * out[m].at[3];
      ++m;
    }
  }
  std::copy(out, out + m, v);
  return m;
}

void finish(const Vertex* from, int n) {
  if (made.size() >= 2048 || vertices_made + n > 6144) return;
  Vertex v[10];
  std::copy(from, from + n, v);

  // which side is seen: the sign of the area as projected
  const auto cross = [&](int a, int b, int c) {
    const double ax = v[a].at[0], ay = v[a].at[1], aw = v[a].at[3], bx = v[b].at[0], by = v[b].at[1], bw = v[b].at[3], cx = v[c].at[0], cy = v[c].at[1], cw = v[c].at[3];
    return ax * (by * cw - cy * bw) - ay * (bx * cw - cx * bw) + aw * (bx * cy - cx * by);
  };
  double side = cross(0, 1, 2);
  if (side == 0 && n == 4) side = cross(0, 2, 3);
  if (side > 0 ? !(attributes & 0x80) : side < 0 ? !(attributes & 0x40) : false) return;

  if (!(attributes & 0x1000))  // beyond the far side: whole or not at all
    for (int i = 0; i < n; ++i)
      if (v[i].at[2] > v[i].at[3]) return;
  for (int axis = 2; axis >= 0; --axis)
    for (int sign : {1, -1})
      if (n = cut(v, n, axis, sign); n < 3) return;

  Polygon p;
  p.attributes = attributes, p.texture = texture, p.palette = palette, p.count = n;
  p.top = 1000, p.bottom = -1000;
  const int format = texture >> 26 & 7, alpha = attributes >> 16 & 31;
  p.see_through = (alpha > 0 && alpha < 31) || ((format == 1 || format == 6) && (attributes >> 4 & 3) != 1);
  const int wide = (view[2] - view[0] + 1) & 511, tall = (view[3] - view[1] + 1) & 255;
  for (int i = 0; i < n; ++i) {
    const int64_t w = std::max(1, v[i].at[3]);
    Corner& c = p.corners[i];
    c.x = int((v[i].at[0] + w) * wide / (2 * w)) + view[0];
    c.y = int((w - v[i].at[1]) * tall / (2 * w)) + 191 - view[3];
    c.x = std::clamp(c.x, 0, 256), c.y = std::clamp(c.y, 0, 192);
    c.w = 1.0f / float(w);
    c.z = float((v[i].at[2] * 0x4000ll / w + 0x3FFF) * 0x200);
    for (int k = 0; k < 3; ++k) c.color[k] = float(v[i].color[k]) * c.w;
    c.s = float(v[i].s) * c.w, c.t = float(v[i].t) * c.w;
    p.top = std::min(p.top, c.y), p.bottom = std::max(p.bottom, c.y);
  }
  vertices_made += n;
  made.push_back(p);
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
  pending[corners++] = v;
  switch (figure) {
    case 0:
      if (corners == 3) finish(pending, 3), corners = 0;
      break;
    case 1:
      if (corners == 4) finish(pending, 4), corners = 0;
      break;
    case 2:
      if (corners == 3) {
        const Vertex other[3] = {pending[1], pending[0], pending[2]};
        finish(strip_odd ? other : pending, 3);
        strip_odd = !strip_odd;
        pending[0] = pending[1], pending[1] = pending[2], corners = 2;
      }
      break;
    case 3:
      if (corners == 4) {
        const Vertex other[4] = {pending[0], pending[1], pending[3], pending[2]};
        finish(other, 4);
        pending[0] = pending[2], pending[1] = pending[3], corners = 2;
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
      if (p[0] & 0x8000)
        for (int i = 0; i < 3; ++i) color_now[i] = diffuse[i];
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
  int wide = 0, tall = 0;
  std::vector<uint32_t> texels;  // 6 bits a color, the opacity (0 to 31) from bit 24
};
std::unordered_map<uint64_t, Texture> textures;
uint32_t textures_version;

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

const Texture& texture_of(uint32_t what, uint32_t colors) {
  const uint64_t key = uint64_t(colors) << 32 | (what & 0x3FF0FFFF);
  Texture& t = textures[key];
  if (t.wide) return t;
  t.wide = 8 << (what >> 20 & 7), t.tall = 8 << (what >> 23 & 7);
  t.texels.resize(size_t(t.wide) * size_t(t.tall));
  const uint32_t from = (what & 0xFFFF) * 8, format = what >> 26 & 7, first = colors * (format == 2 ? 8 : 16);
  const bool hole = what >> 29 & 1;
  for (uint32_t y = 0; y < uint32_t(t.tall); ++y)
    for (uint32_t x = 0; x < uint32_t(t.wide); ++x) {
      const uint32_t n = y * uint32_t(t.wide) + x;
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
          const uint32_t block = (y / 4) * uint32_t(t.wide / 4) + x / 4, at = from + block * 4;
          const uint32_t v = texture_byte(at + (y & 3)) >> ((x & 3) * 2) & 3;
          const uint32_t second = 0x20000 + ((at & 0x1FFFF) >> 1) + (at >= 0x40000 ? 0x10000 : 0);
          const uint32_t info = uint32_t(texture_byte(second) | texture_byte(second + 1) << 8), base = first + (info & 0x3FFF) * 4;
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
      t.texels[n] = out;
    }
  return t;
}

struct Dot {
  uint32_t color;  // 6 bits a color, the opacity from bit 24
  float depth;
  uint8_t solid_id, clear_id;  // of the polygon that is there; of the last see-through one (255: none)
  bool fog, stencil;
};
std::array<Dot, 256 * 192> dots;

int wrapped(int v, int size, bool repeats, bool flips) {
  if (!repeats) return std::clamp(v, 0, size - 1);
  if (flips && v & size) return size - 1 - (v & (size - 1));
  return v & (size - 1);
}

void draw(const Polygon& p, uint32_t control, bool by_w) {
  const uint16_t* toon = io[0] + 0x380 / 2;
  const int kind = p.attributes >> 4 & 3;
  const uint32_t opacity = p.attributes >> 16 & 31;
  const bool wire = opacity == 0;
  const uint8_t id = p.attributes >> 24 & 63;
  const bool textured = control & 1 && p.texture >> 26 & 7;
  const Texture* t = textured ? &texture_of(p.texture, p.palette) : nullptr;
  const uint32_t least = control & 4 ? io[0][0x340 / 2] & 31 : 0;

  for (int y = p.top; y < std::max(p.bottom, p.top + 1) && y < 192; ++y) {
    // where the line meets the sides
    Corner left{}, right{};
    int found = 0;
    for (int i = 0; i < p.count; ++i) {
      const Corner *a = &p.corners[i], *b = &p.corners[(i + 1) % p.count];
      if (p.top == p.bottom) {
        if (!found || a->x < left.x) left = *a;
        if (!found || a->x > right.x) right = *a;
        ++found;
        continue;
      }
      if (a->y > b->y) std::swap(a, b);
      if (y < a->y || y >= b->y) continue;
      const float k = float(y - a->y) / float(b->y - a->y);
      const auto mix = [k](float x, float z) { return x + (z - x) * k; };
      Corner c;
      c.x = a->x + (b->x - a->x) * (y - a->y) / (b->y - a->y), c.y = y;
      c.z = mix(a->z, b->z), c.w = mix(a->w, b->w), c.s = mix(a->s, b->s), c.t = mix(a->t, b->t);
      for (int n = 0; n < 3; ++n) c.color[n] = mix(a->color[n], b->color[n]);
      if (!found || c.x < left.x) left = c;
      if (!found || c.x > right.x) right = c;
      ++found;
    }
    if (!found) continue;
    const int width = std::max(1, right.x - left.x);
    const float each = 1.0f / float(width);
    for (int x = left.x; x < left.x + width && x < 256; ++x) {
      if (wire && y != p.top && y != p.bottom - 1 && x != left.x && x != left.x + width - 1) continue;
      const float k = float(x - left.x) * each;
      const float w = 1.0f / (left.w + (right.w - left.w) * k);
      const float depth = by_w ? w : left.z + (right.z - left.z) * k;
      Dot& d = dots[size_t(y * 256 + x)];
      const bool near = p.attributes & 0x4000 ? std::fabs(depth - d.depth) <= 0x200 : depth < d.depth;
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
      int32_t c[3];
      for (int n = 0; n < 3; ++n) c[n] = std::clamp(int32_t((left.color[n] + (right.color[n] - left.color[n]) * k) * w + 0.5f), 0, 63);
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
      if (t) {
        const int s = int(std::floor((left.s + (right.s - left.s) * k) * w / 16.0f + 1e-4f)), v = int(std::floor((left.t + (right.t - left.t) * k) * w / 16.0f + 1e-4f));
        const uint32_t texel = t->texels[size_t(wrapped(v, t->tall, p.texture >> 17 & 1, p.texture >> 19 & 1) * t->wide + wrapped(s, t->wide, p.texture >> 16 & 1, p.texture >> 18 & 1))];
        const uint32_t ta = texel >> 24;
        for (int n = 0; n < 3; ++n) {
          const int32_t tc = int32_t(texel >> (8 * n) & 63);
          if (kind == 1) c[n] = ta == 31 ? tc : ta == 0 ? c[n] : (tc * int32_t(ta) + c[n] * int32_t(31 - ta)) / 32;
          else c[n] = ((tc + 1) * (c[n] + 1) - 1) / 64;
        }
        if (kind != 1) alpha = ((ta + 1) * (alpha + 1) - 1) / 32;
      }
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
  if (!swap_asked) return;
  swap_asked = false, shown_changed = true;
  shown.swap(made);
  made.clear(), vertices_made = 0;
  std::stable_sort(shown.begin(), shown.end(), [](const Polygon& a, const Polygon& b) {
    if (a.see_through != b.see_through) return b.see_through;
    if (a.see_through && swap_with & 1) return false;
    return a.bottom != b.bottom ? a.bottom < b.bottom : a.top < b.top;
  });
}

void solid_draw() {
  const uint32_t control = io[0][0x60 / 2];
  if (textures_version != texture_version) textures.clear(), textures_version = texture_version;
  const uint32_t clear = io[0][0x350 / 2] | uint32_t(io[0][0x352 / 2]) << 16, far = io[0][0x354 / 2] & 0x7FFF;
  Dot empty;
  empty.color = wider(uint16_t(clear), clear >> 16 & 31), empty.depth = float(far * 0x200 + (far == 0x7FFF ? 0x1FF : 0));
  empty.solid_id = clear >> 24 & 63, empty.clear_id = 255, empty.fog = clear & 0x8000, empty.stencil = false;
  dots.fill(empty);
  if (control & 0x4000) say_once("a picture behind the 3D is not drawn yet", 0);
  for (const Polygon& p : shown) draw(p, control, swap_with & 2);

  const auto far_from = [&](const Dot& d) { return std::min(0x7FFF, int(d.depth / 0x200)); };
  const uint32_t fog_color = wider(io[0][0x358 / 2], io[0][0x35A / 2] & 31);
  const uint8_t* fog_table = reinterpret_cast<const uint8_t*>(io[0] + 0x360 / 2);
  for (size_t n = 0; n < dots.size(); ++n) {
    const Dot& d = dots[n];
    uint32_t color = d.color;
    if (control & 0x20 && d.clear_id == 255 && color >> 24 == 31) {
      const size_t x = n % 256, y = n / 256;
      const auto beyond = [&](bool there, size_t m) {
        const Dot& o = there ? dots[m] : empty;
        return o.solid_id != d.solid_id && d.depth < o.depth;
      };
      if (beyond(x > 0, n - 1) || beyond(x < 255, n + 1) || beyond(y > 0, n - 256) || beyond(y < 191, n + 256))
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
    solid[n] = (color >> 1 & 31) | (color >> 9 & 31) << 5 | (color >> 17 & 31) << 10 | (color >> 24 & 31) << 16;
  }
}

}  // namespace ds
