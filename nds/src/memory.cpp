// Where everything lies for each processor.
#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "bios.h"
#include "ds.hpp"

namespace ds {

alignas(4096) uint8_t memory[kAll];
Views views;
Cp15 cp15;
uint32_t code_version = 1, texture_version = 1;

namespace {

constexpr uint32_t kPages = 1u << 20;
uint8_t* tables[2][2][kPages];  // [core][0: read, 1: write]

uint8_t code_marks[kAll / 16];      // 1: code that was run lies in these 16 bytes
uint16_t code_pages[kAll / 4096];   // how many of those a page has

constexpr uint32_t kBankAt[9] = {0, 0x20000, 0x40000, 0x60000, 0x80000, 0x90000, 0x94000, 0x98000, 0xA0000};
constexpr uint32_t kBankSize[9] = {0x20000, 0x20000, 0x20000, 0x20000, 0x10000, 0x4000, 0x4000, 0x8000, 0x4000};
uint8_t bank_control[9];
int32_t for_arm7[2];
uint8_t shared_control;
int32_t new_shared[2][512];  // by 32 KB from 0x03000000: where one of the DSi's new blocks shows, or -1

uint32_t main_at(uint32_t address) {
  if (!dsi) return kMain + (address & 0x3FFFFF);
  const uint32_t at = address & 0xFFFFFF;
  return at < 0x400000 ? kMain + at : kMore + at - 0x400000;
}

struct Place {
  int32_t at;  // in `memory`, or -1
  bool writable;
};

int32_t video_place(uint32_t address) {
  const uint32_t a = address & 0xFFFFFF, slot = a >> 14;
  int32_t base = -1;
  if (a >= 0x800000) {
    const uint32_t in = a & 0xFFFFF;
    for (int b = 0; b < 9; ++b)
      if (in - kBankAt[b] < kBankSize[b] && (bank_control[b] & 0x87) == 0x80) return int32_t(kVram + in);
    return -1;
  }
  switch (a >> 21) {
    case 0: base = views.background[0][slot & 31]; break;
    case 1: base = views.background[1][slot & 7]; break;
    case 2: base = views.sprites[0][slot & 15]; break;
    case 3: base = views.sprites[1][slot & 7]; break;
  }
  return base < 0 ? -1 : base + int32_t(a & 0x3FFF);
}

Place place(int core, uint32_t address, bool tightly_coupled = true) {
  const uint32_t region = address >> 24;
  if (core == Arm9) {
    if (tightly_coupled) {
      if (cp15.control & 1 << 18 && address < 512ull << (cp15.itcm >> 1 & 31)) return {int32_t(kItcm + (address & 0x7FFF)), true};
      const uint32_t base = cp15.dtcm & 0xFFFFF000;
      if (cp15.control & 1 << 16 && address >= base && address - base < 512ull << (cp15.dtcm >> 1 & 31))
        return {int32_t(kDtcm + ((address - base) & 0x3FFF)), true};
    }
    if (region == 2 || (region == 12 && dsi)) return {int32_t(main_at(address)), true};
    if (region == 3) {
      if (const int32_t at = new_shared[0][address >> 15 & 511]; at >= 0) return {at + int32_t(address & 0x7FFF), at != int32_t(kNothing)};
      if (shared_control == 0) return {int32_t(kShared + (address & 0x7FFF)), true};
      if (shared_control == 3) return {-1, false};
      return {int32_t(kShared + (address & 0x3FFF) + (shared_control == 1 ? 0x4000 : 0)), true};
    }
    if (region == 6) return {video_place(address), true};
    if (address >= 0xFFFF0000 && address < 0xFFFF1000) return {int32_t(kBios9 + (address & 0xFFF)), false};
    return {-1, false};
  }
  if (address < 0x4000) return {int32_t(kBios7 + address), false};
  if (region == 2 || (region == 12 && dsi)) return {int32_t(main_at(address)), true};
  if (region == 3) {
    if (const int32_t at = new_shared[1][address >> 15 & 511]; at >= 0) return {at + int32_t(address & 0x7FFF), at != int32_t(kNothing)};
    if (address >= 0x03800000 || shared_control == 0) return {int32_t(kWram7 + (address & 0xFFFF)), true};
    if (shared_control == 3) return {int32_t(kShared + (address & 0x7FFF)), true};
    return {int32_t(kShared + (address & 0x3FFF) + (shared_control == 2 ? 0x4000 : 0)), true};
  }
  if (region == 6) {
    const int32_t base = for_arm7[address >> 17 & 1];
    return {base < 0 ? -1 : base + int32_t(address & 0x1FFFF), true};
  }
  return {-1, false};
}

void map_page(int core, uint32_t page) {
  const Place p = place(core, page << 12);
  tables[core][0][page] = p.at < 0 ? nullptr : memory + p.at;
  tables[core][1][page] = p.at < 0 || !p.writable || code_pages[p.at >> 12] ? nullptr : memory + p.at;
}
void map_range(int core, uint32_t start, uint32_t end) {
  for (uint32_t p = start >> 12; p < end >> 12; ++p) map_page(core, p);
}
// every place a page of `memory` shows at
void map_again(uint32_t page) {
  const uint32_t at = page << 12;
  if (dsi && (at < kShared || (at >= kMore && at < kNew)))
    for (uint32_t a : {0x02000000u, 0x0C000000u}) a += at < kShared ? at : at - kMore + 0x400000, map_page(0, a >> 12), map_page(1, a >> 12);
  else if (at >= kNew) map_range(0, 0x03000000, 0x04000000), map_range(1, 0x03000000, 0x04000000);
  else if (at < kShared)
    for (uint32_t a = 0x02000000 + at; a < 0x03000000; a += 0x400000) map_page(0, a >> 12), map_page(1, a >> 12);
  else if (at < kItcm) map_range(0, 0x03000000, 0x04000000), map_range(1, 0x03000000, 0x04000000);
  else if (at < kDtcm) map_range(0, 0, 0x02000000);
  else if (at >= kVram && at < kBios9) map_range(0, 0x06000000, 0x07000000), map_range(1, 0x06000000, 0x07000000);
}

// the code that lay here is no longer what it was
void code_written(uint32_t at, uint32_t bytes) {
  bool was = false;
  for (uint32_t i = at >> 4; i <= (at + bytes - 1) >> 4; ++i)
    if (code_marks[i]) {
      code_marks[i] = 0, was = true;
      if (--code_pages[i >> 8] == 0) map_again(i >> 8);
    }
  if (!was) return;
  ++code_version;
  if (running >= 0) ds_core[running].unwind = ds_core[running].fell = 1;
}

template <class T>
T get(uint32_t at) {
  T v;
  std::memcpy(&v, memory + at, sizeof v);
  return v;
}
template <class T>
void put(uint32_t at, T v) {
  std::memcpy(memory + at, &v, sizeof v);
}

uint32_t cartridge(int bytes) { return bytes == 4 ? 0xFFFFFFFF : bytes == 2 ? 0xFFFF : 0xFF; }

template <class T>
uint32_t slow_read(int core, uint32_t address, bool tightly_coupled = true) {
  address &= ~uint32_t(sizeof(T) - 1);
  if (const Place p = place(core, address, tightly_coupled); p.at >= 0) return get<T>(uint32_t(p.at));
  switch (address >> 24) {
    case 4: return io_read(core, address, sizeof(T));
    case 5: return core == Arm9 ? get<T>(kPalette + (address & 0x7FF)) : 0;
    case 7: return core == Arm9 ? get<T>(kOam + (address & 0x7FF)) : 0;
    case 8: case 9: case 10: return cartridge(sizeof(T));
  }
  return 0;
}

template <class T>
void slow_write(int core, uint32_t address, uint32_t value, bool tightly_coupled = true) {
  address &= ~uint32_t(sizeof(T) - 1);
  const uint32_t region = address >> 24;
  if (region == 4) return io_write(core, address, value, sizeof(T));
  // the ARM9 cannot write single bytes to what is drawn from
  if (sizeof(T) == 1 && core == Arm9 && region >= 5 && region <= 7 && !(region == 6 && dsi && dsi_bytes_in_video())) return;
  if (const Place p = place(core, address, tightly_coupled); p.at >= 0) {
    if (!p.writable) return;
    const T now = T(value);
    if (code_pages[p.at >> 12] && get<T>(uint32_t(p.at)) != now) code_written(uint32_t(p.at), sizeof(T));
    put<T>(uint32_t(p.at), now);
  } else if (core == Arm9 && region == 5) put<T>(kPalette + (address & 0x7FF), T(value));
  else if (core == Arm9 && region == 7) put<T>(kOam + (address & 0x7FF), T(value));
}

}  // namespace

const uint8_t* code_at(int core, uint32_t address) {
  const Place p = place(core, address);
  return p.at < 0 ? nullptr : memory + p.at;
}

void mark_code(int core, uint32_t start, uint32_t end) {
  for (uint32_t a = start & ~15u; a < end; a += 16) {
    const int32_t at = place(core, a).at;
    if (at < 0 || (uint32_t(at) >= kBios9 && uint32_t(at) < kMore) || code_marks[at >> 4]) continue;
    code_marks[at >> 4] = 1;
    if (code_pages[at >> 12]++ == 0) map_again(uint32_t(at) >> 12);
  }
}

void map_everything() {
  for (int core = 0; core < 2; ++core) {
    ds_core[core].read = tables[core][0], ds_core[core].write = tables[core][1];
    map_range(core, 0, 0x08000000);
    map_range(core, 0x0C000000, 0x0D000000);
  }
  map_range(0, 0xFFFF0000, 0xFFFFF000);
}

void map_shared(uint8_t control) {
  if ((control & 3) == shared_control) return;
  shared_control = control & 3, ++code_version;
  map_range(0, 0x03000000, 0x04000000), map_range(1, 0x03000000, 0x04000000);
}

void map_new_shared(const uint8_t* slots, const uint32_t (*windows)[3]) {
  std::memset(new_shared, -1, sizeof new_shared);
  for (int core = 0; core < 2; ++core)
    for (int block = 2; block >= 0; --block) {  // the first has the last word
      const uint32_t w = windows[core][block], pages = block ? 1 : 2;  // the first goes by 64 KB
      const uint32_t start = block ? w >> 3 & 511 : (w >> 4 & 255) * 2, end = block ? w >> 19 & 1023 : (w >> 20 & 511) * 2;
      const uint32_t size = w >> 12 & 3, shown = block ? 1u << size : size < 2 ? 1 : size * 2 - 2;
      const uint8_t* its = slots + block * 8 - (block ? 4 : 0);
      for (uint32_t p = start; p < end && p < 512; ++p) {
        int32_t& at = new_shared[core][p] = int32_t(kNothing);
        for (uint32_t s = 0; s < (block ? 8u : 4u); ++s)
          if (its[s] & 0x80 && (its[s] & (block ? 3 : 1)) == core && uint32_t(its[s] >> 2 & (block ? 7 : 3)) == (p / pages & (shown - 1))) {
            at = int32_t(kNew + uint32_t(block) * 0x40000 + s * pages * 0x8000 + p % pages * 0x8000);
            break;
          }
      }
    }
  ++code_version;
  map_range(0, 0x03000000, 0x04000000), map_range(1, 0x03000000, 0x04000000);
  if (running >= 0) ds_core[running].unwind = ds_core[running].fell = 1;
}

void map_video(int bank, uint8_t control) {
  if (bank_control[bank] == control) return;
  if ((bank_control[bank] & 0x87) == 0x83 || (control & 0x87) == 0x83) ++texture_version;
  bank_control[bank] = control, ++code_version;
  views.textures.fill(-1), views.texture_palettes.fill(-1);
  for (int e = 0; e < 2; ++e) {
    views.background[e].fill(-1), views.sprites[e].fill(-1), views.background_palettes[e].fill(-1);
    views.sprite_palettes[e] = for_arm7[e] = -1;
  }
  for (int b = 8; b >= 0; --b) {
    if (!(bank_control[b] & 0x80)) continue;
    const int use = bank_control[b] & 7, slot = bank_control[b] >> 3 & 3;
    const int32_t at = int32_t(kVram + kBankAt[b]);
    const auto show = [&](auto& where, uint32_t offset) {
      for (uint32_t i = 0; i < kBankSize[b] >> 14; ++i)
        if ((offset >> 14) + i < where.size()) where[(offset >> 14) + i] = at + int32_t(i << 14);
    };
    // the small banks do not look at every line of the address: they are seen again further on, where nothing else is
    const auto again = [&](auto& where, uint32_t offset) {
      for (uint32_t i = 0; i < kBankSize[b] >> 14; ++i)
        if (int32_t& its = where[(offset >> 14) + i]; its < 0) its = at + int32_t(i << 14);
    };
    const uint32_t small = uint32_t((slot & 1) * 0x4000 + (slot >> 1) * 0x10000);
    if (use == 3 && b <= 3) views.textures[size_t(slot)] = at;
    if (use == 3 && b == 4)
      for (size_t i = 0; i < 4; ++i) views.texture_palettes[i] = at + int32_t(i << 14);
    if (use == 3 && (b == 5 || b == 6)) views.texture_palettes[size_t((slot & 1) + (slot >> 1) * 4)] = at;
    if (b <= 3) {
      if (use == 1) show(views.background[0], uint32_t(slot) * 0x20000);
      if (use == 2 && b <= 1) show(views.sprites[0], uint32_t(slot & 1) * 0x20000);
      if (use == 2 && b >= 2) for_arm7[slot & 1] = at;
      if (use == 4 && b == 2) show(views.background[1], 0);
      if (use == 4 && b == 3) show(views.sprites[1], 0);
    } else if (b <= 6) {
      if (use == 1) show(views.background[0], b == 4 ? 0 : small);
      if (use == 2) show(views.sprites[0], b == 4 ? 0 : small);
      if (use == 1 && b >= 5) again(views.background[0], small + 0x8000);
      if (use == 2 && b >= 5) again(views.sprites[0], small + 0x8000);
      if (use == 4 && b == 4) views.background_palettes[0] = {at, at + 0x4000};
      if (use == 4 && b >= 5) views.background_palettes[0][size_t(slot & 1)] = at;
      if (use == 5 && b >= 5) views.sprite_palettes[0] = at;
    } else if (b == 7) {
      if (use == 1) show(views.background[1], 0), again(views.background[1], 0x10000);
      if (use == 2) views.background_palettes[1] = {at, at + 0x4000};
    } else {
      if (use == 1)
        for (uint32_t to : {0x8000u, 0xC000u, 0x18000u, 0x1C000u}) to == 0x8000 ? show(views.background[1], to) : again(views.background[1], to);
      if (use == 2)
        for (uint32_t to = 0; to < 0x20000; to += 0x4000) to ? again(views.sprites[1], to) : show(views.sprites[1], to);
      if (use == 3) views.sprite_palettes[1] = at;
    }
  }
  map_range(0, 0x06000000, 0x07000000), map_range(1, 0x06000000, 0x07000000);
}

void memory_reset() {
  static bool all = false;  // the DSi's part was used
  const uint32_t used = dsi || all ? kAll : kMemory;
  all = dsi;
  std::memset(memory, 0, used);
  std::memset(code_marks, 0, used / 16);
  std::memset(code_pages, 0, used / 4096 * sizeof code_pages[0]);
  std::memset(new_shared, -1, sizeof new_shared);
  std::memcpy(memory + kBios9, bios_arm9, sizeof bios_arm9);
  std::memcpy(memory + kBios7, bios_arm7, sizeof bios_arm7);
  // the real ones that halt and sleep leave every register as it was, and there are programs that count on it
  constexpr uint32_t kHalt[3] = {0xE3A0C301, 0xE3A04080, 0xE5CC4301}, kSleep[3] = {0xE3A0C301, 0xE3A040C0, 0xE5CC4301};
  std::memcpy(memory + kBios7 + 0x114C, kHalt, 12), std::memcpy(memory + kBios7 + 0x11BC, kSleep, 12);
  cp15 = {};
  shared_control = 0;
  std::memset(bank_control, 0, sizeof bank_control);
  bank_control[0] = 1;
  map_video(0, 0);
  ++code_version;
  map_everything();
}

uint32_t dma_read(int core, uint32_t address, bool word) {
  return word ? slow_read<uint32_t>(core, address, false) : slow_read<uint16_t>(core, address, false);
}
void dma_write(int core, uint32_t address, uint32_t value, bool word) {
  word ? slow_write<uint32_t>(core, address, value, false) : slow_write<uint16_t>(core, address, value, false);
}

void copy_words(int core, uint32_t from, uint32_t to, uint32_t count) {
  while (count) {
    const Place p = place(core, from, false), q = place(core, to, false);
    const uint32_t most = std::min({count, (0x1000 - (from & 0xFFF)) / 4, (0x1000 - (to & 0xFFF)) / 4});
    if (p.at >= 0 && q.at >= 0 && q.writable && !code_pages[q.at >> 12] && uint32_t(std::abs(p.at - q.at)) >= most * 4) {
      std::memcpy(memory + q.at, memory + p.at, most * 4);
      from += most * 4, to += most * 4, count -= most;
    } else dma_write(core, to, dma_read(core, from, true), true), from += 4, to += 4, --count;
  }
}

}  // namespace ds

