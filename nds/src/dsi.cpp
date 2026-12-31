// What a DSi has and a DS does not: its settings (SCFG), its new shared memory, the new DMA, the two small wires (I2C), the
// ciphers' engine, the disk's door, the microphone's own, and the system's calls for checksums and signatures.
// Written from GBATEK. No key of any console is here: the disk is one we make up (nand.cpp), ciphered for whoever reads
// it with the key that is in the engine then.
#include <algorithm>
#include <bit>
#include <cstring>
#include <deque>
#include <limits>

#include "dsi.hpp"

namespace ds {

bool dsi;

namespace {

constexpr int64_t kNever = std::numeric_limits<int64_t>::max();
uint8_t regs[2][0x1000];  // 0x04004000 and on, as each processor sees them
uint8_t slots[20];        // MBK1 to 5
bool download;            // DSiWare: a game of the console's disk, not of a cartridge

uint32_t word(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}
void put(uint8_t* p, uint32_t v, size_t n) { std::memcpy(p, &v, n); }
uint32_t& reg(int core, uint32_t at) { return *reinterpret_cast<uint32_t*>(&regs[core][at]); }

// ---- SCFG and the shared memory
void show_shared() {
  uint32_t windows[2][3];
  for (int c = 0; c < 2; ++c) std::memcpy(windows[c], &regs[c][0x54], 12);
  map_new_shared(slots, windows), dsp_blocks(slots + 4);
}

void settings_write(int core, uint32_t at, uint32_t value, int bytes) {
  if (!(reg(core, 8) >> 31)) return;  // shut, for good
  for (int i = 0; i < bytes; ++i) {
    const uint32_t a = at + uint32_t(i);
    const uint8_t v = uint8_t(value >> (8 * i));
    if (a >= 0x40 && a < 0x54) {
      const uint32_t n = a - 0x40;
      if (core == Arm9 && !(regs[1][0x60 + (n < 4 ? 0 : n < 12 ? 1 : 2)] >> (n < 4 ? n : (n - 4) & 7) & 1)) slots[n] = v;
    } else if (a >= 0x60 && a < 0x63) {
      if (core == Arm7) regs[0][a] = regs[1][a] = v;
    } else if (a == 0x10) {
      if (core == Arm7) regs[0][a] = regs[1][a] = uint8_t((regs[1][a] & ~12) | ((v & 12) == 12 ? 0 : v & 12));
    } else if (a == 0x0B) regs[core][a] = uint8_t((v & (core == Arm9 ? ~3 : ~0)) | (core == Arm9 ? regs[0][a] & 3 : 0));
    else if (a >= 4 && !(core == Arm9 && a >= 0x0C && a < 0x40)) regs[core][a] = v;
  }
  if (at < 8 && core == Arm9) next_fast = regs[0][4] & 1, dsp_release(regs[0][6] & 1 && regs[0][4] & 2), dsp_audio(regs[1][0x701] >> 5 & 1), cut_slice(running);
  if (at + uint32_t(bytes) > 0x40) show_shared();
}

// ---- the new DMA
struct Ndma {
  uint32_t regs[7] = {};  // from, to, total, words at a time, pace, filling, control
  uint32_t from = 0, to = 0, left = 0;
  bool on() const { return regs[6] >> 31; }
  uint32_t why() const { return regs[6] >> 24 & 31; }
} ndma[2][4];
uint32_t ndma_all[2];

uint32_t block_words(const Ndma& d) {
  const uint32_t n = d.regs[3] & 0xFFFFFF ? d.regs[3] & 0xFFFFFF : 0x1000000;
  return d.why() >= 16 || d.regs[6] >> 29 & 1 ? n : std::min(n, d.left);
}

void ndma_block(int core, int n) {
  Ndma& d = ndma[core][n];
  const uint32_t control = d.regs[6], count = block_words(d);
  const uint32_t to_how = control >> 10 & 3, from_how = control >> 13 & 3;
  const uint32_t to_step = to_how == 0 ? 4 : to_how == 1 ? -4u : 0, from_step = from_how == 0 ? 4 : from_how == 1 ? -4u : 0;
  if (to_step == 4 && from_step == 4) copy_words(core, d.from, d.to, count), d.from += count * 4, d.to += count * 4;
  else
    for (uint32_t i = 0; i < count; ++i, d.from += from_step, d.to += to_step)
      dma_write(core, d.to, from_how == 3 ? d.regs[5] : dma_read(core, d.from, true), true);
  if (control >> 12 & 1) d.to = d.regs[1] & ~3u;
  if (control >> 15 & 1) d.from = d.regs[0] & ~3u;
  const bool forever = d.why() < 16 && control >> 29 & 1;
  d.left -= std::min(d.left, count);
  if (!forever && (d.why() >= 16 || d.left == 0)) d.regs[6] &= ~(1u << 31);
  if (control >> 30 & 1 && (forever || !d.on())) raise(core, 1u << (28 + n));
}

void ndma_write(int core, uint32_t at, uint32_t value, int bytes) {
  if (at < 4) {
    ndma_all[core] = value;
    return;
  }
  const uint32_t n = (at - 4) / 28, part = (at - 4) % 28 / 4, shift = (at & 3) * 8;
  if (n > 3) return;
  Ndma& d = ndma[core][n];
  const bool was = d.on();
  const uint32_t mask = bytes == 4 ? ~0u : ((1u << (bytes * 8)) - 1) << shift;
  d.regs[part] = (d.regs[part] & ~mask) | (value << shift & mask);
  if (part != 6 || was || !d.on()) return;
  d.from = d.regs[0] & ~3u, d.to = d.regs[1] & ~3u;
  d.left = d.regs[2] & 0xFFFFFFF ? d.regs[2] & 0xFFFFFFF : 0x10000000;
  if (d.why() >= 16) return ndma_block(core, int(n));
  if (d.why() == 4)
    while (card_status() >> 31 && d.on()) ndma_block(core, int(n));
  if (core == Arm9 && d.why() == 10)
    while (d.on() && !(d.regs[6] >> 29 & 1)) ndma_block(core, int(n));
  if (core == Arm7) keep_going();
}

// ---- the two small wires
struct Device {
  uint8_t address;  // (it answers to the next one too: to be read)
  uint8_t wide;     // how many bytes say which register
  std::array<uint8_t, 0x10000> memory;
};
Device power_chip, cameras[2];
struct {
  Device* device;
  bool addressed;  // the first byte, which device, went by
  uint32_t index, index_bytes;
} wires;

// a camera wakes, sleeps and does as told at once. Its own processor's memory is behind two of its registers: where, and what
std::array<uint8_t, 0x4000> camera_memory[2];
int camera_used;  // the last that woke: 0 sees what is ahead, 1 the player
uint32_t camera_register(const Device& d, uint32_t at) { return uint32_t(d.memory[at]) << 8 | d.memory[at + 1]; }
void camera_told(Device& d, uint32_t at) {
  auto& its = camera_memory[&d - cameras];
  if (at == 0x14) d.memory[0x14] |= 0x80;
  if (at == 0x18 && !(d.memory[0x19] & 1)) camera_used = int(&d - cameras);
  if (at == 0x18) d.memory[0x18] = uint8_t((d.memory[0x18] & ~0x40) | (d.memory[0x19] & 1) << 6), d.memory[0x301B] = d.memory[0x19] & 1 ? 0 : 4;
  if (at < 0x990 || at >= 0x9A0) return;
  const uint32_t where = camera_register(d, 0x98C), to = (where + at - 0x990) & 0x3FFF;
  if (where >> 15) its[to] = d.memory[at + 1];
  else its[to] = d.memory[at], its[(to + 1) & 0x3FFF] = d.memory[at + 1];
  const uint32_t told = its[0x2103];
  if (told == 1 || told == 2) its[0x2104] = told == 1 ? 3 : 7;
  its[0x2103] = 0;
}
uint8_t camera_says(const Device& d, uint32_t at) {
  if (at < 0x990 || at >= 0x9A0) return d.memory[at];
  const uint32_t where = camera_register(d, 0x98C);
  if (where >> 15) return at & 1 ? camera_memory[&d - cameras][(where + (at & ~1u) - 0x990) & 0x3FFF] : 0;
  return camera_memory[&d - cameras][(where + at - 0x990) & 0x3FFF];
}

void wires_reset() {
  wires = {};
  for (auto& m : camera_memory) m.fill(0), m[0x2104] = 3;
  power_chip.address = 0x4A, power_chip.wide = 1;
  power_chip.memory.fill(0);
  for (int i = 3; i < 0x70; ++i) power_chip.memory[size_t(i)] = 0x5A;
  auto& m = power_chip.memory;
  m[0x00] = 0x33, m[0x02] = 0x50, m[0x10] = m[0x11] = m[0x12] = 0, m[0x20] = 0x0F, m[0x21] = 7;
  m[0x30] = m[0x31] = 0, m[0x40] = 0x1F, m[0x41] = 4, m[0x60] = 0, m[0x61] = 1, m[0x62] = 0x50, m[0x63] = 0;
  m[0x80] = 0x10, m[0x81] = 0x64;
  for (int c = 0; c < 2; ++c) {
    cameras[c].address = uint8_t(c ? 0x7A : 0x78), cameras[c].wide = 2;
    cameras[c].memory.fill(0);
    cameras[c].memory[0] = 0x22, cameras[c].memory[1] = 0x80;  // which chip
    cameras[c].memory[0x18] = 0x40, cameras[c].memory[0x19] = 0x28, cameras[c].memory[0x14] = 0xB0;
  }
}

void wires_write(uint8_t control) {
  const bool reads = control >> 5 & 1, starts = control >> 1 & 1;
  uint8_t& data = regs[1][0x500];
  bool good = true;
  if (!reads && starts) {
    wires.device = nullptr, wires.addressed = true;
    for (Device* d : {&power_chip, &cameras[0], &cameras[1]})
      if (d->address == (data & 0xFE)) wires.device = d;
    if (!(data & 1)) wires.index = wires.index_bytes = 0;
    good = wires.device != nullptr;
  } else if (!reads) {
    good = wires.device != nullptr;
    if (!good) {
    } else if (wires.index_bytes < wires.device->wide) wires.index = (wires.index << 8 | data) & 0xFFFF, ++wires.index_bytes;
    else {
      if (wires.device == &power_chip && wires.index == 0x11 && data == 1) say_once("the game asks for the console to start again (%u)", data);
      else {
        wires.device->memory[wires.index] = data;
        if (wires.device != &power_chip && wires.index & 1) camera_told(*wires.device, wires.index - 1);
      }
      ++wires.index &= wires.device->wide == 1 ? 0xFF : 0xFFFF;
    }
  } else {
    data = !wires.device ? 0xFF : wires.device == &power_chip ? wires.device->memory[wires.index] : camera_says(*wires.device, wires.index);
    ++wires.index &= wires.device && wires.device->wide == 1 ? 0xFF : 0xFFFF;
  }
  regs[1][0x501] = uint8_t((control & 0x6F) | (reads ? control & 0x10 : good << 4));
  if (control & 0x40) raise2(1 << 13);
}

// ---- the ciphers' engine
struct {
  Cipher now;             // with the key last chosen
  uint8_t chain[16], count[16];
  std::deque<uint32_t> in, out;
  uint32_t extra, blocks;  // still to come
  bool working, last;      // the sum at the end is all that is missing
} engine;

void add_one(uint8_t* count) {
  for (int i = 0; i < 16 && ++count[i] == 0; ++i) {}
}

void engine_over(bool good) {
  uint32_t& control = reg(1, 0x400);
  engine.working = engine.last = false;
  control = (control & ~(1u << 31 | 1u << 21)) | uint32_t(good) << 21;
  if (control >> 30 & 1) raise2(1 << 12);
}

void engine_run() {
  if (!engine.working) return;
  const uint32_t control = reg(1, 0x400), mode = control >> 28 & 3;
  const uint32_t sum_bytes = std::max(4u, (control >> 16 & 7) * 2 + 2);
  const auto take = [&](uint8_t* to) {
    for (int i = 0; i < 4; ++i) put(to + i * 4, engine.in.front(), 4), engine.in.pop_front();
  };
  const auto give = [&](const uint8_t* from) {
    for (int i = 0; i < 4; ++i) engine.out.push_back(word(from + i * 4));
  };
  uint8_t block[16], stream[16];
  const auto chain = [&](const uint8_t* with) {
    for (int i = 0; i < 16; ++i) engine.chain[i] ^= with[i];
    engine.now.encrypt(engine.chain, engine.chain);
  };
  while (engine.extra && engine.in.size() >= 4) {
    take(block), --engine.extra;
    if (mode < 2) chain(block);
    if (control >> 19 & 1) give(block);
  }
  while (!engine.extra && engine.blocks && engine.in.size() >= 4) {
    take(block), --engine.blocks;
    if (mode == 1) chain(block);
    if (mode < 2) add_one(engine.count);
    engine.now.encrypt(engine.count, stream);
    if (mode >= 2) add_one(engine.count);
    for (int i = 0; i < 16; ++i) block[i] ^= stream[i];
    if (mode == 0) chain(block);
    give(block);
  }
  if (engine.extra || engine.blocks) return;
  if (mode >= 2) return engine_over(false);
  if (!engine.last) {  // the sum, that shows whether nothing was changed
    engine.last = true;
    std::memset(engine.count, 0, 3);
    engine.now.encrypt(engine.count, stream);
    for (int i = 0; i < 16; ++i) engine.chain[i] = uint32_t(i) < 16 - sum_bytes ? 0 : engine.chain[i] ^ stream[i];
  }
  if (mode == 1) return give(engine.chain), engine_over(false);
  if (control >> 20 & 1) std::memcpy(block, &regs[1][0x430], 16);
  else if (engine.in.size() >= 4) take(block);
  else return;
  engine_over(!std::memcmp(block, engine.chain, 16));
}

void engine_write(uint32_t at, uint32_t value, int bytes) {
  if (at == 0x408) return engine.in.push_back(value), engine_run(), keep_going();
  if (at >= 0x40C && at < 0x420) return;
  const uint32_t before = reg(1, 0x400);
  put(&regs[1][at], value, size_t(bytes));
  if (at >= 0x440 && at < 0x500) {
    uint8_t* its = &regs[1][0x440 + (at - 0x440) / 48 * 48];
    if ((at - 0x440) % 48 >= 44)  // the key of two halves. How a console mixes them is not here
      for (int i = 0; i < 16; ++i) its[i] = its[16 + i] ^ its[32 + i];
    return;
  }
  if (at >= 0x404) return;
  uint32_t& control = reg(1, 0x400);
  if (control >> 10 & 1) engine.in.clear();
  if (control >> 11 & 1) engine.out.clear();
  if (control >> 24 & 1) engine.now.set_key(&regs[1][0x440 + (control >> 26 & 3) * 48]);
  control &= 0xFC1FF000 & ~(1u << 24);
  if (before >> 31 || !(control >> 31)) {
    if (!(control >> 31)) engine.working = false;
    return;
  }
  engine.extra = (control >> 28 & 3) < 2 ? reg(1, 0x404) & 0xFFFF : 0, engine.blocks = reg(1, 0x404) >> 16;
  engine.working = true, engine.last = false;
  const uint8_t* start = &regs[1][0x420];
  if ((control >> 28 & 3) >= 2) std::memcpy(engine.count, start, 16);
  else {
    std::memset(engine.count, 0, 3), std::memcpy(engine.count + 3, start, 12), engine.count[15] = 2;
    std::memcpy(engine.chain, engine.count, 16);
    const uint32_t size = engine.blocks * 16, sum = std::max(1u, control >> 16 & 7);
    for (int i = 0; i < 3; ++i) engine.chain[i] = uint8_t(size >> (8 * i));
    engine.chain[15] = uint8_t((engine.extra ? 0x40 : 0) | sum << 3 | 2);
    engine.now.encrypt(engine.chain, engine.chain);
  }
  engine_run(), keep_going();
}

uint32_t engine_read(uint32_t at) {
  if (at == 0x40C) {
    if (engine.out.empty()) return 0;
    const uint32_t v = engine.out.front();
    engine.out.pop_front();
    if (engine.out.empty()) keep_going();
    return v;
  }
  if (at == 0x400) return reg(1, at) | uint32_t(std::min<size_t>(16, engine.in.size())) | uint32_t(std::min<size_t>(16, engine.out.size())) << 5;
  return 0;
}

// ---- the disk's door: the console's own disk, or the memory card. The Wi-Fi hangs from one like it, and never answers
constexpr uint32_t kDone = 1, kEnd = 1 << 2, kLate = 1 << 22, kToRead = 1 << 24, kToWrite = 1 << 25;
struct Door {
  uint32_t raised = 0;
  int64_t due = kNever;      // when what was asked is over
  uint32_t sector = 0, left = 0;
  bool reading = false, writing = false, ended = false;  // ended: to be said
  uint8_t state = 0;         // the disk's own
  uint8_t card_state = 0;    // the card's
  bool to_card = false, special = false;  // the card is what is read or written; its next command is one of the special ones
  size_t whole = 256;        // how much is given at once
  std::deque<uint16_t> data;
} doors[2];

uint16_t half(int which, uint32_t at) {
  uint16_t v;
  std::memcpy(&v, &regs[1][0x800 + uint32_t(which) * 0x200 + at], 2);
  return v;
}
void half(int which, uint32_t at, uint32_t v) { put(&regs[1][0x800 + uint32_t(which) * 0x200 + at], v, 2); }
bool by_words(int which) { return half(which, 0xD8) & 2 && half(which, 0x100) & 2; }

void door_raise(int which, uint32_t bits) {
  Door& d = doors[which];
  const uint32_t masked = half(which, 0x20) | uint32_t(half(which, 0x22)) << 16;
  if (bits & ~d.raised & ~masked) raise2(which ? 1 << 10 : 1 << 8);
  d.raised |= bits;
}

// the disk is ciphered by where each sector is, with the last of the engine's four keys
void cipher_sector(uint32_t sector, uint8_t* data) {
  uint8_t sum[20], count[16], stream[16];
  sha1({kDiskName, 16}, sum);
  std::memcpy(count, sum, 16);
  uint32_t more = sector * 32;
  for (int i = 0; i < 16; i += 4) {
    const uint64_t v = uint64_t(word(count + i)) + more;
    put(count + i, uint32_t(v), 4), more = uint32_t(v >> 32);
  }
  static uint8_t key[16];
  static Cipher cipher;
  static bool made = false;
  if (!made || std::memcmp(key, &regs[1][0x440 + 3 * 48], 16)) std::memcpy(key, &regs[1][0x440 + 3 * 48], 16), cipher.set_key(key), made = true;
  for (int i = 0; i < 512; i += 16, add_one(count)) {
    cipher.encrypt(count, stream);
    for (int j = 0; j < 16; ++j) data[i + j] ^= stream[j];
  }
}

void door_answer(int which, const uint8_t* bytes, int n) {
  uint8_t* to = &regs[1][0x80C + uint32_t(which) * 0x200];
  if (n == 4) std::memmove(to + 4, to, 12);
  std::memcpy(to, bytes, size_t(n));
}
void door_answer(int which, uint32_t v) { door_answer(which, reinterpret_cast<uint8_t*>(&v), 4); }

// the next of what is read, when the last was taken
void door_fill(int which) {
  Door& d = doors[which];
  if (!d.reading || !d.data.empty()) return;
  if (!d.left) {
    d.reading = false, (d.to_card ? d.card_state : d.state) = 4, d.ended = true;
    return;
  }
  uint8_t sector[512];
  if (d.to_card) card_read(d.sector, sector);
  else nand_read(d.sector, sector), cipher_sector(d.sector, sector);
  d.whole = 256;
  ++d.sector, --d.left;
  for (int i = 0; i < 512; i += 2) d.data.push_back(uint16_t(sector[i] | sector[i + 1] << 8));
  if (!by_words(which)) door_raise(which, kToRead);
  else if (half(which, 0x100) >> 11 & 1) raise2(which ? 1 << 10 : 1 << 8);
}

void door_empty(int which) {
  Door& d = doors[which];
  if (!d.writing || d.data.size() < 256) return;
  uint8_t sector[512];
  for (int i = 0; i < 512; i += 2) put(sector + i, d.data.front(), 2), d.data.pop_front();
  if (d.to_card) card_write(d.sector, sector);
  else cipher_sector(d.sector, sector), nand_write(d.sector, sector);
  ++d.sector;
  if (--d.left == 0) d.writing = false, (d.to_card ? d.card_state : d.state) = 4, d.ended = true;
  else if (!by_words(which)) door_raise(which, kToWrite);
  else if (half(which, 0x100) >> 12 & 1) raise2(which ? 1 << 10 : 1 << 8);
}

void door_sectors(int which, uint32_t what, uint32_t about) {
  Door& d = doors[which];
  d.sector = about / 512, d.left = what & 1 && what != 17 ? half(which, 0x0A) : what == 18 ? half(which, 0x0A) : 1;
  if (!d.left) d.left = 1;
  door_raise(which, kDone);
  uint8_t& state = d.to_card ? d.card_state : d.state;
  if (what < 20) d.data.clear(), d.reading = true, state = 5, door_fill(which);
  else {
    d.writing = true, state = 6;
    if (!by_words(which)) door_raise(which, kToWrite);
    door_empty(which);
  }
  keep_going();
}

// a few bytes of the card's own
void card_tells(int which, std::span<const uint8_t> bytes) {
  Door& d = doors[which];
  door_raise(which, kDone);
  d.data.clear(), d.left = 0, d.whole = bytes.size() / 2, d.reading = true, d.to_card = true;
  for (size_t i = 0; i < bytes.size(); i += 2) d.data.push_back(uint16_t(bytes[i] | bytes[i + 1] << 8));
  if (!by_words(which)) door_raise(which, kToRead);
  else if (half(which, 0x100) >> 11 & 1) raise2(1 << 8);
  keep_going();
}

void card_command(int which, uint32_t what, uint32_t about) {
  Door& d = doors[which];
  const bool special = d.special || (half(which, 0) >> 6 & 3) == 1;
  d.special = false;
  const uint32_t status = uint32_t(d.card_state) << 9 | 0x100 | (special ? 0x20 : 0);
  uint8_t bytes[64] = {};
  if (!card_there()) return door_raise(which, kDone | kLate);
  if (special) switch (what) {
      case 41: d.card_state = 1, door_answer(which, 0x80FF8000), door_raise(which, kDone); return;
      case 13: door_answer(which, status), bytes[0] = 0x80; return card_tells(which, bytes);
      case 51: door_answer(which, status), bytes[0] = 0x02, bytes[1] = 0x25; return card_tells(which, std::span(bytes).first(8));
      case 6: case 23: case 42: door_answer(which, status), door_raise(which, kDone); return;
    }
  switch (what) {
    case 1: case 5: return door_raise(which, kDone | kLate);
    case 0: d.card_state = 0; break;
    case 2: d.card_state = 2, door_answer(which, kCardName, 16); break;
    case 3: d.card_state = 3, door_answer(which, 0x00010000 | (status & 0x1FFF)); break;
    case 6: door_answer(which, status), bytes[1] = 1, bytes[12] = 0x80, bytes[13] = 1; return card_tells(which, bytes);
    case 7: d.card_state = about >> 16 ? 4 : 3, door_answer(which, status); break;
    case 8:
      if (half(which, 0) & 0x800) return door_raise(which, kDone | kLate);  // the disk's own command
      door_answer(which, about & 0xFFF);
      break;
    case 9: {
      uint8_t its[16];
      card_about(its), door_answer(which, its, 16);
      break;
    }
    case 10: door_answer(which, kCardName, 16); break;
    case 12: d.reading = d.writing = false, d.data.clear(), d.card_state = 4, door_answer(which, status), card_keep(); break;
    case 17: case 18: case 24: case 25: door_answer(which, status), d.to_card = true; return door_sectors(which, what, about);
    case 55: d.special = true, door_answer(which, status | 0x20); break;
    default: door_answer(which, status);
  }
  door_raise(which, kDone);
}

void door_command(int which) {
  Door& d = doors[which];
  const uint32_t what = half(which, 0) & 63, about = half(which, 4) | uint32_t(half(which, 6)) << 16;
  const bool other = half(which, 0) >> 6 & 3;
  if (which == 0 && !(half(which, 2) & 1)) return card_command(which, what, about);
  if (which == 1 || other || what == 5 || what == 55 || what == 41 || (what == 8 && !(half(which, 0) & 0x800)))
    return door_raise(which, kDone | kLate);
  static constexpr uint8_t kAbout[16] = {0x40, 0x40, 0x96, 0xE9, 0x7F, 0xDB, 0xF6, 0xDF, 0x01, 0x59, 0x0F, 0x2A, 0x01, 0x26, 0x90, 0};
  const uint32_t status = uint32_t(d.state) << 9 | 0x100;
  switch (what) {
    case 0: d.state = 0; break;
    case 1: d.state = 1, door_answer(which, 0x80FF8080); break;
    case 2: d.state = 2, door_answer(which, kDiskName, 16); break;
    case 3: d.state = 3, door_answer(which, status); break;
    case 7: d.state = about >> 16 ? 4 : 3, door_answer(which, status); break;
    case 9: door_answer(which, kAbout, 16); break;
    case 10: door_answer(which, kDiskName, 16); break;
    case 12: d.reading = d.writing = false, d.data.clear(), d.state = 4, door_answer(which, status); break;
    case 17: case 18: case 24: case 25:
      door_answer(which, status), d.to_card = false;
      return door_sectors(which, what, about);
    default: door_answer(which, status);
  }
  door_raise(which, kDone);
}

uint32_t door_data(int which, int bytes) {
  Door& d = doors[which];
  uint32_t v = 0;
  for (int i = 0; i < bytes && !d.data.empty(); i += 2) v |= uint32_t(d.data.front()) << (8 * i), d.data.pop_front();
  if (d.reading && d.data.empty()) d.due = std::min(d.due, clock_now() + 64), cut_slice(running);
  return v;
}

uint32_t door_read(uint32_t at, int bytes) {
  const int which = at >= 0xA00;
  at &= 0x1FF;
  Door& d = doors[which];
  if (at == 0x30 || at == 0x10C) return door_data(which, bytes);
  if (bytes == 4) return door_read(at + 0x800 + uint32_t(which) * 0x200, 2) | door_read(at + 0x802 + uint32_t(which) * 0x200, 2) << 16;
  if (bytes == 1) return door_read((at & ~1u) + 0x800 + uint32_t(which) * 0x200, 2) >> (at & 1) * 8 & 0xFF;
  switch (at) {
    case 0x02: return (half(which, at) & 15) | (which ? 0x100 : 0x200);
    case 0x1C: return (d.raised & 0x31D) | 0x400 | (which ? 0x20 : card_there() ? 0xA0 : 0);
    case 0x1E: return (d.raised >> 16 & 0x837F) | 0x80 | (d.due != kNever && !d.reading && !d.writing ? 0x4000 : 0x2000);
    case 0x2C: return 0x2000;
    case 0x2E: return d.raised & kLate ? 1 : 0;
    case 0xD8: return (half(which, at) & 0x22) | 0x1010;
    case 0xE0: return (half(which, at) & 1) | 6;
    case 0x100:
      return (half(which, at) & 0x1802) | (by_words(which) && d.reading && !d.data.empty() && d.data.size() >= d.whole) << 8 | !(by_words(which) && d.writing && d.data.empty()) << 9;
  }
  return half(which, at);
}

void door_write(uint32_t at, uint32_t value, int bytes) {
  const int which = at >= 0xA00;
  at &= 0x1FF;
  Door& d = doors[which];
  if (at == 0x30 || at == 0x10C) {
    for (int i = 0; i < bytes; i += 2) d.data.push_back(uint16_t(value >> (8 * i)));
    if (d.writing && d.data.size() >= 256) door_empty(which), keep_going();
    return;
  }
  if (bytes == 4) {
    door_write(at + 0x800 + uint32_t(which) * 0x200, value & 0xFFFF, 2), door_write(at + 0x802 + uint32_t(which) * 0x200, value >> 16, 2);
    return;
  }
  if (bytes == 1) value = at & 1 ? (half(which, at & ~1u) & 0xFF) | value << 8 : (half(which, at) & 0xFF00) | value, at &= ~1u;
  if (at == 0x1C) d.raised &= value | 0xFFFF0000;
  else if (at == 0x1E) d.raised &= value << 16 | 0xFFFF;
  else if (at >= 0x0C && at < 0x1C) return;
  else half(which, at, value);
  if (at == 0x20 || at == 0x22) {  // what was waiting, now let through
    const uint32_t masked = half(which, 0x20) | uint32_t(half(which, 0x22)) << 16;
    if (d.raised & ~masked & 0x837F031D) raise2(which ? 1 << 10 : 1 << 8);
  }
  if (at == 0x00) d.raised &= ~0x807F0000u, d.due = clock_now() + 400, d.ended = false, cut_slice(running);
  if (at == 0xE0 && !(value & 1)) {
    d = {}, std::memset(&regs[1][0x80C + uint32_t(which) * 0x200], 0, 16);
    half(which, 8, 0), half(which, 0x28, 0x40EE);
  }
  if (at == 0x100 && value >> 10 & 1 && !d.writing) d.data.clear();
}

void door_run(int which, int64_t now) {
  Door& d = doors[which];
  if (d.due > now) return;
  d.due = kNever;
  if (d.ended) {
    d.ended = false;
    return door_raise(which, kEnd);
  }
  if (d.reading) door_fill(which), keep_going();
  else door_command(which);
}

// ---- the microphone's own door
std::deque<uint32_t> heard;
int64_t next_heard = kNever, next_look = kNever;  // when the next word is there; they are taken four at a time, or when asked for
bool too_many;
int heard_pace() {  // for a word: two samples, or one twice
  const int all = regs[1][0x701] >> 5 & 1 ? 33513982 / 47605 : 33513982 / 32728;
  return all * ((regs[1][0x600] >> 2 & 3) + 1) * (regs[1][0x600] & 3 ? 2 : 1);
}

void mic_control(uint16_t value) {
  const uint16_t before = uint16_t(reg(1, 0x600));
  // (the sound goes on by itself, so the first word is there sooner than the next. Some wait for it, and not for long)
  if (value & 0x1000 && !(before & 0x8000)) heard.clear(), too_many = false;
  reg(1, 0x600) = value & 0xE00F;
  if (!(value & 0x8000) || (value & 3) == 3) next_heard = next_look = kNever;
  else if (!(before & 0x8000)) next_heard = clock_now() + heard_pace() / 3, next_look = next_heard + heard_pace() * 3, cut_slice(running);
}

void mic_run(int64_t now) {
  const uint32_t how = regs[1][0x601] >> 5 & 3;
  for (; next_heard <= now; next_heard += heard_pace()) {
    if (heard.size() >= 16) {
      too_many = true;
      next_heard = next_look = kNever;
      break;
    }
    const uint32_t first = uint16_t(heard_at(next_heard - heard_pace() / 2)), second = regs[1][0x600] & 3 ? uint16_t(heard_at(next_heard)) : first;
    heard.push_back(first | second << 16);
    if ((heard.size() == 8 && how & 1) || (heard.size() == 16 && how == 2)) raise2(1 << 14);
  }
  if (next_look <= now) next_look = next_heard + heard_pace() * 3;
  if (heard.size() >= 8) ndma_start(Arm7, 12);
}

// ---- the cameras: a picture is taken some lines at a time. A large one takes longer than the screens' own. Unless told to
// turn it, a camera gives what a mirror would: so it is for the one that sees the player
int camera_left, camera_wait;  // lines still to come; until the next ones
int64_t camera_since = kNever; // when lines last went by
void camera_line(int line) {
  const int each = (regs[0][0x202] & 15) + 1;
  if (line == 0 && camera_left <= 0) {
    const auto& its = camera_memory[camera_used];
    const uint32_t kind = its[0x2104] == 7 ? 4 : 0;
    const auto size = [&](uint32_t at, int most, int other) {
      const int v = its[at + kind] << 8 | its[at + kind + 1];
      return v > 1 && v <= most ? v & ~1 : other;
    };
    CameraShape s{.wide = size(0x2703, 1600, 256), .high = size(0x2705, 1200, 192), .mirrored = !(its[kind ? 0x272E : 0x2718] & 1), .points = bool(regs[0][0x203] & 0x20)};
    s.some_wide = s.wide, s.some_high = s.high;
    if (regs[0][0x203] & 0x40) {  // only a part of it
      const uint32_t first = reg(0, 0x210), last = reg(0, 0x214);
      s.x = std::min(int(first & 0x3FE), s.wide - 2), s.y = std::min(int(first >> 16 & 511), s.high - 1);
      s.some_wide = std::clamp(int(last & 0x3FE) - s.x + 2, 2, s.wide - s.x), s.some_high = std::clamp(int(last >> 16 & 511) - s.y + 1, 1, s.high - s.y);
    }
    camera_begin(s);
    camera_left = s.some_high, camera_wait = 0;
  }
  if (camera_left > 0 && camera_wait-- <= 0) {
    camera_since = clock_now(), camera_left -= each, camera_wait = each - 1;
    ndma_start(Arm9, 11);
  }
  if (line == 200 && camera_left <= 0 && regs[0][0x203] & 8) raise(Arm9, 1 << 25);
}

// SHA-1 and RSA for the system's calls, where the game's memory is
std::vector<uint8_t> bytes_at(int core, uint32_t at, uint32_t n) {
  std::vector<uint8_t> all(std::min(n, 0x1000000u));
  for (size_t i = 0; i < all.size(); ++i) all[i] = uint8_t(ds_read8(core, at + uint32_t(i)));
  return all;
}
void bytes_to(int core, uint32_t at, std::span<const uint8_t> bytes) {
  for (size_t i = 0; i < bytes.size(); ++i) ds_write8(core, at + uint32_t(i), bytes[i]);
}

// a sum under way, as the system lays it: five words, how many bits, what is left over, how much that is
void load_sum(int core, uint32_t at, Sha1& s) {
  for (int i = 0; i < 5; ++i) s.words[i] = ds_read32(core, at + uint32_t(i) * 4);
  s.bits = ds_read32(core, at + 0x14) | uint64_t(ds_read32(core, at + 0x18)) << 32;
  s.rest_size = std::min(63u, ds_read32(core, at + 0x5C));
  for (uint32_t i = 0; i < s.rest_size; ++i) s.rest[i] = uint8_t(ds_read8(core, at + 0x1C + i));
}
void store_sum(int core, uint32_t at, const Sha1& s) {
  for (int i = 0; i < 5; ++i) ds_write32(core, at + uint32_t(i) * 4, s.words[i]);
  ds_write32(core, at + 0x14, uint32_t(s.bits)), ds_write32(core, at + 0x18, uint32_t(s.bits >> 32));
  bytes_to(core, at + 0x1C, std::span(s.rest).first(s.rest_size));
  ds_write32(core, at + 0x5C, s.rest_size);
}

// 0: failed. How many bytes came out, the leading zeros left out
uint32_t open_signature(int core, uint32_t from, uint32_t key, std::array<uint8_t, 128>& out) {
  const auto sealed = bytes_at(core, from, 128), with = bytes_at(core, key, 128);
  if (std::all_of(with.begin(), with.end(), [](uint8_t b) { return b == 0; }) || !(with[127] & 1)) return 0;
  power_of_65537(sealed.data(), with.data(), out.data());
  uint32_t zeros = 0;
  while (zeros < 128 && !out[zeros]) ++zeros;
  return 128 - zeros;
}

}  // namespace

// moves what one device has ready to who waits for it, until nothing does
void keep_going() {
  static bool going = false;
  if (going) return;
  going = true;
  for (bool moved = true; moved;) {
    moved = false;
    for (int which = 0; which < 2; ++which) {
      Door& d = doors[which];
      if (by_words(which) && ((d.reading && d.data.size() >= 2) || (d.writing && d.data.empty()))) moved |= ndma_start(Arm7, 8 + which);
      if (d.reading && d.data.empty()) door_fill(which), moved = true;
      if (d.ended && d.due == kNever) d.due = clock_now() + 64, cut_slice(running);
    }
    if (engine.working && engine.in.size() < size_t(engine.extra + engine.blocks) * 4) moved |= ndma_start(Arm7, 10);
    if (!engine.out.empty()) moved |= ndma_start(Arm7, 11);
  }
  going = false;
}

bool ndma_start(int core, int why) {
  bool moved = false;
  for (int n = 0; n < 4; ++n)
    if (Ndma& d = ndma[core][n]; d.on() && int(d.why()) == why) {
      if (core == Arm7 && why == 11 && engine.out.size() < block_words(d)) continue;
      ndma_block(core, n), moved = true;
      if (core == Arm7 && why >= 8) break;  // what they wait for is of one of them
    }
  return moved;
}

int64_t dsi_next() { return std::min({doors[0].due, doors[1].due, next_look, dsp_next()}); }
void dsi_run(int64_t now) { door_run(0, now), door_run(1, now), mic_run(now), dsp_run(now); }
uint32_t dsi_sound() { return dsi ? reg(1, 0x700) : 0x8008; }

void dsi_line(int line) {
  if (line == 192) ndma_start(Arm9, 6), ndma_start(Arm7, 6);
  if (!(regs[0][0x203] & 0x80)) return;
  camera_line(line);
}

int looks_through() { return dsi && camera_since != kNever && clock_now() - camera_since < 33513982 ? 2 - camera_used : 0; }

bool dsi_bytes_in_video() { return reg(0, 8) >> 13 & 1; }

bool dsi_has(uint32_t at) { return (at >= 0x4000 && at < 0x5000) || (at >= 0x218 && at < 0x220); }

uint32_t dsi_read(int core, uint32_t at, int bytes) {
  const uint32_t mask = bytes == 4 ? ~0u : (1u << (bytes * 8)) - 1;
  if (at < 0x4000) {
    if (core == Arm9) return 0;
    return (at < 0x21C ? interrupts[1].enabled2 : interrupts[1].raised2) >> (at & 3) * 8 & mask;
  }
  at &= 0xFFF;
  if (at < 0x100) {
    if (!(reg(core, 8) >> 31)) return 0;
    if (at >= 0x40 && at < 0x54) {
      uint32_t v = 0;
      std::memcpy(&v, slots + at - 0x40, size_t(std::min<int>(bytes, int(0x54 - at))));
      return v;
    }
  } else if (at < 0x200) {
    const uint32_t a = at - 0x100;
    if (a < 4) return ndma_all[core] >> (a & 3) * 8 & mask;
    return a >= 0x74 ? 0 : ndma[core][(a - 4) / 28].regs[(a - 4) % 28 / 4] >> (a & 3) * 8 & mask;
  } else if (core == Arm9) {
    if (at == 0x204) return camera_next(regs[0][0x203] & 0x20) & mask;
    if (at >= 0x300 && at < 0x340) {
      if (bytes == 1) return dsp_read(at & 0x3E) >> (at & 1) * 8 & 0xFF;
      const uint32_t low = dsp_read(at & 0x3E);
      return bytes == 4 ? low | uint32_t(dsp_read((at & 0x3E) + 2)) << 16 : low;
    }
  } else {
    if (at >= 0x400 && at < 0x500) return bytes == 4 ? engine_read(at) : engine_read(at & ~3u) >> (at & 3) * 8 & mask;
    if (at >= 0x600 && at < 0x608) mic_run(clock_now());
    if (at >= 0x600 && at < 0x604) {
      const uint32_t v = reg(1, 0x600) | heard.empty() << 8 | (heard.size() >= 8) << 9 | (heard.size() >= 16) << 10 | uint32_t(too_many) << 11;
      return v >> (at & 3) * 8 & mask;
    }
    if (at >= 0x604 && at < 0x608) {
      if (heard.empty()) return 0;
      const uint32_t v = heard.front();
      if (bytes == 4 || at & 2) heard.pop_front();
      return v >> (at & 3) * 8 & mask;
    }
    if (at >= 0x800 && at < 0xC00) return door_read(at, bytes);
  }
  uint32_t v = 0;
  std::memcpy(&v, &regs[core][at], size_t(bytes));
  return v;
}

void dsi_write(int core, uint32_t at, uint32_t value, int bytes) {
  if (at < 0x4000) {
    if (core == Arm9) return;
    const uint32_t shift = (at & 3) * 8, mask = (bytes == 4 ? ~0u : (1u << (bytes * 8)) - 1) << shift;
    if (at < 0x21C) interrupts[1].enabled2 = ((interrupts[1].enabled2 & ~mask) | (value << shift & mask)) & 0x7FF7, raise2(0);
    else interrupts[1].raised2 &= ~(value << shift & mask);
    return;
  }
  at &= 0xFFF;
  if (at < 0x100) return settings_write(core, at, value, bytes);
  if (at < 0x200) return ndma_write(core, at - 0x100, value, bytes);
  if (core == Arm7) {
    if (at >= 0x400 && at < 0x500) return engine_write(at, value, bytes);
    if (at >= 0x800 && at < 0xC00) return door_write(at, value, bytes);
    if (at >= 0x600 && at < 0x604) {
      uint32_t whole = reg(1, 0x600);
      std::memcpy(reinterpret_cast<uint8_t*>(&whole) + (at & 3), &value, size_t(bytes));
      return mic_control(uint16_t(whole));
    }
    if (at >= 0xD00 && at < 0xD10) return;
  }
  if (core == Arm9 && at >= 0x300 && at < 0x340) {
    if (bytes == 1) return;
    dsp_write(at & 0x3E, uint16_t(value));
    if (bytes == 4) dsp_write((at & 0x3E) + 2, uint16_t(value >> 16));
    return;
  }
  if (at + uint32_t(bytes) > 0x1000) return;
  if (core == Arm9 && at == 0x202 && regs[0][0x203] & 0x80 && value & 0x8000) value = (value & ~0x600Fu) | (uint32_t(regs[0][0x202] | regs[0][0x203] << 8) & 0x600F);
  if (core == Arm9 && at == 0x202) {
    if (value & 0x20) camera_flush();
    if (value & 0x20 || (value & 0x8000 && !(regs[0][0x203] & 0x80))) camera_left = 0;  // from the next picture on
    value &= ~0x20u;
  }
  std::memcpy(&regs[core][at], &value, size_t(bytes));
  if (core == Arm7 && at >= 0x700 && at < 0x704) dsp_audio(regs[1][0x701] >> 5 & 1);
  if (core == Arm7 && at <= 0x501 && at + uint32_t(bytes) > 0x501 && regs[1][0x501] & 0x80) wires_write(regs[1][0x501]);
  if (core == Arm7 && at == 0xC00) regs[1][0xC00] = 0xD7;  // what comes in: nothing is plugged, no button is down
}

bool dsi_call(int core) {
  DsCore& d = ds_core[core];
  const uint32_t* r = d.cpu.R;
  const uint32_t number = ds_read8(core, r[15] - 2) & 63;
  uint32_t result = 1, work = 100;
  switch (number) {
    case 0x20: {
      const uint32_t start = (r[1] + 3) & ~3u, end = (r[1] + r[2]) & ~3u;
      ds_write32(core, r[0], start), ds_write32(core, r[0] + 4, end), ds_write32(core, r[0] + 8, end - start);
      result = r[0];
      break;
    }
    case 0x21: case 0x22: case 0x23: {
      std::array<uint8_t, 128> out;
      const bool raw = number == 0x21;
      const uint32_t to = raw ? ds_read32(core, r[1]) : r[1], from = raw ? ds_read32(core, r[1] + 4) : r[2], key = raw ? ds_read32(core, r[1] + 8) : r[3];
      const uint32_t size = open_signature(core, from, key, out);
      work = 400000, result = size != 0;
      std::span<const uint8_t> what = std::span(out).last(size);
      if (raw) ds_write32(core, r[2], size);
      else if (result) {
        // 01, at least eight FF, 00, then what was signed
        size_t at = 1;
        while (at < what.size() && what[at] == 0xFF) ++at;
        if (what[0] != 1 || at < 9 || at >= what.size() || what[at]) result = 0;
        else what = what.subspan(at + 1);
        if (result && number == 0x23) {
          if (what.size() < 35 || what[0] != 0x30 || what[2] != 0x30 || what[what.size() - 22] != 4 || what[what.size() - 21] != 20) result = 0;
          else what = what.last(20);
        }
      }
      if (result) bytes_to(core, to, what);
      break;
    }
    case 0x24: {
      store_sum(core, r[0], Sha1());
      if (!ds_read32(core, r[0] + 0x60)) ds_write32(core, r[0] + 0x60, 1);
      break;
    }
    case 0x25: case 0x26: {
      Sha1 s;
      load_sum(core, number == 0x25 ? r[0] : r[1], s);
      if (number == 0x25) s.add(bytes_at(core, r[1], r[2])), store_sum(core, r[0], s), work += r[2] * 16;
      else {
        std::array<uint8_t, 20> sum;
        Sha1 over = s;
        over.finish(sum.data());
        for (int i = 0; i < 5; ++i) ds_write32(core, r[1] + uint32_t(i) * 4, over.words[i]);
        ds_write32(core, r[1] + 0x5C, 0);
        bytes_to(core, r[0], sum), work += 1500;
      }
      break;
    }
    case 0x27: {
      std::array<uint8_t, 20> sum;
      sha1(bytes_at(core, r[1], r[2]), sum.data());
      bytes_to(core, r[0], sum), work += 1500 + r[2] * 16;
      break;
    }
    case 0x28: result = r[0] && r[1] && bytes_at(core, r[0], 20) == bytes_at(core, r[1], 20); break;
    case 0x29: {
      if (!r[0]) break;
      if (!r[2] && r[3]) {
        result = 0;
        break;
      }
      Sha1 s;
      s.add(bytes_at(core, r[2], r[3]));
      uint8_t first[20], second[20];
      s.finish(first);
      for (uint32_t to = r[0], left = r[1]; left;) {
        for (int i = 19; i >= 0 && ++first[i] == 1; --i) {}
        s.add(first), s.finish(second);
        const uint32_t n = std::min(20u, left);
        bytes_to(core, to, std::span(second).first(n)), to += n, left -= n, work += 1500;
      }
      break;
    }
    default: return false;
  }
  d.cpu.R[0] = result;
  d.left -= work;
  return true;
}

void dsi_reset(const Rom& rom) {
  const uint8_t* header = rom.file.data();
  download = header[0x234] != 0;
  std::memset(regs, 0, sizeof regs);
  for (auto& c : ndma)
    for (Ndma& d : c) d = {};
  ndma_all[0] = ndma_all[1] = 0;
  engine.in.clear(), engine.out.clear(), engine.working = engine.last = false, engine.extra = engine.blocks = 0;
  engine.now.set_key(&regs[1][0x440]);
  for (int i = 0; i < 2; ++i) {
    doors[i] = {};
    half(i, 0x20, 0x031D), half(i, 0x22, 0x8B7F), half(i, 0x26, 0x200), half(i, 0x28, 0x40EE), half(i, 0xE0, 7);
    half(i, 0x38, 0xC007), half(i, 0xFC, 0xFF), half(i, 0xFE, 0xFF);
  }
  heard.clear(), next_heard = next_look = kNever, too_many = false;
  wires_reset(), dsp_reset(), card_reset(), camera_reset();
  camera_used = 0, camera_left = 0, camera_since = kNever;
  nand_reset(rom);

  // as the system leaves them, some of it told by the game's header
  reg(0, 0) = 1, reg(1, 0) = 0x501;
  reg(0, 4) = 0x84, reg(1, 4) = 0x187;
  reg(0, 8) = 0x8307F100;
  constexpr uint32_t kTold = 1u << 0 | 1u << 1 | 1u << 2 | 1u << 10 | 1u << 18 | 1u << 31;
  reg(1, 8) = (0x13FBFB06 & ~kTold) | (word(header + 0x1B8) & kTold);
  regs[0][0x10] = regs[1][0x10] = download ? 0x11 : 0x18;
  put(&regs[1][0x12], 0x1988, 2), put(&regs[1][0x14], 0x264C, 2);
  std::memcpy(slots, header + 0x180, 20);
  std::memcpy(&regs[0][0x54], header + 0x194, 12), std::memcpy(&regs[1][0x54], header + 0x1A0, 12);
  for (int c = 0; c < 2; ++c) std::memcpy(&regs[c][0x60], header + 0x1AC, 3);
  put(&regs[1][0x700], 0x8008, 2);
  regs[1][0xC00] = 0xD7, regs[1][0xC01] = 0x80;
  next_fast = processors[0].fast = 0;
}

void dsi_boot(const Rom& rom) {
  show_shared();
  const uint8_t* header = rom.file.data();
  const auto at = [](uint32_t address) { return const_cast<uint8_t*>(code_at(Arm7, address)); };
  const auto copy = [&](uint32_t to, const uint8_t* from, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) *at(to + i) = from[i];
  };
  const auto number = [&](uint32_t to, uint32_t v, uint32_t n) { copy(to, reinterpret_cast<uint8_t*>(&v), n); };
  // the calls that move: one that unpacks from anywhere has other numbers, and there are no others
  for (const uint32_t bios : {kBios9 + 0x138, kBios7 + 0x10B0}) {
    uint8_t* table = memory + bios;
    for (int to : {1, 2, 0x19}) std::memcpy(table + to * 4, table + 0x12 * 4, 4);
    std::memcpy(table + 0x12 * 4, table + 0x0A * 4, 4);
  }

