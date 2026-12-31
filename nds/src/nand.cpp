// A disk for the DSi's games, made each time: the folders its system would have, the player's settings, the game itself and
// its saves. What a game writes to its saves is kept, the rest only until it closes. And the sums and ciphers its door needs.
// SHA-1, AES and RSA are written from their standards (FIPS 180-4, FIPS 197, RFC 8017), the disk from GBATEK.
#include <algorithm>
#include <bit>
#include <cstring>
#include <memory>
#include <unordered_map>

#include "dsi.hpp"

namespace ds {

const uint8_t kDiskName[16] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x03, 0x4D, 0x30, 0x30, 0x46, 0x50, 0x41, 0, 0, 0x15, 0};

// ---- SHA-1
static void sha1_block(uint32_t* h, const uint8_t* p) {
  uint32_t w[80];
  for (int i = 0; i < 16; ++i) w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3];
  for (int i = 16; i < 80; ++i) w[i] = std::rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
  for (int i = 0; i < 80; ++i) {
    const uint32_t f = i < 20 ? 0x5A827999 + ((b & c) | (~b & d)) : i < 40 ? 0x6ED9EBA1 + (b ^ c ^ d) : i < 60 ? 0x8F1BBCDC + ((b & c) | (b & d) | (c & d)) : 0xCA62C1D6 + (b ^ c ^ d);
    const uint32_t next = std::rotl(a, 5) + f + e + w[i];
    e = d, d = c, c = std::rotl(b, 30), b = a, a = next;
  }
  h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
}

void Sha1::add(std::span<const uint8_t> bytes) {
  bits += uint64_t(bytes.size()) * 8;
  while (!bytes.empty()) {
    if (!rest_size && bytes.size() >= 64) {
      sha1_block(words, bytes.data()), bytes = bytes.subspan(64);
      continue;
    }
    const size_t n = std::min<size_t>(64 - rest_size, bytes.size());
    std::memcpy(rest.data() + rest_size, bytes.data(), n), rest_size += uint32_t(n), bytes = bytes.subspan(n);
    if (rest_size == 64) sha1_block(words, rest.data()), rest_size = 0;
  }
}

void Sha1::finish(uint8_t* sum) {
  const uint64_t all = bits;
  uint8_t end[72] = {0x80};
  const uint32_t zeros = (rest_size < 56 ? 56 : 120) - rest_size;
  for (int i = 0; i < 8; ++i) end[zeros + uint32_t(i)] = uint8_t(all >> (56 - 8 * i));
  add(std::span(end).first(zeros + 8)), bits = all;
  for (int i = 0; i < 20; ++i) sum[i] = uint8_t(words[i / 4] >> (24 - 8 * (i % 4)));
}

void sha1(std::span<const uint8_t> bytes, uint8_t* sum) {
  Sha1 s;
  s.add(bytes), s.finish(sum);
}

// ---- AES
static uint8_t twice(uint8_t v) { return uint8_t(v << 1 ^ (v >> 7) * 0x1B); }
static const std::array<uint8_t, 256>& boxes() {
  static const auto all = [] {
    std::array<uint8_t, 256> box{};
    uint8_t p = 1, q = 1;  // each other's inverse
    do {
      p = uint8_t(p ^ twice(p));
      q ^= uint8_t(q << 1), q ^= uint8_t(q << 2), q ^= uint8_t(q << 4);
      if (q & 0x80) q ^= 9;
      box[p] = uint8_t(q ^ std::rotl(q, 1) ^ std::rotl(q, 2) ^ std::rotl(q, 3) ^ std::rotl(q, 4) ^ 0x63);
    } while (p != 1);
    box[0] = 0x63;
    return box;
  }();
  return all;
}
static const std::array<uint32_t, 256>& mixed() {  // a byte's part of the next column
  static const auto all = [] {
    std::array<uint32_t, 256> t{};
    for (size_t i = 0; i < 256; ++i) {
      const uint8_t s = boxes()[i], d = twice(s);
      t[i] = uint32_t(d) << 24 | uint32_t(s) << 16 | uint32_t(s) << 8 | uint32_t(d ^ s);
    }
    return t;
  }();
  return all;
}