using namespace ds;
extern "C" {
uint32_t ds_read8(int core, uint32_t a) { return slow_read<uint8_t>(core, a); }
uint32_t ds_read16(int core, uint32_t a) { return slow_read<uint16_t>(core, a); }
uint32_t ds_read32(int core, uint32_t a) { return slow_read<uint32_t>(core, a); }
void ds_write8(int core, uint32_t a, uint32_t v) { slow_write<uint8_t>(core, a, v); }
void ds_write16(int core, uint32_t a, uint32_t v) { slow_write<uint16_t>(core, a, v); }
void ds_write32(int core, uint32_t a, uint32_t v) { slow_write<uint32_t>(core, a, v); }

uint32_t ds_cp15_read(int core, uint32_t cp, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2) {
  if (core != Arm9 || cp != 15 || op1) return 0;
  if (crn == 0) return op2 == 1 ? 0x0F0D2112 : op2 == 2 ? 0x00140180 : 0x41059461;
  if (crn == 1) return cp15.control;
  if (crn == 9 && crm == 1) return op2 ? cp15.itcm : cp15.dtcm;
  return cp15.other[(crn << 4 | crm) & 255];
}

void ds_cp15_write(int core, uint32_t cp, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2, uint32_t value) {
  if (core != Arm9 || cp != 15 || op1) return;
  if ((crn == 7 && crm == 0 && op2 == 4) || (crn == 7 && crm == 8 && op2 == 2)) {  // wait for an interrupt
    processors[core].halted = true;
    ds_core[core].unwind = ds_core[core].fell = 1;
    return;
  }
  const auto tightly_coupled = [&](uint32_t& what) {
    if (what == value) return;
    what = value, ++code_version;
    ds_core[core].unwind = ds_core[core].fell = 1;
    map_range(0, 0, 0x08000000), map_range(0, 0x08000000, 0x10000000);
  };
  if (crn == 1) tightly_coupled(cp15.control);
  else if (crn == 9 && crm == 1) tightly_coupled(op2 ? cp15.itcm : cp15.dtcm);
  else if (crn != 7) cp15.other[(crn << 4 | crm) & 255] = value;
}
}
