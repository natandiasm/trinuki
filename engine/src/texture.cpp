#include "picanative/texture.hpp"

#include "picanative/color.hpp"

#include <algorithm>
#include <cstddef>
#include <algorithm>
#include <cstring>

namespace picanative::texture {
namespace {

constexpr uint8_t e4(uint32_t v) { return static_cast<uint8_t>(v << 4 | v); }
constexpr uint8_t e5(uint32_t v) { return static_cast<uint8_t>(v << 3 | v >> 2); }
constexpr uint8_t e6(uint32_t v) { return static_cast<uint8_t>(v << 2 | v >> 4); }

void texel(uint32_t format, const uint8_t* b, uint8_t* o) {
  const uint32_t v = b[0] | (format >= 2 && format <= 6 ? b[1] << 8 : 0);
  switch (format) {
  case 0: o[0] = b[3], o[1] = b[2], o[2] = b[1], o[3] = b[0]; break;
  case 1: o[0] = b[2], o[1] = b[1], o[2] = b[0], o[3] = 0xFF; break;
  case 2: o[0] = e5(v >> 11 & 0x1F), o[1] = e5(v >> 6 & 0x1F), o[2] = e5(v >> 1 & 0x1F), o[3] = v & 1 ? 0xFF : 0; break;
  case 3: o[0] = e5(v >> 11 & 0x1F), o[1] = e6(v >> 5 & 0x3F), o[2] = e5(v & 0x1F), o[3] = 0xFF; break;
  case 4: o[0] = e4(v >> 12 & 0xF), o[1] = e4(v >> 8 & 0xF), o[2] = e4(v >> 4 & 0xF), o[3] = e4(v & 0xF); break;
  case 5: o[0] = o[1] = o[2] = b[1], o[3] = b[0]; break;
  case 6: o[0] = b[1], o[1] = b[0], o[2] = 0, o[3] = 0xFF; break; // HILO8: two channels, red and green
  case 7: o[0] = o[1] = o[2] = b[0], o[3] = 0xFF; break;
  case 8: o[0] = o[1] = o[2] = 0, o[3] = b[0]; break;
  case 9: o[0] = o[1] = o[2] = e4(b[0] >> 4), o[3] = e4(b[0] & 0xF); break;
  default: o[0] = o[1] = o[2] = o[3] = 0; break;
  }
}

constexpr int kEtcModifiers[8][4] = {{2, 8, -2, -8},     {5, 17, -5, -17},   {9, 29, -9, -29},
                                     {13, 42, -13, -42}, {18, 60, -18, -60}, {24, 80, -24, -80},
                                     {33, 106, -33, -106}, {47, 183, -47, -183}};

int extend3(uint32_t v) { return v & 4 ? static_cast<int>(v) - 8 : static_cast<int>(v); }

// one 4x4 ETC1 block (8 bytes, a little-endian 64-bit word), texel (x, y)
void etc1(const uint8_t* block, uint32_t x, uint32_t y, uint8_t* o) {
  uint32_t low, high;
  std::memcpy(&low, block, 4);
  std::memcpy(&high, block + 4, 4);
  const bool flip = high & 1, diff = high & 2;
  int base[2][3];
  if (diff) {
    const int r = high >> 27 & 0x1F, g = high >> 19 & 0x1F, b = high >> 11 & 0x1F;
    const int c0[3] = {r, g, b};
    const int d[3] = {extend3(high >> 24 & 7), extend3(high >> 16 & 7), extend3(high >> 8 & 7)};
    for (int c = 0; c < 3; ++c) {
      base[0][c] = e5(static_cast<uint32_t>(c0[c]));
      base[1][c] = e5(static_cast<uint32_t>(std::clamp(c0[c] + d[c], 0, 31)));
    }
  } else {
    for (int c = 0; c < 3; ++c) {
      base[0][c] = e4(high >> (28 - c * 8) & 0xF);
      base[1][c] = e4(high >> (24 - c * 8) & 0xF);
    }
  }
  const bool first = flip ? y < 2 : x < 2;
  const int table = static_cast<int>(first ? high >> 5 & 7 : high >> 2 & 7);
  // the index planes are column-major
  const uint32_t index = x * 4 + y;
  const int delta = kEtcModifiers[table][(low >> (index + 16) & 1) << 1 | (low >> index & 1)];
  for (int c = 0; c < 3; ++c) o[c] = static_cast<uint8_t>(std::clamp(base[first ? 0 : 1][c] + delta, 0, 255));
}

} // namespace

void decode(uint32_t format, const uint8_t* data, size_t length, uint32_t width, uint32_t height,
            std::vector<uint8_t>& out) {
  out.assign(size_t{width} * height * 4, 0);
  auto in = [&](size_t offset, size_t bytes) { return offset + bytes <= length; };
  if (format == 12 || format == 13) {
    // 8x8 tiles row by row, four 4x4 blocks per tile in Z order; a block's
    // colours worked out once for its 16 texels (what etc1() does per texel)
    const uint32_t block_size = format == 13 ? 16 : 8;
    for (uint32_t by = 0; by < height; by += 4)
      for (uint32_t bx = 0; bx < width; bx += 4) {
        const uint32_t tile = by / 8 * std::max(width / 8, 1u) + bx / 8;
        const uint32_t sub = bx % 8 / 4 + 2 * (by % 8 / 4);
        const size_t offset = size_t{tile * 4 + sub} * block_size;
        if (!in(offset, block_size)) continue;
        const uint8_t* block = data + offset;
        const uint8_t* colour = block + (format == 13 ? 8 : 0);
        uint32_t low, high;
        std::memcpy(&low, colour, 4);
        std::memcpy(&high, colour + 4, 4);
        const bool flip = high & 1, diff = high & 2;
        int base[2][3];
        if (diff) {
          const int r = high >> 27 & 0x1F, g = high >> 19 & 0x1F, b = high >> 11 & 0x1F;
          const int c0[3] = {r, g, b};
          const int d[3] = {extend3(high >> 24 & 7), extend3(high >> 16 & 7), extend3(high >> 8 & 7)};
          for (int c = 0; c < 3; ++c) {
            base[0][c] = e5(static_cast<uint32_t>(c0[c]));
            base[1][c] = e5(static_cast<uint32_t>(std::clamp(c0[c] + d[c], 0, 31)));
          }
        } else {
          for (int c = 0; c < 3; ++c) {
            base[0][c] = e4(high >> (28 - c * 8) & 0xF);
            base[1][c] = e4(high >> (24 - c * 8) & 0xF);
          }
        }
        const int tables[2] = {static_cast<int>(high >> 5 & 7), static_cast<int>(high >> 2 & 7)};
        uint64_t alpha = 0;
        if (format == 13) std::memcpy(&alpha, block, 8);
        for (uint32_t yy = 0; yy < 4 && by + yy < height; ++yy)
          for (uint32_t xx = 0; xx < 4 && bx + xx < width; ++xx) {
            uint8_t* o = &out[(size_t{by + yy} * width + bx + xx) * 4];
            const int half = (flip ? yy < 2 : xx < 2) ? 0 : 1;
            const uint32_t index = xx * 4 + yy; // the index planes are column-major
            const int delta = kEtcModifiers[tables[half]][(low >> (index + 16) & 1) << 1 | (low >> index & 1)];
            for (int c = 0; c < 3; ++c) o[c] = static_cast<uint8_t>(std::clamp(base[half][c] + delta, 0, 255));
            o[3] = format == 13 ? e4(alpha >> (index * 4) & 0xF) : 0xFF;
          }
      }
    return;
  }
  const uint32_t bits = bits_per_pixel(format);
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x) {
      uint8_t* o = &out[(size_t{y} * width + x) * 4];
      if (bits >= 8) {
        const size_t offset = tiled_offset(x, y, width, bits / 8);
        if (in(offset, bits / 8)) texel(format, data + offset, o);
      } else {
        // 4-bit formats: two texels a byte, low nibble first
        const size_t bit = tiled_offset(x, y, width, 4);
        if (!in(bit / 8, 1)) continue;
        const uint8_t byte = data[bit / 8], nibble = bit % 8 ? byte >> 4 : byte & 0xF;
        if (format == 10) o[0] = o[1] = o[2] = e4(nibble), o[3] = 0xFF;
        else if (format == 11) o[3] = e4(nibble); // alpha alone reads black
      }
    }
}

