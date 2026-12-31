// The DSi's sound processor, as the ARM9 sees it: its registers, its memory, when it runs, and the sound it makes.
// Written from GBATEK. The processor itself is Teakra (third_party/teakra).
#include <cstring>
#include <deque>
#include <exception>
#include <limits>
#include <memory>

#include "dsi.hpp"
#include "teakra/teakra.h"

namespace ds {
namespace {

std::unique_ptr<Teakra::Teakra> its;  // made when a game first lets it run
uint8_t nothing[0x8000];
uint8_t blocks[16];     // MBK2 to 5: whose each block of memory is, and where
bool released, wrong;   // out of its reset, by the console's settings; it met what it cannot do
uint16_t control = 1, address, asked, masked;
std::deque<uint16_t> to_read;
int64_t done;           // up to when it has run, in cycles of 33.5 MHz: four of its own
bool busy;              // it is running: what it asks for does not run it again
std::deque<std::array<int16_t, 2>> made;
constexpr int64_t kSlice = 1024;

bool runs() { return its && released && !(control & 1) && !wrong; }

void show_blocks() {
  if (!its) return;
  for (unsigned p = 0; p < 16; ++p) {
    uint8_t* at = nothing;
    for (unsigned b = 8; b--;) {
      const uint8_t how = blocks[(p & 8) + b];
      if (how & 0x80 && how & 2 && (how >> 2 & 7) == (p & 7)) at = memory + kNew + 0x40000 + (p & 8) * 0x8000 + b * 0x8000;
    }
    its->SetMemoryPage(p, at);
  }
}

void clear() {
  to_read.clear(), made.clear(), asked = masked = 0, wrong = false;
  if (!its) return;
  its->Reset();
  its->ClearSemaphore(0xFFFF), its->MaskSemaphore(0);
}

void make() {
  its = std::make_unique<Teakra::Teakra>();
  show_blocks();
  its->SetAHBMCallback({[](uint32_t at) { return uint8_t(ds_read8(Arm9, at)); }, [](uint32_t at, uint8_t v) { ds_write8(Arm9, at, v); },
                        [](uint32_t at) { return uint16_t(dma_read(Arm9, at, false)); }, [](uint32_t at, uint16_t v) { dma_write(Arm9, at, v, false); },
                        [](uint32_t at) { return dma_read(Arm9, at, true); }, [](uint32_t at, uint32_t v) { dma_write(Arm9, at, v, true); }});
  for (uint8_t i = 0; i < 3; ++i)
    its->SetRecvDataHandler(i, [i] {
      if (control >> (9 + i) & 1) raise(Arm9, 1 << 24);
    });
  its->SetSemaphoreHandler([] { raise(Arm9, 1 << 24); });
  its->SetAudioCallback([](std::array<int16_t, 2> v) {
    if (made.size() < 4096) made.push_back(v);
  });
}

// what is done to it, or by it, may meet what Teakra does not know
template <typename What>
void safely(What what) {
  if (!its) return;
  busy = true;
  try {
    what();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "dsp: it stops: %s\n", e.what());
    wrong = true;
  }
  busy = false;
}

void catch_up(int64_t now) {
  if (busy) return;
  if (!runs()) done = now;
  while (done < now && !wrong) {
    const int64_t n = std::min(now - done, kSlice);
    done += n;
    safely([&] { its->Run(unsigned(n * 4)); });
  }
}

uint16_t transfer_read() {
  uint16_t v = 0;
  safely([&] {
    switch (control >> 12) {
      case 0: v = its->DataReadA32(uint32_t(its->DMAChan0GetSrcHigh()) << 16 | address); break;
      case 1: v = its->MMIORead(address); break;
      case 5: v = its->ProgramRead((uint32_t(its->DMAChan0GetSrcHigh()) << 16 | address) & 0x3FFFF); break;
      case 7: v = its->AHBMRead16(uint32_t(its->DMAChan0GetSrcHigh()) << 16 | address); break;
      default: break;
    }
  });
  if (control & 2) address = uint16_t(address + (control >> 12 == 7 ? 2 : 1));
  return v;
}

void transfer_write(uint16_t v) {
  safely([&] {
    switch (control >> 12) {
      case 0: its->DataWriteA32(uint32_t(its->DMAChan0GetDstHigh()) << 16 | address, v); break;
      case 1: its->MMIOWrite(address, v); break;
      case 5: its->ProgramWrite((uint32_t(its->DMAChan0GetDstHigh()) << 16 | address) & 0x3FFFF, v); break;
      case 7: its->AHBMWrite16(uint32_t(its->DMAChan0GetDstHigh()) << 16 | address, v); break;
      default: break;
    }
  });
  if (control & 2) address = uint16_t(address + (control >> 12 == 7 ? 2 : 1));
  if (control >> 8 & 1) raise(Arm9, 1 << 24);  // written at once: there is room again
}

void fill() {
  static constexpr size_t kLengths[4] = {1, 8, 16, 16};
  while (to_read.size() < kLengths[control >> 2 & 3]) to_read.push_back(transfer_read());
  if ((control >> 6 & 1) || (control >> 5 & 1 && to_read.size() == 16)) raise(Arm9, 1 << 24);
}

uint16_t status() {
  uint32_t v = uint32_t(!released) << 2 | uint32_t(to_read.size() >= 16) << 5 | uint32_t(!to_read.empty()) << 6 | 1u << 8;
  if (!its) return uint16_t(v);
  v |= uint32_t((its->GetSemaphore() & ~masked) != 0) << 9;
  for (uint8_t i = 0; i < 3; ++i) v |= uint32_t(its->RecvDataIsReady(i)) << (10 + i) | uint32_t(!its->SendDataIsEmpty(i)) << (13 + i);
  return uint16_t(v);
}

}  // namespace