void Cipher::set_key(const uint8_t* key) {
  const auto& box = boxes();
  for (size_t i = 0; i < 16; ++i) round[i] = key[15 - i];
  uint8_t more = 1;
  for (size_t i = 16; i < 176; i += 4) {
    uint8_t t[4] = {round[i - 4], round[i - 3], round[i - 2], round[i - 1]};
    if (i % 16 == 0) {
      const uint8_t first = t[0];
      t[0] = uint8_t(box[t[1]] ^ more), t[1] = box[t[2]], t[2] = box[t[3]], t[3] = box[first];
      more = twice(more);
    }
    for (size_t j = 0; j < 4; ++j) round[i + j] = round[i + j - 16] ^ t[j];
  }
}

void Cipher::encrypt(const uint8_t* from, uint8_t* to) const {
  const auto& box = boxes();
  const auto& mix = mixed();
  const auto key = [&](size_t n) { return uint32_t(round[n]) << 24 | uint32_t(round[n + 1]) << 16 | uint32_t(round[n + 2]) << 8 | round[n + 3]; };
  uint32_t s[4], t[4];
  for (size_t i = 0; i < 4; ++i)
    s[i] = (uint32_t(from[15 - i * 4]) << 24 | uint32_t(from[14 - i * 4]) << 16 | uint32_t(from[13 - i * 4]) << 8 | from[12 - i * 4]) ^ key(i * 4);
  for (size_t r = 1; r < 10; ++r) {
    for (size_t i = 0; i < 4; ++i)
      t[i] = mix[s[i] >> 24] ^ std::rotr(mix[s[(i + 1) & 3] >> 16 & 255], 8) ^ std::rotr(mix[s[(i + 2) & 3] >> 8 & 255], 16) ^
             std::rotr(mix[s[(i + 3) & 3] & 255], 24) ^ key(r * 16 + i * 4);
    std::memcpy(s, t, sizeof s);
  }
  for (size_t i = 0; i < 4; ++i) {
    const uint32_t v = (uint32_t(box[s[i] >> 24]) << 24 | uint32_t(box[s[(i + 1) & 3] >> 16 & 255]) << 16 |
                        uint32_t(box[s[(i + 2) & 3] >> 8 & 255]) << 8 | box[s[(i + 3) & 3] & 255]) ^ key(160 + i * 4);
    for (size_t j = 0; j < 4; ++j) to[15 - i * 4 - j] = uint8_t(v >> (24 - 8 * j));
  }
}

// ---- RSA, with the one power that is used
using Number = std::array<uint32_t, 33>;  // the lowest first, with room for one bit more
static bool below(const Number& a, const Number& b) {
  for (size_t i = 33; i--;)
    if (a[i] != b[i]) return a[i] < b[i];
  return false;
}
static void less(Number& a, const Number& b) {
  uint64_t borrow = 0;
  for (size_t i = 0; i < 33; ++i) {
    const uint64_t v = uint64_t(a[i]) - b[i] - borrow;
    a[i] = uint32_t(v), borrow = v >> 63;
  }
}
static Number times(const Number& a, const Number& b, const Number& by) {
  Number out{};
  for (size_t bit = 1024; bit--;) {
    for (size_t i = 33; --i;) out[i] = out[i] << 1 | out[i - 1] >> 31;
    out[0] <<= 1;
    if (!below(out, by)) less(out, by);
    if (!(b[bit / 32] >> (bit % 32) & 1)) continue;
    uint64_t carry = 0;
    for (size_t i = 0; i < 33; ++i) carry += uint64_t(out[i]) + a[i], out[i] = uint32_t(carry), carry >>= 32;
    if (!below(out, by)) less(out, by);
  }
  return out;
}
void power_of_65537(const uint8_t* value, const uint8_t* by, uint8_t* out) {
  Number v{}, m{};
  for (size_t i = 0; i < 128; ++i) v[(127 - i) / 4] |= uint32_t(value[i]) << ((127 - i) % 4 * 8), m[(127 - i) / 4] |= uint32_t(by[i]) << ((127 - i) % 4 * 8);
  Number one{};
  one[0] = 1;
  v = times(one, v, m);  // below `by`, so that the sums fit
  Number all = v;
  for (int i = 0; i < 16; ++i) all = times(all, all, m);
  all = times(all, v, m);
  for (size_t i = 0; i < 128; ++i) out[i] = uint8_t(all[(127 - i) / 4] >> ((127 - i) % 4 * 8));
}

