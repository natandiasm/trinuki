// dsrecomp: from a game to a library of native code.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "convert.hpp"

int main(int argc, char** argv) {
  namespace fs = std::filesystem;
  std::string rom_path, out_path, seen_path, compiler = "clang";
  int frames = 600;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const bool more = i + 1 < argc;
    if (a == "-o" && more) out_path = argv[++i];
    else if (a == "--seen" && more) seen_path = argv[++i];
    else if (a == "--cc" && more) compiler = argv[++i];
    else if (a == "--frames" && more) frames = std::atoi(argv[++i]);
    else if (rom_path.empty() && a[0] != '-') rom_path = a;
    else rom_path.clear(), i = argc;
  }
  if (rom_path.empty() || out_path.empty()) {
    std::fputs("dsrecomp game.nds -o game.so [--seen game.seen] [--frames 600] [--cc clang]\n", stderr);
    return 2;
  }
  std::string why;
  const auto rom = ds::load_rom(rom_path, why);
  if (!rom) {
    std::fprintf(stderr, "dsrecomp: %s: %s\n", rom_path.c_str(), why.c_str());
    return 1;
  }

  // Many games copy their code to where it runs. So the game is played for a while first, with buttons pressed here and
  // there, to see what is where.
  ds::reset(*rom);
  static ds::Picture picture;
  uint32_t random = 1;
  for (int f = 0; f < frames; ++f) {
    if (f >= 120 && f % 12 == 0) random = random * 1664525 + 1013904223, ds::set_buttons(random >> 16 & 1 ? 1u << (random >> 20) % 12 : 0);
    ds::run_frame(picture), ds::sound.clear();
  }
  std::vector<ds::Seen> seen = ds::seen_code();
  if (!seen_path.empty())
    for (auto& s : ds::load_seen(seen_path)) seen.push_back(std::move(s));

  const fs::path folder = out_path + ".c";
  fs::remove_all(folder);
  const auto made = ds::write_code(rom->sha256, seen, folder);
  std::printf("%zu pieces of code, %zu instructions\n", made.chunks, made.instructions);
  std::fflush(stdout);

  std::vector<std::string> sources;
  for (const auto& e : fs::directory_iterator(folder)) sources.push_back(e.path().string());
  const std::string options = std::string(" -std=gnu11 -O2 -fPIC -fvisibility=hidden -w -I '") + DS_INCLUDE + "' -I '" + DS_CORE_INCLUDE + "' ";
  std::atomic<size_t> next = 0;
  std::atomic<bool> failed = false;
  std::vector<std::thread> workers;
  for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); ++t)
    workers.emplace_back([&] {
      for (size_t i; (i = next++) < sources.size();)
        if (std::system((compiler + options + "-c '" + sources[i] + "' -o '" + sources[i] + ".o'").c_str())) failed = true;
    });
  for (auto& w : workers) w.join();
  std::string link = compiler + " -shared -o '" + out_path + "'";
  for (const auto& s : sources) link += " '" + s + ".o'";
  if (failed || std::system(link.c_str())) {
    std::fputs("dsrecomp: the code could not be compiled\n", stderr);
    return 1;
  }
  if (!std::getenv("DS_KEEP")) fs::remove_all(folder);
}
