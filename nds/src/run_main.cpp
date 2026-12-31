// dsrun: plays a game without a window, and says how it went.
#include <dlfcn.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>

#include "ds.hpp"

namespace {

struct Press {
  uint32_t buttons = 0;
  int x = -1, y = -1;
};
// "60:A,65:,120:A+Right,200:@128x96": from which picture on, which buttons, or where the screen is touched
std::map<int, Press> script(const std::string& text) {
  static const char* kNames[] = {"A", "B", "Select", "Start", "Right", "Left", "Up", "Down", "R", "L", "X", "Y"};
  std::map<int, Press> out;
  std::istringstream steps(text);
  for (std::string step; std::getline(steps, step, ',');) {
    const size_t colon = step.find(':');
    if (colon == std::string::npos) continue;
    Press pressed;
    std::istringstream names(step.substr(colon + 1));
    for (std::string name; std::getline(names, name, '+');) {
      if (name[0] == '@') std::sscanf(name.c_str(), "@%dx%d", &pressed.x, &pressed.y);
      for (int i = 0; i < 12; ++i)
        if (name == kNames[i]) pressed.buttons |= 1u << i;
    }
    out[std::atoi(step.c_str())] = pressed;
  }
  return out;
}

void save(const std::filesystem::path& path, const ds::Picture& p) {
  std::ofstream out(path, std::ios::binary);
  out << "P6\n256 384\n255\n";
  for (const auto* screen : {&p.top, &p.bottom})
    for (uint32_t v : *screen) out.put(char(v)).put(char(v >> 8)).put(char(v >> 16));
}

void save_wave(const std::string& path, const std::vector<int16_t>& heard) {
  const uint32_t bytes = uint32_t(heard.size() * 2);
  const uint32_t head[11] = {0x46464952, 36 + bytes, 0x45564157, 0x20746D66, 16, 0x00020001, 32768, 32768 * 4, 0x00100004, 0x61746164, bytes};
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(head), sizeof head);
  out.write(reinterpret_cast<const char*>(heard.data()), bytes);
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> files;
  std::string shots, press, seen, wave, saved, looks;
  int frames = 600, every = 60;
  bool interpret = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const bool more = i + 1 < argc;
    if (a == "--interpret") interpret = true;
    else if (a == "--frames" && more) frames = std::atoi(argv[++i]);
    else if (a == "--shot" && more) shots = argv[++i];
    else if (a == "--every" && more) every = std::max(1, std::atoi(argv[++i]));
    else if (a == "--press" && more) press = argv[++i];
    else if (a == "--wave" && more) wave = argv[++i];
    else if (a == "--save" && more) saved = argv[++i];
    else if (a == "--card" && more) ds::card_path = argv[++i];
    else if (a == "--camera" && more) looks = argv[++i];
    else if (a == "--seen" && more) seen = argv[++i];
    else if (a == "--fine" && more) ds::fineness = std::clamp(std::atoi(argv[++i]), 1, 8);
    else if (a == "--each" && more) ds::pictures_each = std::clamp(std::atoi(argv[++i]), 0, ds::kMostPictures);
    else if (a == "--smooth") ds::smooth_textures = true;
    else if (a == "--edges") ds::smooth_edges = true;
    else if (a == "--round") ds::round_models = true;
    else if (a == "--wide") ds::side = ds::kSide;
    else files.push_back(a);
  }
  if (files.empty() || files.size() > 2) {
    std::fputs("dsrun game.nds [game.so] [--interpret] [--frames 600] [--shot folder] [--every 60] [--press 60:A,65:] [--seen game.seen] [--wave sound.wav] [--save game.sav] [--card card.img] [--camera 640x480.yuyv] [--fine 1-8] [--each 0-4] [--smooth] [--edges] [--round] [--wide]\n", stderr);
    return 2;
  }
  std::string why;
  const auto rom = ds::load_rom(files[0], why);
  if (!rom) {
    std::fprintf(stderr, "dsrun: %s: %s\n", files[0].c_str(), why.c_str());
    return 1;
  }
  if (std::ifstream in(saved, std::ios::binary); !saved.empty() && in) ds::save.assign(std::istreambuf_iterator<char>(in), {});
  ds::reset(*rom);
  if (auto file = ds::read_file(looks); !looks.empty()) ds::see(file);
  if (files.size() == 2 && !interpret) {
    void* library = dlopen(std::filesystem::absolute(files[1]).c_str(), RTLD_NOW);
    const auto module = library ? reinterpret_cast<const DsModule* (*)()>(dlsym(library, "ds_module")) : nullptr;
    if (!module) why = library ? "this is not a game's code" : dlerror();
    if (!module || !ds::attach(module(), rom->sha256, why)) {
      std::fprintf(stderr, "dsrun: %s: %s\n", files[1].c_str(), why.c_str());
      return 1;
    }
  }
  const auto steps = script(press);
  if (!shots.empty()) std::filesystem::create_directories(shots);

  static ds::Picture picture;
  std::string pictures;  // the hash of all of them, one after another
  double total = 0, worst = 0;
  std::vector<int16_t> heard;
  for (int f = 0; f < frames; ++f) {
    if (const auto it = steps.find(f); it != steps.end()) ds::set_buttons(it->second.buttons), ds::set_touch(it->second.x, it->second.y);
    const auto before = std::chrono::steady_clock::now();
    ds::run_frame(picture);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count();
    total += ms, worst = std::max(worst, ms);
    std::string bytes(reinterpret_cast<const char*>(&picture), sizeof picture);
    bytes += pictures;
    pictures = ds::sha256({reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()});
    heard.insert(heard.end(), ds::sound.begin(), ds::sound.end()), ds::sound.clear();
    if (!shots.empty() && (f + 1) % every == 0) {
      char name[32];
      std::snprintf(name, sizeof name, "%05d.ppm", f + 1);
      save(std::filesystem::path(shots) / name, picture);
      for (int view = 0; view < ds::solid_views; ++view) {
        const ds::FinePicture& fine = ds::fine_pictures[size_t(view)];
        if (!fine.screen) continue;
        std::snprintf(name, sizeof name, "%05d-fine%d.ppm", f + 1, view + 1);
        std::ofstream out(std::filesystem::path(shots) / name, std::ios::binary);
        out << "P6\n" << fine.wide * fine.scale << " " << 192 * fine.scale << "\n255\n";
        for (uint32_t c : fine.pixels) out.put(char(c)).put(char(c >> 8)).put(char(c >> 16));
      }
    }
  }
  uint64_t executed = 0, interpreted = 0;
  for (const auto& p : ds::processors) executed += p.executed, interpreted += p.interpreted;
  std::printf("pictures %s\n", pictures.c_str());
  std::printf("sound    %s\n", ds::sha256({reinterpret_cast<const uint8_t*>(heard.data()), heard.size() * 2}).c_str());
  std::printf("native %.2f %%, %.2f ms a picture (worst %.2f), %.2f million instructions a picture\n",
              executed ? 100.0 * double(executed - std::min(executed, interpreted)) / double(executed) : 0, total / frames, worst,
              double(executed) / frames / 1e6);
  if (!seen.empty() && !ds::save_seen(seen, ds::seen_code())) std::fprintf(stderr, "dsrun: %s cannot be written\n", seen.c_str());
  if (!wave.empty()) save_wave(wave, heard);
  if (!saved.empty() && ds::save_changed) std::ofstream(saved, std::ios::binary).write(reinterpret_cast<const char*>(ds::save.data()), std::streamsize(ds::save.size()));
  for (int c = 0; c < 2; ++c)
    if (ds::processors[c].dead) return 3;
}
