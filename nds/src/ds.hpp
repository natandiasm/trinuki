// A Nintendo DS: its two processors, its memory, its clock and its two screens. One at a time (converted code reaches it
// through `ds_core`). Written from GBATEK and ARM's manuals.
#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "abi.h"
#include "arm_ir.h"

namespace ds {

enum Core { Arm9, Arm7 };

// ---- the game's file (rom.cpp)
struct Binary {
  uint32_t entry = 0, address = 0;
  std::span<const uint8_t> bytes;
};
// code the game brings in when it needs it, over what was there
struct Overlay {
  int core = 0;
  uint32_t address = 0;
  std::vector<uint8_t> bytes;  // unpacked
};
struct Rom {
  std::vector<uint8_t> file;
  Binary arm9, arm7;
  std::vector<Overlay> overlays;
  std::string sha256;
};
std::optional<Rom> load_rom(const std::filesystem::path& path, std::string& why);
std::string sha256(std::span<const uint8_t> bytes);
std::vector<uint8_t> read_file(const std::filesystem::path&);  // empty when it cannot be read

// ---- instructions one after another (code.cpp)
struct Code {
  uint32_t start = 0, end = 0;
  bool thumb = false;
  bool whole = false;  // it ends where nothing goes on: a sign it is code and not data
  std::vector<armv4t::Instr> instructions;
  std::vector<uint32_t> entries;   // where it can be entered
  std::vector<uint32_t> calls;     // what it goes to outside of it, bit 0: Thumb
  std::vector<uint32_t> literals;  // the words it loads that lie beside it
};
// a place in memory, or null where there is none
using Reader = std::function<const uint8_t*(uint32_t address)>;
Code find_code(const Reader& memory, uint32_t start, bool thumb);
// an instruction only the runtime carries out
bool is_exception_load(const armv4t::Instr&);

// ---- memory (memory.cpp)
constexpr uint32_t kMain = 0, kShared = 0x400000, kWram7 = 0x408000, kItcm = 0x418000, kDtcm = 0x420000, kVram = 0x424000,
                   kBios9 = 0x4C8000, kBios7 = 0x4C9000, kPalette = 0x4CD000, kOam = 0x4CD800, kMemory = 0x4CE000;
extern uint8_t memory[kMemory];

// where each 16 KB of what an engine draws from is in `memory`, or -1
struct Views {
  std::array<int32_t, 32> background[2];
  std::array<int32_t, 16> sprites[2];
  std::array<int32_t, 2> background_palettes[2];
  int32_t sprite_palettes[2];
  std::array<int32_t, 4> textures;          // by 128 KB
  std::array<int32_t, 6> texture_palettes;
};
extern Views views;
extern uint32_t texture_version;  // changes when what the 3D part reads may have

struct Cp15 {
  uint32_t control = 0, dtcm = 0, itcm = 0;
  std::array<uint32_t, 256> other{};
};
extern Cp15 cp15;

void memory_reset();
void map_everything();
void map_video(int bank, uint8_t control);
void map_shared(uint8_t control);
const uint8_t* code_at(int core, uint32_t address);
void mark_code(int core, uint32_t start, uint32_t end);
extern uint32_t code_version;  // changes when code in memory does
uint32_t dma_read(int core, uint32_t address, bool word);
void dma_write(int core, uint32_t address, uint32_t value, bool word);

// ---- the processors (cpu.cpp)
struct Processor {
  bool halted = false, dead = false;
  int64_t time = 0;            // its own cycles, from the start
  int64_t budget = 0, cut = 0;  // of the slice under way
  uint64_t executed = 0, interpreted = 0;
};
extern Processor processors[2];

struct Seen {  // code met in memory that was not converted
  uint8_t core;
  bool thumb;
  uint32_t start;
  std::vector<uint8_t> bytes;
  std::vector<uint32_t> entries;
};

void cpu_reset();
bool attach(const DsModule* module, const std::string& rom_sha256, std::string& why);
void run_until(int core, int64_t time);
int64_t core_time(int core);
void cut_slice(int core);
extern int running;  // the core whose slice is under way, or -1
std::vector<Seen> seen_code();
bool save_seen(const std::filesystem::path&, const std::vector<Seen>&);
std::vector<Seen> load_seen(const std::filesystem::path&);

// ---- the rest of the machine (system.cpp)
struct Interrupts {
  bool master = false;
  uint32_t enabled = 0, raised = 0;
  uint32_t pending() const { return enabled & raised; }
};
extern Interrupts interrupts[2];
extern uint16_t io[2][0x1080 / 2];  // registers as they were last written, by address / 2
extern std::array<uint16_t, 256> sent_line;  // a line of points sent through the display's own door, from main memory
extern uint32_t power;              // POWCNT1

struct Picture {
  std::array<uint32_t, 256 * 192> top, bottom;  // RGBA, red in the lowest byte
};

void reset(const Rom& rom);
void run_frame(Picture& picture);
void set_buttons(uint32_t pressed);  // A B Select Start Right Left Up Down R L X Y, from bit 0
extern bool asleep;                  // the ARM7 put the console to sleep: the ARM9 stands still too until something wakes it
void set_closed(bool closed);        // the console, folded: some games ask for it, most sleep until it is opened
uint32_t io_read(int core, uint32_t address, int bytes);
void io_write(int core, uint32_t address, uint32_t value, int bytes);
void raise(int core, uint32_t bits);
void say_once(const char* format, uint32_t value);

// ---- the cartridge, the save, the settings, the touch screen, the clock (devices.cpp)
extern std::vector<uint8_t> save;  // as large as the game made it; empty: it never saved
extern bool save_changed;
void devices_reset(const Rom& rom);
void devices_boot(uint8_t* main);
void set_touch(int x, int y);  // on the lower screen; -1: not touched
bool touched();
constexpr int kHeardRate = 16000;
void hear(std::span<const int16_t> sound);  // what the microphone takes, one channel; it is used as the game's time goes by
bool listens();                             // the game has been asking for it
int64_t clock_now();                        // cycles at 33.5 MHz
void set_clock(int64_t seconds_since_2000);
uint32_t card_status();
void card_command_byte(uint32_t at, uint8_t value);
bool card_start(uint32_t control);
uint32_t card_read(bool& over);
void save_write(uint16_t control, uint8_t value);
uint8_t save_read();
void wire_write(uint16_t control, uint8_t value);
uint8_t wire_read();
uint16_t clock_lines();
void clock_write(uint16_t value, int64_t seconds);

// ---- the sound (sound.cpp)
extern std::vector<int16_t> sound;  // left and right, 32768 pairs a second: whoever plays it empties it
void sound_reset();
void sound_until(int64_t time);  // by the ARM7's clock
uint16_t sound_read(uint32_t at);
void sound_write(uint32_t at, uint16_t value);

// ---- the 3D part (solid.cpp)
extern std::array<uint32_t, 256 * 192> solid;
// Better than the console: `fineness` times its points, across and down (1: as it is), and textures without squares.
// What a game can read back stays the console's size.
extern int fineness;
extern bool smooth_textures;
extern bool smooth_edges;    // drawn twice as fine as shown: `fineness` is of the picture shown times two then
// A wider view of the 3D: this many points more on each side of the screen, or 0. The game does not know.
constexpr int kSide = 43;    // 342 by 192: 16:9
extern int side;
extern std::vector<uint32_t> solid_fine;  // the 3D part so, when fineness > 1
struct FinePicture {
  int screen = 0;  // the one with the 3D part: 0 none (the picture has all there is), 1 upper, 2 lower
  int scale = 1, wide = 256;     // the points across; more than 256 with a wider view
  std::vector<uint32_t> pixels;  // wide * scale by 192 * scale
};
// More pictures than the game makes, by moving its 3D part of the way from one to the next. For each picture of the
// console: 0 none more, 1 to 4 pictures (60 to 240 a second). The 3D is then shown up to a picture of the game later
constexpr int kMostPictures = 4;
extern int pictures_each;
extern int solid_views;  // the last picture's: 1 when nothing moves
extern std::array<const std::vector<uint32_t>*, kMostPictures> solid_view;
extern std::array<FinePicture, kMostPictures> fine_pictures;  // `solid_views` of them
void solid_reset();
void solid_command(uint32_t at, uint32_t value);
uint32_t solid_status();
void solid_clear_error();
uint32_t solid_read(uint32_t at);
void solid_swap();
void solid_draw();

// ---- the screens (video.cpp)
void video_reset();
void video_register_written(int engine, uint32_t offset);
void draw_line(int line, Picture& picture);

}  // namespace ds