  copy(0x02FFC000, header, 0x1000), copy(0x02FFE000, header, 0x1000);
  copy(0x02FFFA80, header, 0x160), copy(0x02FFFE00, header, 0x160);
  if (!download) number(0x02FFFC00, kDsiChip, 4);
  number(0x02FFFC40, download ? 3 : 1, 2);
  const uint8_t* player = player_settings();
  copy(0x02FFFC80, player, 0x70);

  // where the console is from: where the game is for. Region, languages, country
  static constexpr struct { uint8_t languages, country; } kPlaces[6] = {{0x01, 1}, {0x26, 49}, {0x3E, 110}, {0x02, 65}, {0x40, 160}, {0x80, 136}};
  uint32_t of = word(header + 0x1B0) & 63;
  const int region = of & 2 || !of ? 1 : of & 4 ? 2 : std::countr_zero(of);
  number(0x02FFFD68, kPlaces[region].languages, 4), number(0x02FFFD70, uint32_t(region), 1);
  copy(0x02FFFD71, reinterpret_cast<const uint8_t*>("TW000000000"), 11), number(0x02FFFD7F, 0x3C, 1);
  uint8_t settings[0x128];
  console_settings(settings, kPlaces[region].country, kPlaces[region].languages, player);
  copy(0x02000400, settings, sizeof settings);
  number(0x020005E0, 1, 1), number(0x020005E4, 0x500400, 4), number(0x020005E8, 0x500000, 4), number(0x020005EC, 0x02E000, 4);
  number(0x02FFFDF0, reg(1, 8), 4), number(0x02FFFDF4, 0xF0C4, 2), number(0x02FFFDFA, 0x0180, 2), number(0x02FFFDFC, 0x02000400, 4);
  number(0x0380FFC4, reg(1, 8), 4);

