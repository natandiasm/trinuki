// The clock and what hangs from it: lines, interrupts, timers, DMA, the mail between the processors, the buttons.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>

#include "ds.hpp"

namespace ds {

Interrupts interrupts[2];
uint16_t io[2][0x1080 / 2];
std::array<uint16_t, 256> sent_line;
uint32_t power;

namespace {

// 33.513982 MHz; the ARM9 goes at twice that
constexpr int64_t kLine = 2130, kBlankAt = 1608, kSlice = 64;
constexpr int kLines = 263;

enum : uint32_t { kVBlank = 1, kHBlank = 2, kVCount = 4, kTimer = 8, kDma = 0x100, kKeys = 0x1000, kSync = 1 << 16, kSent = 1 << 17, kGot = 1 << 18, kCard = 1 << 19, kCommands = 1 << 21, kOpened = 1 << 22, kSpi = 1 << 23 };

int64_t now;
int line;
bool in_blank;
uint32_t buttons;
bool closed;
uint16_t display_status[2];

struct Timer {
  uint16_t reload = 0, control = 0, value = 0;
  int64_t since = 0;
  bool counts() const { return (control & 0x84) == 0x80; }  // on, and by the clock
  int shift() const { return (control & 3) ? 4 + 2 * (control & 3) : 0; }
  int64_t overflow() const { return since + ((0x10000 - int64_t(value)) << shift()); }
};
Timer timers[2][4];

struct Mail {  // from this processor to the other
  uint32_t words[16];
  int first = 0, count = 0;
  uint32_t last = 0;
} mail[2];
uint16_t mail_control[2], sync_out[2], sync_control[2];

struct Dma {
  uint32_t from = 0, to = 0, control = 0;    // as written
  uint32_t source = 0, destination = 0;      // under way
} dmas[2][4];
bool dma_busy;
int64_t frames;

}  // namespace
int64_t clock_now() { return running < 0 ? now : running == Arm9 ? core_time(Arm9) / 2 : core_time(Arm7); }
namespace {

void look_for_interrupts(int core) {
  if (interrupts[core].pending()) cut_slice(running);
}

uint16_t timer_value(int core, int n) {
  const Timer& t = timers[core][n];
  if (!t.counts()) return t.value;
  return uint16_t(std::min<int64_t>(0xFFFF, t.value + (std::max<int64_t>(0, clock_now() - t.since) >> t.shift())));
}

void timer_overflowed(int core, int n, int64_t when) {
  Timer& t = timers[core][n];
  t.value = t.reload, t.since = when;
  if (t.control & 0x40) raise(core, kTimer << n);
  if (dsi) ndma_start(core, n);
  if (n < 3 && (timers[core][n + 1].control & 0x84) == 0x84 && ++timers[core][n + 1].value == 0) timer_overflowed(core, n + 1, when);
}

void timer_control(int core, int n, uint16_t value) {
  Timer& t = timers[core][n];
  const uint16_t at = timer_value(core, n);
  const bool starts = value & 0x80 && !(t.control & 0x80);
  t.value = starts ? t.reload : at;
  t.since = clock_now(), t.control = value;
  cut_slice(running);  // the next event may have come closer
}

int64_t next_overflow() {
  int64_t next = std::numeric_limits<int64_t>::max();
  for (auto& core : timers)
    for (auto& t : core)
      if (t.counts()) next = std::min(next, t.overflow());
  return next;
}

int sent;  // of `sent_line`

int dma_start(int core, const Dma& d) { return core == Arm9 ? d.control >> 27 & 7 : (d.control >> 28 & 3) == 1 ? 1 : (d.control >> 28 & 3) ? 5 : 0; }

void run_dma(int core, int n) {
  Dma& d = dmas[core][n];
  uint32_t count = d.control & (core == Arm9 ? 0x1FFFFF : n == 3 ? 0xFFFF : 0x3FFF);
  if (!count) count = core == Arm9 ? 0x200000 : n == 3 ? 0x10000 : 0x4000;
  const bool word = d.control >> 26 & 1;
  const uint32_t size = word ? 4 : 2;
  const uint32_t to_step = (d.control >> 21 & 3) == 1 ? 0 - size : (d.control >> 21 & 3) == 2 ? 0 : size;
  const uint32_t from_step = (d.control >> 23 & 3) == 1 ? 0 - size : (d.control >> 23 & 3) == 2 ? 0 : size;
  if ((d.control >> 21 & 3) == 3) d.destination = d.to;
  dma_busy = true;
  for (uint32_t i = 0; i < count; ++i, d.source += from_step, d.destination += to_step)
    dma_write(core, d.destination, dma_read(core, d.source, word), word);
  dma_busy = false;
  if (!(d.control >> 25 & 1) || dma_start(core, d) == 0) d.control &= ~(1u << 31);
  if (d.control >> 30 & 1) raise(core, kDma << n);
}

void start_dmas(int why) {
  for (int core = 0; core < 2; ++core)
    for (int n = 0; n < 4; ++n)
      if (dmas[core][n].control >> 31 && dma_start(core, dmas[core][n]) == why) run_dma(core, n);
}

// the cartridge is of one of them: bit 11 of EXMEMCNT
int card_owner() { return io[0][0x204 / 2] >> 11 & 1; }
void card_over() {
  if (io[0][0x1A0 / 2] & 0x4000) raise(card_owner(), kCard);
}
void start_card(uint32_t control) {
  if (card_start(control)) return card_over();
  // as many times as there is something to take
  while (card_status() >> 31) {
    const uint32_t before = card_status();
    int64_t moved = 0;
    for (int n = 0; n < 4; ++n)
      if (Dma& d = dmas[card_owner()][n]; d.control >> 31 && dma_start(card_owner(), d) == 5 && card_status() >> 31) run_dma(card_owner(), n), ++moved;
    if (dsi && card_status() >> 31 && ndma_start(card_owner(), 4)) ++moved;
    if (!moved || !(before >> 31)) break;
  }
}

void start_card_dma(int core, int n) {
  while (card_status() >> 31 && dmas[core][n].control >> 31) run_dma(core, n);
}

void dma_written(int core, int n, int part, uint16_t value) {
  Dma& d = dmas[core][n];
  uint32_t& word = part < 2 ? d.from : part < 4 ? d.to : d.control;
  const bool was_on = d.control >> 31;
  word = part & 1 ? (word & 0xFFFF) | uint32_t(value) << 16 : (word & 0xFFFF0000) | value;
  if (part != 5 || was_on || !(d.control >> 31)) return;
  const uint32_t align = d.control >> 26 & 1 ? ~3u : ~1u;
  d.source = d.from & align, d.destination = d.to & align;
  const int start = dma_start(core, d);
  if (start == 0) {
    if (!dma_busy) run_dma(core, n);
  } else if (start == 5) {
    if (card_status() >> 31) start_card_dma(core, n);
  } else if (start == 7) {
    if (!dma_busy) run_dma(core, n);
    d.control &= ~(1u << 31);
  } else if (start == 6) {
    say_once("a DMA started by %u is not made yet", uint32_t(start));
    d.control &= ~(1u << 31);
  }
}

uint16_t mail_status(int core) {
  const Mail &out = mail[core], &in = mail[core ^ 1];
  return uint16_t((mail_control[core] & 0xC404) | (out.count == 0) | (out.count == 16) << 1 | (in.count == 0) << 8 | (in.count == 16) << 9);
}

void mail_control_written(int core, uint16_t value) {
  const uint16_t before = mail_control[core];
  mail_control[core] = uint16_t((value & 0x8404) | (before & 0x4000 & ~value));
  if (value & 8) mail[core] = {};
  if (value & 4 && !(before & 4) && mail[core].count == 0) raise(core, kSent);
  if (value & 0x400 && !(before & 0x400) && mail[core ^ 1].count) raise(core, kGot);
}

void send(int core, uint32_t value) {
  if (!(mail_control[core] & 0x8000)) return;
  Mail& m = mail[core];
  if (m.count == 16) {
    mail_control[core] |= 0x4000;
    return;
  }
  m.words[(m.first + m.count++) & 15] = value;
  if (m.count == 1 && mail_control[core ^ 1] & 0x400) raise(core ^ 1, kGot);
  cut_slice(running);
}

uint32_t receive(int core) {
  Mail& m = mail[core ^ 1];
  if (!(mail_control[core] & 0x8000)) return m.count ? m.words[m.first] : m.last;
  if (!m.count) {
    mail_control[core] |= 0x4000;
    return m.last;
  }
  m.last = m.words[m.first];
  m.first = (m.first + 1) & 15;
  if (--m.count == 0 && mail_control[core ^ 1] & 4) raise(core ^ 1, kSent);
  return m.last;
}

uint64_t wide(uint32_t at) {
  uint64_t v;
  std::memcpy(&v, &io[0][at / 2], 8);
  return v;
}
void wide(uint32_t at, uint64_t v) { std::memcpy(&io[0][at / 2], &v, 8); }

void divide() {
  const int mode = io[0][0x280 / 2] & 3;
  const int64_t n = mode == 0 ? int32_t(wide(0x290)) : int64_t(wide(0x290)), d = mode == 2 ? int64_t(wide(0x298)) : int32_t(wide(0x298));
  io[0][0x280 / 2] = uint16_t((io[0][0x280 / 2] & 3) | (wide(0x298) == 0 ? 0x4000 : 0));
  uint64_t q, r = 0;
  if (d == 0) {
    q = n < 0 ? 1 : ~uint64_t(0), r = uint64_t(n);
    if (mode == 0) q ^= 0xFFFFFFFF00000000;
  } else if (d == -1) q = 0 - uint64_t(n);  // the lowest number stays itself
  else q = uint64_t(n / d), r = uint64_t(n % d);
  wide(0x2A0, q), wide(0x2A8, r);
}

void square_root() {
  const uint64_t v = io[0][0x2B0 / 2] & 1 ? wide(0x2B8) : uint32_t(wide(0x2B8));
  uint64_t root = uint64_t(std::sqrt(double(v)));
  while (root && (root > 0xFFFFFFFF || root * root > v)) --root;
  while (root < 0xFFFFFFFF && (root + 1) * (root + 1) <= v) ++root;
  io[0][0x2B4 / 2] = uint16_t(root), io[0][0x2B6 / 2] = uint16_t(root >> 16);
}

uint16_t read16(int core, uint32_t at) {
  if (at >= 0x0B0 && at < 0x0E0) {
    const Dma& d = dmas[core][(at - 0xB0) / 12];
    const uint32_t part = (at - 0xB0) % 12 / 2, word = part < 2 ? d.from : part < 4 ? d.to : d.control;
    return uint16_t(part & 1 ? word >> 16 : word);
  }
  if (at >= 0x100 && at < 0x110) return at & 2 ? timers[core][(at - 0x100) / 4].control : timer_value(core, int(at - 0x100) / 4);
  switch (at) {
    case 0x004:
      return uint16_t((display_status[core] & 0xFFB8) | (line >= 192 && line < 262) | in_blank << 1 |
                      (line == (display_status[core] >> 8 | (display_status[core] & 0x80) << 1)) << 2 | dsi << 6);
    case 0x006: return uint16_t(line);
    case 0x130: return uint16_t(~buttons & 0x3FF);
    case 0x136: return core == Arm7 ? uint16_t(0x3C | (touched() || dsi ? 0 : 0x40) | closed << 7 | (~buttons >> 10 & 3)) : 0;
    case 0x180: return uint16_t(sync_out[core ^ 1] | sync_out[core] << 8 | sync_control[core]);
    case 0x184: return mail_status(core);
    case 0x138: return core == Arm7 ? clock_lines() : 0;
    case 0x1A0: return io[0][at / 2] & 0xFF7F;
    case 0x1A2: return save_read();
    case 0x1A4: return uint16_t(card_status());
    case 0x1A6: return uint16_t(card_status() >> 16);
    case 0x1C2: return wire_read();
    case 0x208: return interrupts[core].master;
    case 0x20A: return 0;
    case 0x210: return uint16_t(interrupts[core].enabled);
    case 0x212: return uint16_t(interrupts[core].enabled >> 16);
    case 0x214: return uint16_t(interrupts[core].raised);
    case 0x216: return uint16_t(interrupts[core].raised >> 16);
    case 0x240:
      if (core == Arm7) return uint16_t(((io[0][0x242 / 2] & 0x87) == 0x82) | ((io[0][0x242 / 2] >> 8 & 0x87) == 0x82) << 1 | (io[0][0x246 / 2] >> 8 & 3) << 8);
      break;
    case 0x300: return 1;
    case 0x304: return core == Arm9 ? uint16_t(power) : io[1][at / 2];
    case 0x600: return core == Arm9 ? uint16_t(solid_status()) : 0;
    case 0x602: return core == Arm9 ? uint16_t((solid_status() >> 16) | (io[0][at / 2] & 0xC000)) : 0;
  }
  if (core == Arm9 && at >= 0x604 && at < 0x6A4) return uint16_t(solid_read(at & ~3u) >> (at & 2) * 8);
  if (at < 0x1080) {
    if (core == Arm7 && at >= 0x400 && at < 0x520) return sound_until(clock_now()), sound_read(at);
    return io[core][at / 2];
  }
  say_once("nothing answers at %08X", 0x04000000 + at);
  return 0;
}

// `mask`: the bytes written
void write16(int core, uint32_t at, uint16_t value, uint16_t mask) {
  uint16_t whole = value;
  if (mask != 0xFFFF && at < 0x1080 && !(at >= 0x100 && at < 0x110)) whole = uint16_t((read16(core, at) & ~mask) | (value & mask));
  if (at >= 0x0B0 && at < 0x0E0) return dma_written(core, int(at - 0xB0) / 12, int((at - 0xB0) % 12 / 2), whole);
  if (at >= 0x100 && at < 0x110) {
    const int n = int(at - 0x100) / 4;
    Timer& t = timers[core][n];
    if (at & 2) timer_control(core, n, uint16_t((t.control & ~mask) | (value & mask)));
    else t.reload = uint16_t((t.reload & ~mask) | (value & mask));
    return;
  }
  if (at >= 0x240 && at < 0x24A && core == Arm9) {
    io[0][at / 2] = whole;
    for (uint32_t b = at; b < at + 2; ++b) {
      const uint8_t control = uint8_t(whole >> (8 * (b - at)));
      if (b == 0x247) map_shared(control);
      else map_video(int(b - 0x240 - (b > 0x247)), control);
    }
    if (running >= 0) ds_core[running].unwind = ds_core[running].fell = 1;
    return;
  }
  switch (at) {
    case 0x004: display_status[core] = whole & 0xFFB8; return;
    case 0x006: return;
    case 0x180:
      sync_control[core] = whole & 0x4000, sync_out[core] = whole >> 8 & 15;
      if (value & mask & 0x2000 && sync_control[core ^ 1]) raise(core ^ 1, kSync);
      cut_slice(running);
      return;
    case 0x184:
      if (!(mask & 0xFF00)) whole &= 0xBFFF;
      return mail_control_written(core, whole);
    case 0x1C0: io[core][at / 2] = whole & 0xFF7F; return;
    case 0x138:
      if (core == Arm7) clock_write(whole, frames / 60);
      return;
    case 0x1A0: io[0][at / 2] = whole; return;
    case 0x1A2: return save_write(io[0][0x1A0 / 2], uint8_t(whole));
    case 0x1A4: io[0][at / 2] = whole; return;
    case 0x1A6: io[0][at / 2] = whole; return start_card(io[0][0x1A4 / 2] | uint32_t(whole) << 16);
    case 0x1A8: case 0x1AA: case 0x1AC: case 0x1AE:
      if (mask & 0xFF) card_command_byte(at - 0x1A8, uint8_t(value));
      if (mask & 0xFF00) card_command_byte(at - 0x1A7, uint8_t(value >> 8));
      return;
    case 0x1C2:
      wire_write(io[core][0x1C0 / 2], uint8_t(whole));
      if (core == Arm7 && io[1][0x1C0 / 2] & 0x4000) raise(Arm7, kSpi);
      return;
    case 0x208: interrupts[core].master = whole & 1; return look_for_interrupts(core);
    case 0x20A: return;
    case 0x210: interrupts[core].enabled = (interrupts[core].enabled & 0xFFFF0000) | whole; return look_for_interrupts(core);
    case 0x212: interrupts[core].enabled = (interrupts[core].enabled & 0xFFFF) | uint32_t(whole) << 16; return look_for_interrupts(core);
    case 0x214: interrupts[core].raised &= ~uint32_t(value & mask); return;
    case 0x216: 
      interrupts[core].raised &= ~(uint32_t(value & mask) << 16);
      // there is always room for more, so this one is asked for again at once
      if (core == Arm9 && io[0][0x602 / 2] >> 14) raise(Arm9, kCommands);
      return;
    case 0x300:
      if (core == Arm7 && mask & 0xFF00 && (value >> 14) >= 2) {
        processors[1].halted = true, asleep = value >> 14 == 3;
        ds_core[1].unwind = ds_core[1].fell = 1;
      }
      return;
    case 0x304:
      if (core == Arm9) power = whole;
      else io[1][at / 2] = whole;
      return;
  }
  if (at >= 0x1080) return say_once("nothing answers at %08X", 0x04000000 + at);
  if (core == Arm7 && at >= 0x400 && at < 0x520) return sound_until(clock_now()), sound_write(at, whole);
  io[core][at / 2] = whole;
  if (core == Arm9) {
    if ((at & ~2u) == 0x68 && sent < 256) sent_line[size_t(sent++)] = whole;
    if (at < 0x70 || at >= 0x1000) video_register_written(at >= 0x1000, at & 0xFF);
    if (at >= 0x280 && at < 0x2A0) divide();
    if (at == 0x2B0 || (at >= 0x2B8 && at < 0x2C0)) square_root();
    if (at == 0x600 && whole & 0x8000) solid_clear_error();
    if (at == 0x602 && whole >> 14) raise(Arm9, kCommands);
  }
}

// a line from main memory, a few words at a time
void send_line() {
  sent = 0;
  for (int turn = 0; turn < 128 && sent < 256; ++turn) {
    const int before = sent;
    start_dmas(4);
    if (sent == before) return;
  }
}

void start_line() {
  sound_until(now);
  in_blank = false;
  for (int core = 0; core < 2; ++core) {
    const uint16_t status = display_status[core];
    if (status & 0x20 && line == (status >> 8 | (status & 0x80) << 1)) raise(core, kVCount);
    if (line == 192 && status & 8) raise(core, kVBlank);
  }
  if (line == 192) solid_swap(), start_dmas(1);
  if (dsi) dsi_line(line);
  if (line == 0) solid_draw();
  if (line < 192) send_line();
  if (line >= 2 && line < 194) start_dmas(3);
  if (line == 194)
    for (auto& core : dmas)
      for (Dma& d : core)
        if (&core == &dmas[Arm9] && dma_start(Arm9, d) == 3) d.control &= ~(1u << 31);
}

void start_blank(Picture& picture) {
  in_blank = true;
  if (line < 192) draw_line(line, picture);
  for (int core = 0; core < 2; ++core)
    if (display_status[core] & 0x10) raise(core, kHBlank);
  if (line < 192) start_dmas(2);
  if (dsi && line < 192) ndma_start(Arm9, 7);
}

}  // namespace

void say_once(const char* format, uint32_t value) {
  static std::set<std::pair<const char*, uint32_t>> said;
  if (said.size() > 200 || !said.emplace(format, value).second) return;
  std::fputs("ds: ", stderr);
  std::fprintf(stderr, format, value);
  std::fputc('\n', stderr);
}

void raise(int core, uint32_t bits) {
  interrupts[core].raised |= bits;
  look_for_interrupts(core);
}

void raise2(uint32_t bits) {
  interrupts[Arm7].raised2 |= bits;
  look_for_interrupts(Arm7);
}

// The buttons a game waits for: any of them, or all
static bool keys_asked(int core) {
  const uint32_t asked = io[core][0x132 / 2], which = asked & 0x3FF, held = buttons & which;
  return asked & 0x4000 && (asked & 0x8000 ? held == which : held != 0);
}

void set_buttons(uint32_t pressed) {
  const bool was[2] = {keys_asked(Arm9), keys_asked(Arm7)};
  buttons = pressed;
  for (const int core : {Arm9, Arm7})
    if (!was[core] && keys_asked(core)) raise(core, kKeys);
}

bool asleep;
void set_closed(bool now_closed) {
  if (closed && !now_closed) raise(Arm7, kOpened);
  closed = now_closed;
}

uint32_t io_read(int core, uint32_t address, int bytes) {
  if ((address & ~3u) == 0x04100000) return receive(core);
  if (address == 0x04100010) {
    bool over;
    const uint32_t v = card_read(over);
    if (over) card_over();
    return v;
  }
  if (address >= 0x04800000) return 0;  // Wi-Fi
  const uint32_t at = address & 0xFFFFFF;
  if (dsi && dsi_has(at)) return dsi_read(core, at & ~uint32_t(bytes - 1), bytes);
  if (bytes == 4) return read16(core, at) | uint32_t(read16(core, at + 2)) << 16;
  const uint16_t v = read16(core, at & ~1u);
  return bytes == 2 ? v : at & 1 ? v >> 8 : v & 0xFF;
}

void io_write(int core, uint32_t address, uint32_t value, int bytes) {
  if (address >= 0x04800000) return;
  const uint32_t at = address & 0xFFFFFF;
  if (dsi && dsi_has(at)) return dsi_write(core, at & ~uint32_t(bytes - 1), value, bytes);
  if (at == 0x188) return send(core, value);
  if (core == Arm9 && at >= 0x400 && at < 0x600) {
    if (bytes != 4) return;
    solid_command(at < 0x440 ? 0x400 : at, value);
    if (io[0][0x602 / 2] >> 14) raise(Arm9, kCommands);
    return;
  }
  if (bytes == 4) write16(core, at, uint16_t(value), 0xFFFF), write16(core, at + 2, uint16_t(value >> 16), 0xFFFF);
  else if (bytes == 2) write16(core, at, uint16_t(value), 0xFFFF);
  else if (at & 1) write16(core, at & ~1u, uint16_t(value << 8), 0xFF00);
  else write16(core, at, uint16_t(value & 0xFF), 0x00FF);
}

void reset(const Rom& rom) {
  dsi = rom.dsi;
  cpu_reset();
  std::memset(io, 0, sizeof io);
  for (int c = 0; c < 2; ++c) {
    interrupts[c] = {}, mail[c] = {}, mail_control[c] = sync_out[c] = sync_control[c] = display_status[c] = 0;
    for (int n = 0; n < 4; ++n) timers[c][n] = {}, dmas[c][n] = {};
  }
  now = 0, line = 0, in_blank = false, buttons = 0, closed = asleep = false, power = 0x820F;
  frames = 0, sent = 0, sent_line.fill(0);
  memory_reset();
  video_reset();
  solid_reset();
  sound_reset();
  devices_reset(rom);
  if (dsi) dsi_reset(rom);

  // as the system leaves it to a game
  cp15.control = 0x00012078, cp15.dtcm = 0x027C000A;
  io[0][0x246 / 2] = 0x0300;
  map_shared(3);
  map_everything();
  const auto copy = [](int core, uint32_t to, std::span<const uint8_t> bytes) {
    for (size_t i = 0; i < bytes.size(); ++i)
      if (const uint8_t* p = code_at(core, to + uint32_t(i))) const_cast<uint8_t*>(p)[0] = bytes[i];
  };
  copy(Arm9, rom.arm9.address, rom.arm9.bytes);
  copy(Arm7, rom.arm7.address, rom.arm7.bytes);
  if (dsi) {
    copy(Arm9, rom.arm9i.address, rom.arm9i.bytes), copy(Arm7, rom.arm7i.address, rom.arm7i.bytes);
    dsi_boot(rom);
  } else {
    copy(Arm7, 0x027FFE00, std::span(rom.file).first(0x170));
    devices_boot(memory + kMain);
  }
  const auto start = [](int core, const Binary& b, uint32_t stack) {
    ArmCpuState& cpu = ds_core[core].cpu;
    cpu.cpsr = 0x1F;
    cpu.R[12] = cpu.R[14] = cpu.R[15] = b.entry;
    cpu.R[13] = stack, cpu.banked_sp[ARM_BANK_IRQ] = stack + 0x1000 - (core == Arm9 ? 0 : 0xE00);
    cpu.banked_sp[ARM_BANK_SUPERVISOR] = cpu.banked_sp[ARM_BANK_IRQ] + 0x40;
  };
  start(Arm9, rom.arm9, 0x03002F80), start(Arm7, rom.arm7, 0x0380FD80);
  ds_core[Arm7].cpu.banked_sp[ARM_BANK_IRQ] = 0x0380FF80, ds_core[Arm7].cpu.banked_sp[ARM_BANK_SUPERVISOR] = 0x0380FFC0;
}

void run_frame(Picture& picture) {
  ++frames;
  for (line = 0; line < kLines; ++line) {
    const int64_t begin = now / kLine * kLine;  // `now` may have gone past it by an instruction or two
    start_line();
    for (const int64_t end : {begin + kBlankAt, begin + kLine}) {
      while (now < end) {
        const bool alone = processors[0].halted || processors[1].halted || processors[0].dead || processors[1].dead;
        int64_t until = std::min({end, now + (alone ? kSlice * 4 : kSlice), std::max(now + 1, next_overflow())});
        if ((processors[0].halted && !interrupts[0].pending()) && (processors[1].halted && !interrupts[1].pending()))
          until = std::min(end, std::max(now + 1, next_overflow()));
        if (dsi) until = std::min(until, std::max(now + 1, dsi_next()));
        run_until(Arm9, until * 2);
        // a slice cut short: the other has something to see
        until = std::clamp(processors[0].time / 2, now + 1, until);
        run_until(Arm7, until);
        now = until;
        for (int core = 0; core < 2; ++core)
          for (int n = 0; n < 4; ++n)
            while (timers[core][n].counts() && timers[core][n].overflow() <= now) timer_overflowed(core, n, timers[core][n].overflow());
        if (dsi && dsi_next() <= now) dsi_run(now);
      }
      if (end == begin + kBlankAt) start_blank(picture);
    }
  }
}

}  // namespace ds
