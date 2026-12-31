// What hangs from the machine's serial wires: the cartridge and its save, the firmware, the touch screen, the clock.
#include <algorithm>
#include <cstring>

#include "ds.hpp"

namespace ds {

std::vector<uint8_t> save;
bool save_changed;

namespace {

constexpr uint32_t kChip = 0x00001FC2;  // who made the cartridge's memory and how large it is
constexpr uint32_t kSettings = 0x3FE00;

const std::vector<uint8_t>* card;
uint8_t command[8];
uint32_t card_control, card_from, card_left;

std::vector<uint8_t> firmware;
int touch_x, touch_y;  // -1: not touched

uint16_t crc16(const uint8_t* p, size_t n, uint32_t crc = 0xFFFF) {
  for (; n--; ++p) {
    crc ^= *p;
    for (int i = 0; i < 8; ++i) crc = crc & 1 ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return uint16_t(crc);
}
void put16(uint8_t* p, uint32_t v) { p[0] = uint8_t(v), p[1] = uint8_t(v >> 8); }

// ours: only the player's settings, for the games that ask the system for them
void make_firmware() {
  firmware.assign(0x40000, 0xFF);
  put16(&firmware[0x20], kSettings / 8);
  uint8_t* s = &firmware[kSettings];
  std::memset(s, 0, 0x74);
  put16(s, 5);
  s[2] = 0, s[3] = 1, s[4] = 1;
  const char name[] = "Trinuki";
  for (size_t i = 0; i < 7; ++i) s[6 + i * 2] = uint8_t(name[i]);
  s[0x1A] = 7;
  // the touch screen gives 16 for each of its pixels
  put16(s + 0x58, 0x200), put16(s + 0x5A, 0x200), s[0x5C] = s[0x5D] = 0x21;
  put16(s + 0x5E, 0xE00), put16(s + 0x60, 0xA00), s[0x62] = 0xE1, s[0x63] = 0xA1;
  put16(s + 0x64, 0xFC01);  // English
  put16(s + 0x72, crc16(s, 0x70));
  std::memcpy(s + 0x100, s, 0x100);
  s[0x170] = 1;
}

// ---- the wires, a byte at a time
struct Wire {
  int at = 0;  // bytes since it was selected
  uint8_t command = 0;
  uint32_t address = 0;
};
Wire flash, touch, saver;
uint8_t answer, save_answer;
bool save_unlocked;
bool infrared;            // the cartridge has one, on the save's wires
int infrared_at;
uint8_t infrared_command;
uint16_t touch_value;

// ---- the microphone, read through the touch screen's chip; how loud is a matter of the power's
constexpr int64_t kSecond = 33513982;
std::vector<int16_t> heard;
int64_t heard_since;          // when the first of them is
bool heard_enough;            // there is some to go on with: it comes in lumps
int64_t asked_since, asked_last;
int asked;                    // how often, in this second
bool listening;
Wire power_wire;
uint8_t power_registers[8];

uint16_t microphone(int64_t now = clock_now()) {
  if (now - asked_since >= kSecond) listening = asked >= 200, asked_since = now, asked = 0;
  ++asked, asked_last = now;
  if (asked >= 200) listening = true;  // (once in a while is not listening)
  const size_t at = size_t(std::max<int64_t>(0, now - heard_since) * kHeardRate / kSecond);
  if (!heard_enough || at >= heard.size()) return 0x800;
  const int loud = heard[at] * (1 << (power_registers[3] & 3)) / 32;
  return uint16_t(std::clamp(0x800 + loud, 0, 0xFFF));
}

uint8_t power_byte(uint8_t in) {
  if (power_wire.at++ == 0) return power_wire.command = in, uint8_t(0);
  if (dsi && (power_wire.command & 0x7F) >= 8) return 0;
  uint8_t& its = power_registers[power_wire.command & 7];
  if (power_wire.command & 0x80) return (power_wire.command & 7) == 1 ? 0 : its;  // 1: the battery is full
  its = in;
  return 0;
}

uint8_t flash_byte(uint8_t in) {
  Wire& w = flash;
  const int n = w.at++;
  if (n == 0) {
    w.command = in, w.address = 0;
    return 0xFF;
  }
  switch (w.command) {
    case 0x03:
      if (n <= 3) return w.address = w.address << 8 | in, uint8_t(0xFF);
      return firmware[w.address++ & (firmware.size() - 1)];
    case 0x05: return 0;
    case 0x9F: return n == 1 ? 0x20 : n == 2 ? 0x40 : 0x12;
  }
  return 0xFF;
}

// The DSi's chip for touch and sound: registers by page and number, the first of each page being which page
struct {
  bool on = false;  // else it answers as a DS's
  int at = 0;
  uint8_t page = 0, index = 0, registers[256][128] = {};
  bool was = false;  // touched, when last asked
} codec;

uint8_t codec_byte(uint8_t in) {
  if (codec.at++ == 0) return codec.index = in, uint8_t(0);
  const uint8_t n = codec.index >> 1;
  const bool reads = codec.index & 1;
  codec.index = uint8_t(((n + 1) & 0x7F) << 1 | reads);
  if (!reads) {
    if (n == 0) codec.page = in;
    else codec.registers[codec.page][n] = in;
    if (codec.page == 0xFF && n == 5) codec.on = false;
    return 0;
  }
  if (n == 0) return codec.page;
  const bool pressed = touch_x >= 0;
  if (codec.page == 3 && n == 9) return pressed ? 0x80 : 0x40;
  if (codec.page == 3 && n == 14) return uint8_t((codec.registers[3][14] & ~3) | (pressed ? 0 : 3));
  if (codec.page == 0xFC && n <= 20) {
    uint32_t v = !pressed ? 0x7000 : uint32_t(n <= 10 ? touch_x : touch_y) * 16;
    if (n == 1 && pressed != codec.was) v |= 0x8000;
    if (n == 20) codec.was = pressed;
    return uint8_t(n & 1 ? v >> 8 : v);
  }
  return codec.registers[codec.page][n];
}

uint8_t touch_byte(uint8_t in) {
  const uint8_t out = touch.at++ == 0 ? uint8_t(touch_value >> 5) : uint8_t(touch_value << 3);
  if (in & 0x80) {
    const bool pressed = touch_x >= 0;
    switch (in >> 4 & 7) {
      case 1: touch_value = pressed ? uint16_t(touch_y * 16) : 0xFFF; break;
      case 5: touch_value = pressed ? uint16_t(touch_x * 16) : 0; break;
      case 3: touch_value = pressed ? 0x200 : 0; break;
      case 4: touch_value = pressed ? 0x400 : 0xFFF; break;
      case 6: touch_value = microphone(); break;
      default: touch_value = 0xFFF;
    }
    touch.at = 0;
  }
  return out;
}

// The save's memory is of a kind the cartridge does not tell: by how many bytes an address has (1: 512 bytes, 2: up to
// 64 KB, 3: more). It shows in how long the first exchange is; until then every answer is that of an empty one.
int save_address;
uint8_t sent[1 << 9];

void grow_save(uint32_t to) {
  if (save.empty()) save.assign(save_address == 1 ? 0x200 : save_address == 2 ? 0x2000 : 0x20000, 0xFF);
  const size_t most = save_address == 1 ? 0x200 : save_address == 2 ? 0x10000 : 0x800000;
  while (save.size() < to && save.size() < most) save.resize(save_address == 2 ? 0x10000 : save.size() * 2, 0xFF);
}

void know_save(int bytes) {
  if (save_address) return;
  if (saver.command == 0x9F || saver.command == 0x0A || saver.command == 0x0B) {
    if (saver.command == 0x9F || bytes > 20) save_address = 3;
    return;
  }
  if ((saver.command != 3 && saver.command != 2) || bytes < 3) return;
  // the games read and write by halves, words or more; a single byte is how the system's own code tries it
  const auto fits = [&](int address, int unit) { const int data = bytes - 1 - address; return data > 0 && data % unit == 0; };
  save_address = bytes == 4 ? 2 : bytes == 5 ? 3 : bytes == 3 ? 1 : fits(2, 4) ? 2 : fits(3, 4) ? 3 : fits(1, 4) ? 1 : fits(2, 2) ? 2 : 3;
}

uint8_t save_byte(uint8_t in) {
  Wire& w = saver;
  const int n = w.at++;
  if (size_t(n) < sizeof sent) sent[n] = in;
  if (n == 0) {
    w.command = in, w.address = 0;
    if (in == 6 || in == 4) save_unlocked = in == 6;
    return 0xFF;
  }
  switch (w.command) {
    case 0x05: return save_unlocked ? 2 : 0;
    case 0x9F: return n == 1 ? 0x20 : n == 2 ? 0x40 : n == 3 ? 0x13 : 0xFF;
    case 0x03: case 0x0B: {
      if (!save_address) return 0xFF;
      if (n <= save_address) return w.address = w.address << 8 | in, uint8_t(0xFF);
      const bool quick = w.command == 0x0B && save_address == 3;  // it waits for a byte
      if (quick && n == 4) return 0xFF;
      const uint32_t at = w.address++ + (save_address == 1 && w.command == 0x0B ? 0x100 : 0);
      return at < save.size() ? save[at] : 0xFF;
    }
  }
  return 0xFF;
}

// the exchange is over: what was sent takes effect
void save_done() {
  const int bytes = saver.at;
  know_save(bytes);
  if (!save_address || !save_unlocked || bytes <= save_address) return;
  uint32_t at = 0;
  for (int i = 1; i <= save_address; ++i) at = at << 8 | sent[i];
  const uint32_t page = save_address == 1 ? 16 : save_address == 2 ? 128 : 256;
  uint32_t erase = 0;
  switch (saver.command) {
    case 0x02: case 0x0A: {
      if (bytes == save_address + 1) return;
      if (save_address == 1 && saver.command == 0x0A) at += 0x100;
      const int last = std::min<int>(bytes, sizeof sent);
      grow_save(at + uint32_t(last - save_address - 1));
      for (int i = save_address + 1; i < last; ++i) {
        if (at < save.size()) save[at] = sent[i];
        at = (at & ~(page - 1)) | ((at + 1) & (page - 1));  // it stays in its page
      }
      break;
    }
    case 0xDB: erase = 0x100; break;
    case 0xD8: erase = 0x10000; break;
    default: return;
  }
  if (erase) {
    at &= ~(erase - 1), grow_save(at + erase);
    for (uint32_t i = at; i < at + erase && i < save.size(); ++i) save[i] = 0xFF;
  }
  save_unlocked = false, save_changed = true;
}

// ---- the clock
struct {
  uint16_t lines = 0;
  int bit = 0, byte = 0;
  uint8_t in = 0, command = 0, status[2] = {2, 0}, other[8] = {}, out[8] = {};
} watch;
int64_t seconds;  // since 2000, where the clock starts

uint8_t bcd(int64_t v) { return uint8_t(v / 10 << 4 | v % 10); }

void watch_answer(uint8_t what, int64_t now) {
  std::memset(watch.out, 0, sizeof watch.out);
  const int64_t day = now / 86400, hour = now / 3600 % 24;
  int year = 0, month = 0;
  int64_t left = day;
  for (int days; left >= (days = year % 4 ? 365 : 366); ++year) left -= days;
  for (const int lengths[] = {31, year % 4 ? 28 : 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31}; left >= lengths[month]; ++month) left -= lengths[month];
  const uint8_t all[7] = {bcd(year), bcd(month + 1), bcd(left + 1), uint8_t((day + 6) % 7),
                          uint8_t(bcd(hour) | (hour >= 12 ? 0x40 : 0)), bcd(now / 60 % 60), bcd(now % 60)};
  if (what == 0 || what == 1) watch.out[0] = watch.status[what];
  else if (what == 2) std::memcpy(watch.out, all, 7);
  else if (what == 3) std::memcpy(watch.out, all + 4, 3);
  else watch.out[0] = watch.other[what & 7];
}

}  // namespace

const uint8_t* player_settings() { return &firmware[kSettings]; }
int16_t heard_at(int64_t when) { return int16_t((microphone(when) - 0x800) * 16); }

void devices_reset(const Rom& rom) {
  codec = {}, codec.on = rom.dsi && rom.file[0x1BF] & 1;
  card = &rom.file;
  card_control = card_left = card_from = 0;
  std::memset(command, 0, sizeof command);
  flash = touch = saver = {};
  touch_x = touch_y = -1, touch_value = 0xFFF, save_unlocked = false;
  watch = {};
  heard.clear(), heard_since = asked_since = asked_last = asked = 0, heard_enough = listening = false;
  power_wire = {}, std::memset(power_registers, 0, sizeof power_registers);
  save_address = save.empty() ? 0 : save.size() <= 0x200 ? 1 : save.size() <= 0x10000 ? 2 : 3;
  infrared = rom.file.size() > 0x10 && rom.file[0x0C] == 'I', infrared_at = 0, infrared_command = 0;  // told by the game's code
  make_firmware();
}

// what the system leaves in memory about the game and the player
void devices_boot(uint8_t* main) {
  const auto put = [&](uint32_t at, uint32_t v, size_t n) { std::memcpy(main + (at & 0x3FFFFF), &v, n); };
  for (const uint32_t at : {0x027FF800u, 0x027FFC00u}) {
    put(at, kChip, 4), put(at + 4, kChip, 4);
    std::memcpy(main + ((at + 8) & 0x3FFFFF), card->data() + 0x15E, 2);
    std::memcpy(main + ((at + 10) & 0x3FFFFF), card->data() + 0x6C, 2);
  }
  put(0x027FF850, 0x5835, 2), put(0x027FFC10, 0x5835, 2), put(0x027FFC30, 0xFFFF, 2), put(0x027FFC40, 1, 2);
  std::memcpy(main + 0x3FFC80, &firmware[kSettings], 0x70);
}

void set_touch(int x, int y) { touch_x = x, touch_y = y; }
bool listens() { return listening && clock_now() - asked_last < 2 * kSecond; }
void hear(std::span<const int16_t> sound) {
  const int64_t now = clock_now();
  // those whose time went by
  const size_t past = size_t(std::max<int64_t>(0, now - heard_since) * kHeardRate / kSecond);
  if (!heard_enough || past >= heard.size()) {
    if (heard_enough) heard.clear();
    heard_enough = false, heard_since = now;
  } else heard.erase(heard.begin(), heard.begin() + long(past)), heard_since += int64_t(past) * kSecond / kHeardRate;
  heard.insert(heard.end(), sound.begin(), sound.end());
  constexpr size_t kLate = kHeardRate / 8, kEnough = kHeardRate / 30;
  if (heard.size() > kLate) heard.erase(heard.begin(), heard.end() - long(kEnough));  // what is old is of no use
  if (!heard_enough && heard.size() >= kEnough) heard_enough = true;
}
bool touched() { return touch_x >= 0; }
void set_clock(int64_t seconds_since_2000) { seconds = seconds_since_2000; }

uint32_t card_status() { return (card_control & ~0x80800000) | (card_left ? 0x80800000 : 0); }

void card_command_byte(uint32_t at, uint8_t value) { command[at & 7] = value; }

// true: it was over at once
bool card_start(uint32_t control) {
  card_control = control;
  if (!(control >> 31)) return false;
  const uint32_t size = control >> 24 & 7;
  card_left = size == 0 ? 0 : size == 7 ? 4 : 0x100u << size;
  card_from = uint32_t(command[1]) << 24 | command[2] << 16 | command[3] << 8 | command[4];
  if (command[0] == 0xB7 && card_from < 0x8000) card_from = 0x8000 + (card_from & 0x1FF);
  return card_left == 0;
}

uint32_t card_read(bool& over) {
  over = false;
  if (!card_left) return 0xFFFFFFFF;
  uint32_t v = 0xFFFFFFFF;
  if (command[0] == 0xB8) v = dsi ? kDsiChip : kChip;
  else if (command[0] == 0xB7 && uint64_t(card_from) + 4 <= card->size()) std::memcpy(&v, card->data() + card_from, 4);
  // a page at a time: it goes round
  card_from = (card_from & ~0xFFFu) | ((card_from + 4) & 0xFFF);
  card_left -= 4;
  over = card_left == 0;
  return v;
}

void save_write(uint16_t control, uint8_t value) {
  if (!(control & 0x8000) || !(control & 0x2000)) return;
  if (infrared) {
    // what is said first is whom it is for: 0 the save, else the infrared, that never sees another console
    const bool first = infrared_at++ == 0;
    if (first) infrared_command = value;
    if (first || infrared_command) save_answer = !first && infrared_command == 8 ? 0xAA : 0;
    else save_answer = save_byte(value);
    if (control & 0x40) return;
    infrared_at = 0;
    if (infrared_command || first) return;
  } else save_answer = save_byte(value);
  if (!(control & 0x40)) save_done(), saver.at = 0;
}
uint8_t save_read() { return save_answer; }

void wire_write(uint16_t control, uint8_t value) {
  if (!(control & 0x8000)) return;
  const int device = control >> 8 & 3;
  answer = device == 1 ? flash_byte(value) : device == 2 ? (codec.on ? codec_byte(value) : touch_byte(value)) : device == 0 ? power_byte(value) : 0;
  if (!(control & 0x800)) flash.at = power_wire.at = codec.at = 0;
}
uint8_t wire_read() { return answer; }

uint16_t clock_lines() { return watch.lines; }

void clock_write(uint16_t value, int64_t frames_seconds) {
  const uint16_t before = watch.lines;
  uint16_t data = value & 0x10 ? value & 1 : before & 1;  // bit 4: the processor holds the data line
  watch.lines = uint16_t((value & ~1) | data);
  if (!(value & 4)) {
    watch.bit = watch.byte = 0, watch.in = 0;
    return;
  }
  const bool rises = value & 2 && !(before & 2), falls = !(value & 2) && before & 2;
  const bool reading = watch.byte > 0 && watch.command & 1;
  if (reading) {
    if (falls) {
      const int n = watch.bit++;
      watch.lines = uint16_t((watch.lines & ~1) | (n < 64 ? watch.out[n / 8] >> (n % 8) & 1 : 0));
    }
    return;
  }
  if (!rises) return;
  watch.in = uint8_t(watch.in >> 1 | data << 7);
  if (++watch.bit < 8) return;
  watch.bit = 0;
  if (watch.byte++ == 0) {
    uint8_t c = watch.in;
    if ((c & 15) == 6) c = uint8_t((c * 0x0202020202ull & 0x010884422010ull) % 1023);  // its bits the other way round
    watch.command = c;
    watch_answer(c >> 1 & 7, seconds + frames_seconds);
  } else {
    const int what = watch.command >> 1 & 7;
    if (what < 2 && watch.byte == 2) watch.status[what] = what ? watch.in : uint8_t(watch.in & 0x0E);
    else if (watch.byte == 2) watch.other[what] = watch.in;
  }
}

}  // namespace ds