bool etc2(const uint8_t* data, size_t length, uint32_t width, uint32_t height, std::vector<uint8_t>& out) {
  if (width % 8 || height % 8 || length < size_t{width} * height / 2) return false;
  out.resize(size_t{width} * height / 2);
  const uint32_t across = width / 4;
  for (uint32_t by = 0; by < height / 4; ++by)
    for (uint32_t bx = 0; bx < across; ++bx) {
      const uint8_t* from = data + (size_t{by / 2 * (width / 8) + bx / 2} * 4 + bx % 2 + by % 2 * 2) * 8;
      uint8_t* to = &out[(size_t{by} * across + bx) * 8];
      for (int i = 0; i < 8; ++i) to[i] = from[7 - i];
      if (to[3] & 2) // the second color is the first and a difference: out of range, ETC2 has other kinds of block there
        for (int c = 0; c < 3; ++c)
          if (const int sum = (to[c] >> 3) + extend3(to[c] & 7u); sum < 0 || sum > 31) return false;
    }
  return true;
}

std::vector<uint8_t> enlarge(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height, uint32_t factor) {
  // across then down, each pass from floats; the edges repeat (most textures tile: a wrap would show the other side)
  const size_t out_w = size_t{width} * factor, out_h = size_t{height} * factor;
  std::vector<float> weights(factor * 4);
  for (uint32_t k = 0; k < factor; ++k) {
    const float t = (static_cast<float>(k) + 0.5f) / static_cast<float>(factor) - 0.5f, u = t < 0 ? t + 1 : t;
    weights[k * 4] = ((-0.5f * u + 1.0f) * u - 0.5f) * u;
    weights[k * 4 + 1] = (1.5f * u - 2.5f) * u * u + 1.0f;
    weights[k * 4 + 2] = ((-1.5f * u + 2.0f) * u + 0.5f) * u;
    weights[k * 4 + 3] = (0.5f * u - 0.5f) * u * u;
  }
  auto pass = [&](const std::vector<float>& in, size_t count, size_t step, size_t lines, size_t line_step,
                  std::vector<float>& out, size_t out_step, size_t out_line) {
    for (size_t line = 0; line < lines; ++line)
      for (size_t i = 0; i < count * factor; ++i) {
        const size_t k = i % factor;
        const auto at = static_cast<std::ptrdiff_t>(i / factor) - (k * 2 + 1 < factor ? 1 : 0);
        const float* w = &weights[k * 4];
        const float* p[4];
        for (int n = 0; n < 4; ++n)
          p[n] = &in[line * line_step +
                     static_cast<size_t>(std::clamp<std::ptrdiff_t>(at + n - 1, 0, static_cast<std::ptrdiff_t>(count) - 1)) * step];
        float* o = &out[line * out_line + i * out_step];
        for (int c = 0; c < 4; ++c)
          o[c] = std::clamp(p[0][c] * w[0] + p[1][c] * w[1] + p[2][c] * w[2] + p[3][c] * w[3],
                            std::min(p[1][c], p[2][c]), std::max(p[1][c], p[2][c]));
      }
  };
  std::vector<float> in(rgba.size()), wide(out_w * height * 4), whole(out_w * out_h * 4);
  for (size_t i = 0; i < rgba.size(); i += 4) {
    in[i + 3] = rgba[i + 3];
    const float weight = std::max(in[i + 3], 0.01f) / 255.0f; // colors under a clear texel stay as they are
    for (int c = 0; c < 3; ++c) in[i + c] = rgba[i + c] * weight;
  }
  pass(in, width, 4, height, size_t{width} * 4, wide, 4, out_w * 4);
  pass(wide, height, out_w * 4, out_w, 4, whole, out_w * 4, 4);
  std::vector<uint8_t> out(whole.size());
  for (size_t i = 0; i < whole.size(); i += 4) {
    const float weight = std::max(whole[i + 3], 0.01f) / 255.0f;
    for (int c = 0; c < 3; ++c) out[i + c] = static_cast<uint8_t>(std::clamp(whole[i + c] / weight + 0.5f, 0.0f, 255.0f));
    out[i + 3] = static_cast<uint8_t>(whole[i + 3] + 0.5f);
  }
  return out;
}

} // namespace picanative::texture
