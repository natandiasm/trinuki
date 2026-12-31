#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>

#include "ds.hpp"

namespace ds {

std::string sha256(std::span<const uint8_t> bytes) {
  static constexpr uint32_t k[64] = {
      0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
      0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
      0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
      0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
      0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
      0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  const auto block = [&](const uint8_t* p) {
    uint32_t w[64], s[8];
    for (int i = 0; i < 16; ++i) w[i] = uint32_t(p[i * 4]) << 24 | p[i * 4 + 1] << 16 | p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; ++i)
      w[i] = w[i - 16] + w[i - 7] + (std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3)) +
             (std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10));
    std::copy(h, h + 8, s);
    // the eight take turns: none of them is moved
    for (int i = 0; i < 64; ++i) {
      const auto v = [&](int n) -> uint32_t& { return s[(n - i) & 7]; };
      const uint32_t e = v(4), x = v(0);
      v(7) += (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) + ((e & v(5)) ^ (~e & v(6))) + k[i] + w[i];
      v(3) += v(7);
      v(7) += (std::rotr(x, 2) ^ std::rotr(x, 13) ^ std::rotr(x, 22)) + ((x & v(1)) ^ (x & v(2)) ^ (v(1) & v(2)));
    }
    for (int i = 0; i < 8; ++i) h[i] += s[i];
  };
  size_t at = 0;
  for (; at + 64 <= bytes.size(); at += 64) block(bytes.data() + at);
  uint8_t last[128] = {};
  const size_t left = bytes.size() - at, size = left < 56 ? 64 : 128;
  std::copy(bytes.begin() + long(at), bytes.end(), last);
  last[left] = 0x80;
  for (int i = 0; i < 8; ++i) last[size - 1 - size_t(i)] = uint8_t(uint64_t(bytes.size()) * 8 >> (8 * i));
  block(last);
  if (size == 128) block(last + 64);
  std::string text;
  for (uint32_t v : h)
    for (int i = 28; i >= 0; i -= 4) text += "0123456789abcdef"[(v >> i) & 15];
  return text;
}

std::vector<uint8_t> read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return {};
  std::vector<uint8_t> all(size_t(std::max<std::streamoff>(0, in.tellg())));
  in.seekg(0);
  in.read(reinterpret_cast<char*>(all.data()), std::streamsize(all.size()));
  all.resize(size_t(in.gcount()));
  return all;
}

namespace {

// Encrypted bytes are as random as they come; code never is
bool looks_encrypted(std::span<const uint8_t> bytes) {
  bytes = bytes.first(std::min<size_t>(bytes.size(), 0x4000));
  if (bytes.size() < 0x800) return false;
  double count[256] = {}, bits = 0;
  for (uint8_t b : bytes) ++count[b];
  for (double c : count)
    if (c > 0) bits -= c / double(bytes.size()) * std::log2(c / double(bytes.size()));
  return bits > 7.97 - 184 / double(bytes.size());  // (that many cannot be all even)
}

// Packed from its end to its start, so that it can be unpacked where it lies. The last 8 bytes: how much of it is packed
// (24 bits) with how long this ending is (8), and how much larger it gets
bool unpack(std::vector<uint8_t>& bytes, uint32_t size) {
  if (bytes.size() < 8) return false;
  uint32_t lengths, more;
  std::memcpy(&lengths, bytes.data() + bytes.size() - 8, 4), std::memcpy(&more, bytes.data() + bytes.size() - 4, 4);
  const size_t packed = lengths & 0xFFFFFF, ending = lengths >> 24;
  if (more == 0) return true;
  if (packed > bytes.size() || ending < 8 || ending > packed || bytes.size() + uint64_t(more) != size) return false;
  const size_t start = bytes.size() - packed;  // what is before it is as it was
  size_t from = bytes.size() - ending, to = size;
  bytes.resize(size);
  while (from > start && to > start) {
    const uint8_t what = bytes[--from];
    for (int bit = 7; bit >= 0 && from > start && to > start; --bit) {
      if (!(what >> bit & 1)) {
        bytes[--to] = bytes[--from];
        continue;
      }
      if (from < start + 2) return false;
      const uint32_t pair = uint32_t(bytes[from - 1]) << 8 | bytes[from - 2];
      from -= 2;
      const size_t far = (pair & 0xFFF) + 3;
      for (size_t n = (pair >> 12) + 3; n && to > start; --n) {
        if (to - 1 + far >= size) return false;
        --to, bytes[to] = bytes[to + far];
      }
    }
  }
  return true;
}

}  // namespace