void dsp_reset() {
  its.reset();
  std::memset(nothing, 0, sizeof nothing), std::memset(blocks, 0, sizeof blocks);
  released = busy = false, control = 1, address = 0, done = 0;
  clear();
}

void dsp_blocks(const uint8_t* slots) {
  if (!std::memcmp(blocks, slots, sizeof blocks)) return;
  catch_up(clock_now());
  std::memcpy(blocks, slots, sizeof blocks);
  show_blocks();
}

void dsp_release(bool on) {
  if (on == released) return;
  catch_up(clock_now());
  released = on;
  if (on && !its) make();
  if (!on) clear();
}

void dsp_audio(bool faster) {
  if (its) its->SetAudioPeriod(faster ? 2816 : 4096);
}

int64_t dsp_next() { return runs() ? done + kSlice : std::numeric_limits<int64_t>::max(); }
void dsp_run(int64_t now) { catch_up(now); }

uint16_t dsp_read(uint32_t at) {
  catch_up(clock_now());
  const uint8_t n = uint8_t((at - 0x20) / 8);
  switch (at) {
    case 0x00: {
      if (to_read.empty()) return 0;
      const uint16_t v = to_read.front();
      to_read.pop_front();
      if (to_read.empty() && (control >> 2 & 3) == 3 && control & 0x10) fill();
      return v;
    }
    case 0x08: return control;
    case 0x0C: return status();
    case 0x10: return asked;
    case 0x14: return masked;
    case 0x1C: return its ? its->GetSemaphore() : 0;
    case 0x24: case 0x2C: case 0x34: return its ? its->RecvData(n) : 0;
  }
  return 0;
}

void dsp_write(uint32_t at, uint16_t v) {
  catch_up(clock_now());
  switch (at) {
    case 0x00: return transfer_write(v);
    case 0x04: address = v; return;
    case 0x08: {
      const uint16_t before = control;
      control = v;
      if (v & 1 && !(before & 1)) clear();
      if (!(v & 0x10)) {
        if (before & 0x10) to_read.clear();
      } else if (!(before & 0x10)) to_read.clear(), fill();
      return;
    }
    case 0x10: asked = v, safely([&] { its->SetSemaphore(v); }); return;
    case 0x14: masked = v, safely([&] { its->MaskSemaphore(v); }); return;
    case 0x18: safely([&] { its->ClearSemaphore(v); }); return;
    case 0x20: case 0x28: case 0x30: safely([&] { its->SendData(uint8_t((at - 0x20) / 8), v); }); return;
  }
}

// one pair for each of the console's own, whichever pace it plays at
std::array<int16_t, 2> dsp_sound(bool faster) {
  static std::array<int16_t, 2> last;
  static uint32_t part;
  if (!runs()) return last = {0, 0};
  if (made.empty()) last = {0, 0};
  else last = made.front(), made.pop_front();
  if (faster)
    for (part += 14882; part >= 32728; part -= 32728)
      if (!made.empty()) made.pop_front();
  return last;
}

}  // namespace ds