// ---- the disk
namespace {

using Sector = std::array<uint8_t, 512>;
std::unordered_map<uint32_t, Sector> own;  // the folders and tables, and what the game wrote
struct Stretch {  // sectors that lie elsewhere
  uint32_t first, count;
  size_t from;
  bool saves;  // in `save`, else in the game's file
};
std::vector<Stretch> stretches;
std::span<const uint8_t> game;

void put(uint8_t* p, uint32_t v, size_t n) { std::memcpy(p, &v, n); }
uint32_t word(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}

void boot_sector(uint8_t* s, uint32_t first, uint32_t all, uint32_t each, uint32_t entries, uint32_t table, uint8_t drive) {
  put(s, 0xE9, 3), std::memcpy(s + 3, "TWL     ", 8), put(s + 11, 512, 2), put(s + 13, each, 1), put(s + 14, 1, 2), put(s + 16, 2, 1);
  put(s + 17, entries, 2), put(s + 19, all < 0x10000 && !first ? all : 0, 2), put(s + 21, 0xF8, 1), put(s + 22, table, 2), put(s + 24, 32, 2), put(s + 26, 16, 2);
  put(s + 28, first, 4), put(s + 32, all < 0x10000 && !first ? 0 : all, 4), put(s + 36, drive, 1), put(s + 38, 0x29, 1), put(s + 39, 0x12345678, 4);
  std::memset(s + 43, ' ', 11), put(s + 510, 0xAA55, 2);
}

// one of its two parts, being made
struct Part {
  uint32_t first, all, table;
  bool wide;  // 16 bits for each piece of 16 KB, else 12
  uint32_t next = 2;
  static constexpr uint32_t kEach = 32, kEntries = 512;

  uint32_t tables() const { return first + 1; }
  uint32_t root() const { return tables() + table * 2; }
  uint32_t place(uint32_t piece) const { return root() + kEntries / 16 + (piece - 2) * kEach; }
  void link(uint32_t piece, uint32_t to) {
    for (uint32_t copy = 0; copy < 2; ++copy) {
      const uint32_t base = (tables() + copy * table) * 512;
      if (wide) put(&own[(base + piece * 2) / 512][piece * 2 % 512], to, 2);
      else
        for (uint32_t i = 0; i < 3; ++i) {
          const uint32_t nibble = piece * 3 + i;
          uint8_t& b = own[(base + nibble / 2) / 512][nibble / 2 % 512];
          b = uint8_t(nibble & 1 ? (b & 0x0F) | (to >> (4 * i) & 15) << 4 : (b & 0xF0) | (to >> (4 * i) & 15));
        }
    }
  }
  uint32_t take(uint32_t bytes) {
    const uint32_t from = next, n = (bytes + kEach * 512 - 1) / (kEach * 512);
    for (uint32_t i = 0; i < n; ++i) link(next + i, i + 1 < n ? next + i + 1 : 0xFFFF);
    next += n;
    return n ? from : 0;
  }
  void start(uint8_t drive) {
    boot_sector(own[first].data(), first, all, kEach, kEntries, table, drive);
    link(0, 0xFFF8), link(1, 0xFFFF);
  }
  // a line of a folder: 0 is the first one
  void name(uint32_t folder, const char* text, uint8_t kind, uint32_t piece, uint32_t size) {
    uint8_t line[32] = {};
    std::memset(line, ' ', 11);
    if (text[0] == '.') std::memcpy(line, text, std::strlen(text));
    else
      for (size_t i = 0, at = 0; text[i]; ++i) {
        if (text[i] == '.') at = 8;
        else if (at < 11) line[at++] = uint8_t(text[i] >= 'a' && text[i] <= 'z' ? text[i] - 32 : text[i]);
      }
    line[11] = kind, put(line + 16, 0x3A21, 2), put(line + 18, 0x3A21, 2), put(line + 24, 0x3A21, 2), put(line + 26, piece, 2), put(line + 28, size, 4);
    const uint32_t from = folder ? place(folder) : root();
    for (uint32_t i = 0; i < (folder ? kEach * 16 : kEntries); ++i)
      if (uint8_t* its = &own[from + i / 16][i % 16 * 32]; !*its) {
        std::memcpy(its, line, 32);
        return;
      }
  }
  uint32_t folder(uint32_t in, const char* text) {
    const uint32_t piece = take(kEach * 512);
    name(in, text, 0x10, piece, 0), name(piece, ".", 0x10, piece, 0), name(piece, "..", 0x10, in, 0);
    return piece;
  }
  uint32_t file(uint32_t in, const char* text, uint32_t size) {
    const uint32_t piece = take(size);
    name(in, text, 0x20, piece, size);
    return piece;
  }
  void write(uint32_t in, const char* text, std::span<const uint8_t> bytes) {
    const uint32_t piece = file(in, text, uint32_t(bytes.size()));
    for (size_t i = 0; i < bytes.size(); ++i) own[place(piece) + uint32_t(i / 512)][i % 512] = bytes[i];
  }
};

// a save is a small disk of its own
void make_save(std::span<uint8_t> s) {
  const uint32_t all = uint32_t(s.size() / 512);
  if (all < 8) return;
  uint32_t each = 1;
  while (all / each > 4000) each *= 2;
  const uint32_t entries = all < 128 ? 32 : 512, table = (all / each + 2) * 3 / 1024 + 1;
  boot_sector(s.data(), 0, all, each, entries, table, 0);
  for (uint32_t copy = 0; copy < 2; ++copy) put(&s[(1 + copy * table) * 512], 0xFFFFF8, 3);
}

char hex_digit(uint32_t v) { return "0123456789abcdef"[v & 15]; }
void hex(char* to, uint32_t v) {
  for (int i = 0; i < 8; ++i) to[i] = hex_digit(v >> (28 - 4 * i));
}

struct Names {
  char kind[9] = {}, game[9] = {}, program[13] = {};
  explicit Names(const uint8_t* header) {
    hex(kind, word(header + 0x234)), hex(game, word(header + 0x230)), hex(program, header[0x1E]);
    std::memcpy(program + 8, ".app", 4);
  }
};

}  // namespace

