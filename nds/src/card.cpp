// The memory card in a DSi's slot: a file that is a whole disk of 1 GB, as another computer would see it, and that only takes
// the room of what was written. It is made when a game first asks for the card.
// The registers of a card are from the SD Association's simplified specification, through GBATEK.
#include <cstdio>
#include <cstring>

#include "dsi.hpp"

namespace ds {

std::string card_path;

namespace {

constexpr uint32_t kCardSize = 0x200000, kFirst = 0x87, kAll = kCardSize - kFirst, kEach = 64, kTable = 128, kEntries = 512;
std::FILE* file;
bool tried;

void put(uint8_t* p, uint32_t v, size_t n) { std::memcpy(p, &v, n); }

bool put_sector(uint32_t sector, const uint8_t* from) {
  return !fseeko(file, off_t(sector) * 512, SEEK_SET) && std::fwrite(from, 512, 1, file) == 1;
}

// empty, with one part of 16 bits for each piece of 32 KB
bool format() {
  uint8_t s[512] = {};
  put(s + 0x1BE + 1, 0x000802, 3), put(s + 0x1BE + 4, 6, 1), put(s + 0x1BE + 5, 0xFFFFFE, 3), put(s + 0x1BE + 8, kFirst, 4), put(s + 0x1BE + 12, kAll, 4);
  put(s + 510, 0xAA55, 2);
  if (!put_sector(0, s)) return false;
  std::memset(s, 0, sizeof s);
  put(s, 0x9000EB, 3), std::memcpy(s + 3, "TRINUKI ", 8), put(s + 11, 512, 2), put(s + 13, kEach, 1), put(s + 14, 1, 2), put(s + 16, 2, 1);
  put(s + 17, kEntries, 2), put(s + 21, 0xF8, 1), put(s + 22, kTable, 2), put(s + 24, 63, 2), put(s + 26, 255, 2), put(s + 28, kFirst, 4), put(s + 32, kAll, 4);
  put(s + 36, 0x80, 1), put(s + 38, 0x29, 1), put(s + 39, 0x5452494E, 4), std::memcpy(s + 43, "NO NAME    FAT16   ", 19), put(s + 510, 0xAA55, 2);
  if (!put_sector(kFirst, s)) return false;
  static constexpr uint8_t kNone[512] = {};
  for (uint32_t i = 1; i < 1 + kTable * 2 + kEntries / 16; ++i) {
    std::memset(s, 0, 4);
    if (i == 1 || i == 1 + kTable) put(s, 0xFFFFFFF8, 4), std::memset(s + 4, 0, 508);
    if (!put_sector(kFirst + i, i == 1 || i == 1 + kTable ? s : kNone)) return false;
  }
  return !std::fflush(file);
}

bool open() {
  if (tried) return file;
  tried = true;
  file = std::fopen(card_path.c_str(), "r+b");
  if (file) return true;
  file = std::fopen(card_path.c_str(), "w+bx");
  if (file && format()) return true;
  std::fprintf(stderr, "ds: the memory card could not be made\n");
  if (file) std::fclose(file), file = nullptr, std::remove(card_path.c_str());
  return false;
}

// `count` bits from `first` on, of a register whose lowest eight bits are not sent
void bits(uint8_t* to, uint32_t first, uint32_t count, uint32_t v) {
  for (uint32_t i = 0; i < count; ++i)
    if (v >> i & 1) to[(first + i) / 8 - 1] |= uint8_t(1 << (first + i) % 8);
}

}  // namespace

const uint8_t kCardName[16] = {0x01, 0x40, 0x01, 0, 0, 0, 0x10, 'D', 'R', 'A', 'C', 'D', 'R', 'T', 0x1B, 0};

void card_about(uint8_t* to) {
  std::memset(to, 0, 16);
  bits(to, 112, 8, 0x26), bits(to, 96, 8, 0x32), bits(to, 84, 12, 0x5B5), bits(to, 80, 4, 9), bits(to, 79, 1, 1);
  bits(to, 62, 12, 4095), bits(to, 50, 12, 0xDB6), bits(to, 47, 3, 7);  // (4095 + 1) * 512 pieces of 512 bytes
  bits(to, 46, 1, 1), bits(to, 39, 7, 127), bits(to, 26, 3, 2), bits(to, 22, 4, 9);
}

void card_reset() {
  if (file) std::fclose(file);
  file = nullptr, tried = false;
}

bool card_there() { return !card_path.empty() && (!tried || file); }

void card_read(uint32_t sector, uint8_t* to) {
  std::memset(to, 0, 512);
  if (sector >= kCardSize || !open() || fseeko(file, off_t(sector) * 512, SEEK_SET)) return;
  if (std::fread(to, 1, 512, file) < 512) std::clearerr(file);  // not written yet
}

void card_write(uint32_t sector, const uint8_t* from) {
  if (sector >= kCardSize || !open()) return;
  static bool said;
  if (!put_sector(sector, from) && !said) said = true, std::fprintf(stderr, "ds: the memory card could not be written\n");
}

void card_keep() {
  if (file) std::fflush(file);
}

}  // namespace ds