std::optional<Rom> load_rom(const std::filesystem::path& path, std::string& why) {
  if (!std::ifstream(path)) {
    why = "the file cannot be opened";
    return {};
  }
  Rom rom;
  rom.file = read_file(path);
  const auto word = [&](size_t at) {
    uint32_t v;
    std::memcpy(&v, rom.file.data() + at, 4);
    return v;
  };
  why = "not a Nintendo DS program";
  if (rom.file.size() < 0x200) return {};
  const auto binary = [&](size_t header, uint32_t lowest, uint32_t highest, Binary& out) {
    const uint32_t offset = word(header), size = word(header + 12);
    out.entry = word(header + 4), out.address = word(header + 8);
    if (offset < 0x200 || size == 0 || size > 0x400000 || out.address < lowest || out.address >= highest ||
        out.entry < out.address || out.entry - out.address >= size)
      return false;
    if (uint64_t(offset) + size > rom.file.size()) {
      why = "the file is cut short";
      return false;
    }
    out.bytes = std::span(rom.file).subspan(offset, size);
    return true;
  };
  rom.dsi = rom.file[0x12] == 3 && rom.file.size() >= 0x1000;
  if (!binary(0x20, 0x02000000, rom.dsi ? 0x02FFC000 : 0x02400000, rom.arm9) || !binary(0x30, 0x02000000, 0x03810000, rom.arm7)) return {};
  if (rom.dsi)
    for (int core = 0; core < 2; ++core) {
      Binary& its = core ? rom.arm7i : rom.arm9i;
      const size_t header = core ? 0x1D0 : 0x1C0;
      const uint32_t offset = word(header), size = word(header + 12);
      its.address = word(header + 8);
      if (!size) continue;
      if (size > 0x400000 || its.address < 0x02000000 || its.address >= 0x04000000) return {};
      if (uint64_t(offset) + size > rom.file.size()) {
        why = "the file is cut short";
        return {};
      }
      its.bytes = std::span(rom.file).subspan(offset, size);
      if (word(0x1C) & 2 && looks_encrypted(its.bytes)) {
        why = "this copy is still encrypted";
        return {};
      }
      rom.overlays.push_back({core, its.address, {its.bytes.begin(), its.bytes.end()}});  // for who converts it: more code
    }
  why.clear();
  for (int core = 0; core < 2; ++core) {
    const uint64_t table = word(0x50 + size_t(core) * 8), size = word(0x54 + size_t(core) * 8), files = word(0x48), files_size = word(0x4C);
    if (table + size > rom.file.size() || files + files_size > rom.file.size()) continue;
    for (uint64_t at = table; at + 32 <= table + size; at += 32) {
      const uint32_t address = word(at + 4), unpacked = word(at + 8), file = word(at + 24), how = word(at + 28);
      if (uint64_t(file) * 8 + 8 > files_size || unpacked == 0 || unpacked > 0x400000 || address >> 24 < 1 || address >> 24 > 3) continue;
      const uint32_t from = word(files + file * 8), to = word(files + file * 8 + 4);
      if (from >= to || to > rom.file.size()) continue;
      std::vector<uint8_t> bytes(rom.file.begin() + from, rom.file.begin() + to);
      if (how >> 24 & 1 && !unpack(bytes, unpacked)) continue;
      bytes.resize(unpacked);
      rom.overlays.push_back({core, address, std::move(bytes)});
    }
  }
  rom.sha256 = sha256(rom.file);
  return rom;
}

}  // namespace ds