void nand_reset(const Rom& rom) {
  own.clear(), stretches.clear(), game = rom.file;
  Part main{0x877, 0x66F89, 0x34, true}, photos{0x6784D, 0x105B3, 9, false};
  Sector& start = own[0];
  const auto part = [&](size_t n, uint32_t kind, uint32_t first, uint32_t all) {
    uint8_t* p = &start[0x1BE + n * 16];
    put(p + 4, kind, 1), put(p + 8, first, 4), put(p + 12, all, 4);
    for (const auto [to, at] : {std::pair(p + 1, first), std::pair(p + 5, first + all - 1)}) {
      const uint32_t cylinder = at / 512;
      to[0] = uint8_t(at / 32 % 16), to[1] = uint8_t((at % 32 + 1) | (cylinder >> 8 & 3) << 6), to[2] = uint8_t(cylinder);
    }
  };
  part(0, 6, main.first, main.all), part(1, 6, photos.first, photos.all), part(2, 1, 0x77E5D, 0x1A3);
  put(&start[510], 0xAA55, 2);
  main.start(0), photos.start(1);
  photos.folder(0, "photo");

  const uint8_t* header = rom.file.data();
  for (const char* folder : {"sys", "ticket", "import", "tmp", "progress"}) main.folder(0, folder);
  const uint32_t shared = main.folder(0, "shared1");
  std::vector<uint8_t> settings(0x4000, 0xFF);
  std::fill_n(settings.begin(), 0x88, 0);
  console_settings(&settings[0x88], 49, 0x26, player_settings());
  settings[0x80] = 1, put(&settings[0x84], 0x128, 4);
  sha1(std::span(settings).subspan(0x88, 0x128), settings.data());
  main.write(shared, "TWLCFG0.DAT", settings), main.write(shared, "TWLCFG1.DAT", settings);
  const uint32_t shared2 = main.folder(0, "shared2");
  for (uint32_t i = 0; i < 6; ++i) {
    const uint32_t size = header[i < 2 ? 0x20C + i : 0x212 + i] * 0x8000u;
    const char text[] = {'0', '0', '0', char('0' + i), 0};
    if (size) main.file(shared2, text, size);
  }

  if (header[0x234] == 0) return;  // a cartridge
  const Names names(header);
  const uint32_t its = main.folder(main.folder(main.folder(0, "title"), names.kind), names.game);
  const uint32_t content = main.folder(its, "content"), data = main.folder(its, "data");
  const auto lies = [&](uint32_t piece, uint32_t size, size_t from, bool saves) {
    if (size) stretches.push_back({main.place(piece), (size + 511) / 512, from, saves});
  };
  const uint32_t most = 0x8000000;
  const uint32_t size = uint32_t(std::min<size_t>(rom.file.size(), most));
  lies(main.file(content, names.program, size), size, 0, false);
  const uint32_t open = std::min(most / 8, word(header + 0x238)) & ~511u, closed = std::min(most / 8, word(header + 0x23C)) & ~511u;
  if (save.size() != size_t(open) + closed) {
    save.assign(size_t(open) + closed, 0);
    make_save(std::span(save).first(open)), make_save(std::span(save).subspan(open));
  }
  if (open) lies(main.file(data, "PUBLIC.SAV", open), open, 0, true);
  if (closed) lies(main.file(data, "PRIVATE.SAV", closed), closed, open, true);
}