  // the disk, as it was found
  copy(0x02FFD7B0, reinterpret_cast<const uint8_t*>("00000004"), 8), number(0x02FFD7B9, uint32_t("JEPACK"[region]), 1);
  copy(0x02FFD7BC, kDiskName, 16);
  static constexpr uint8_t kDisk[52] = {0x40, 0x40, 0x96, 0xE9, 0x7F, 0xDB, 0xF6, 0xDF, 0x01, 0x59, 0x0F, 0x2A, 0x01, 0x26, 0x90, 0,
                                        0x80, 0x80, 0xFF, 0x80, 0, 4, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                        0, 9, 0, 0, 0, 1, 0xE0, 0x40, 0, 0, 1, 0};
  copy(0x02FFD7CC, kDisk, sizeof kDisk);
  // the games on it: this one
  number(0x02FFD800, 1, 1);
  for (uint32_t list : {0x02FFD810u, 0x02FFD820u, 0x02FFD830u, 0x02FFD840u}) number(list, 1, 1);
  copy(0x02FFD850, header + 0x230, 8);
  if (const uint32_t list = word(header + 0x1D4); list >> 24 == 2 || list >> 24 == 3) {
    std::array<uint8_t, 0x400> all;
    device_list(rom, all.data());
    copy(list, all.data(), 0x400);
  }
}

}  // namespace ds