static const Stretch* where(uint32_t sector) {
  for (const Stretch& s : stretches)
    if (sector - s.first < s.count) return &s;
  return nullptr;
}

void nand_read(uint32_t sector, uint8_t* to) {
  std::memset(to, 0, 512);
  if (const auto it = own.find(sector); it != own.end()) std::memcpy(to, it->second.data(), 512);
  else if (const Stretch* s = where(sector)) {
    const std::span<const uint8_t> all = s->saves ? std::span<const uint8_t>(save) : game;
    const size_t at = s->from + size_t(sector - s->first) * 512;
    if (at < all.size()) std::memcpy(to, all.data() + at, std::min<size_t>(512, all.size() - at));
  }
}

void nand_write(uint32_t sector, const uint8_t* from) {
  if (sector >= kSectors) return;
  if (const Stretch* s = where(sector); s && s->saves) {
    const size_t at = s->from + size_t(sector - s->first) * 512;
    if (at + 512 > save.size() || !std::memcmp(&save[at], from, 512)) return;
    std::memcpy(&save[at], from, 512), save_changed = true;
  } else std::memcpy(own[sector].data(), from, 512);
}

void console_settings(uint8_t* to, uint8_t country, uint8_t languages, const uint8_t* player) {
  std::memset(to, 0, 0x128);
  put(to, 0x01000007, 4);  // it was set up; the wireless is off
  to[5] = country, to[6] = languages & 2 ? 1 : uint8_t(std::countr_zero(uint32_t(languages) | 0x100) & 7), to[0x10] = 1;
  std::memcpy(to + 0x30, player + 0x58, 12);
  put(to + 0x3C, 0x0201209C, 4);
  to[0x44] = player[2], to[0x46] = player[3], to[0x47] = player[4];
  std::memcpy(to + 0x48, player + 6, 20), std::memcpy(to + 0x5E, player + 0x1C, 52);
}

void device_list(const Rom& rom, uint8_t* to) {
  std::memset(to, 0, 0x400);
  const uint8_t* header = rom.file.data();
  if (header[0x234] == 0) return;
  const Names names(header);
  const std::string its = std::string("nand:/title/") + names.kind + "/" + names.game;
  uint8_t* line = to;
  const auto add = [&](char letter, uint8_t how, uint8_t rights, const char* name, const std::string& path) {
    line[0] = uint8_t(letter), line[1] = how, line[2] = rights;
    std::memcpy(line + 4, name, std::strlen(name)), std::memcpy(line + 0x14, path.data(), std::min<size_t>(path.size(), 63));
    line += 0x54;
  };
  add('A', 0x81, 0, "nand", "/"), add('B', 0xA1, 0, "nand2", "/");
  add('D', 0x11, 4, "shared1", "nand:/shared1"), add('F', 0x31, 6, "photo", "nand2:/photo");
  if (word(header + 0x23C)) add('G', 0x09, 6, "dataPrv", its + "/data/private.sav");
  if (word(header + 0x238)) add('H', 0x09, 6, "dataPub", its + "/data/public.sav");
  if (header[0x1B4] & 8) add('I', 0, 6, "sdmc", "/");
  const std::string program = its + "/content/" + names.program;
  std::memcpy(to + 0x3C0, program.data(), std::min<size_t>(program.size(), 63));
}

}  // namespace ds
