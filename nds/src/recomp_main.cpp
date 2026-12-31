// dsrecomp: from a game to a library of native code.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>

#include "convert.hpp"

namespace {

namespace fs = std::filesystem;

// as many compilers at once as there are processors and memory for
unsigned at_once() {
  unsigned n = std::max(1u, std::thread::hardware_concurrency());
  std::ifstream in("/proc/meminfo");
  for (std::string name, unit; in >> name;) {
    long long kb;
    if (!(in >> kb)) break;
    std::getline(in, unit);
    if (name == "MemAvailable:") n = std::min(n, std::max(1u, unsigned(kb / (450 << 10))));
  }
  return n;
}

std::string hash_of(const fs::path& file, const std::string& how) {
  std::vector<uint8_t> all = ds::read_file(file);
  all.insert(all.end(), how.begin(), how.end());
  return ds::sha256(all).substr(0, 32);
}

}  // namespace

int main(int argc, char** argv) {
  std::string rom_path, out_path, seen_path, kept_path, compiler = "clang", flags = "-O1", link_flags, headers = DS_INCLUDE, core_headers = DS_CORE_INCLUDE;
  int frames = 600;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const bool more = i + 1 < argc;
    if (a == "-o" && more) out_path = argv[++i];
    else if (a == "--seen" && more) seen_path = argv[++i];
    else if (a == "--cc" && more) compiler = argv[++i];
    else if (a == "--cflags" && more) flags = argv[++i];
    else if (a == "--ldflags" && more) link_flags = argv[++i];
    else if (a == "--include" && more) headers = core_headers = argv[++i];
    else if (a == "--keep" && more) kept_path = argv[++i];
    else if (a == "--frames" && more) frames = std::atoi(argv[++i]);
    else if (rom_path.empty() && a[0] != '-') rom_path = a;
    else rom_path.clear(), i = argc;
  }
  if (rom_path.empty() || out_path.empty()) {
    std::fputs("dsrecomp game.nds -o game.so [--seen game.seen] [--frames 600] [--keep folder of what is compiled]\n"
               "         [--cc clang] [--cflags -O1] [--ldflags ...] [--include folder of the headers]\n", stderr);
    return 2;
  }
  std::setvbuf(stdout, nullptr, _IOLBF, 4096);
  std::string why;
  const auto rom = ds::load_rom(rom_path, why);
  if (!rom) {
    std::fprintf(stderr, "dsrecomp: %s: %s\n", rom_path.c_str(), why.c_str());
    return 1;
  }

  // Many games copy their code to where it runs. So the game is played for a while first, with buttons pressed here and
  // there, to see what is where.
  std::puts("translating the code");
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

  const fs::path folder = out_path + ".c", kept = kept_path.empty() ? folder : fs::path(kept_path);
  fs::remove_all(folder);
  fs::create_directories(kept);
  const auto made = ds::write_code(*rom, seen, folder);
  std::printf("%zu pieces of code, %zu instructions\n", made.chunks, made.instructions);

  const std::string options = " " + flags + " -std=gnu11 -fPIC -fvisibility=hidden -w -I '" + headers + "' -I '" + core_headers + "' ";
  struct Part {
    fs::path source, object;
  };
  std::vector<Part> parts, missing;
  std::set<std::string> objects;
  for (const auto& e : fs::directory_iterator(folder)) {
    if (e.path().extension() != ".c") continue;
    Part p{e.path(), kept / (hash_of(e.path(), options) + ".o")};
    objects.insert(p.object.filename().string());
    parts.push_back(p);
    if (!fs::exists(p.object)) missing.push_back(p);
  }
  for (const auto& e : fs::directory_iterator(kept))  // of an earlier code
    if (e.path().extension() == ".o" && !objects.count(e.path().filename().string())) fs::remove(e.path());
  std::printf("%zu objects kept, %zu to compile\n", parts.size() - missing.size(), missing.size());
  std::atomic<size_t> next = 0;
  std::atomic<bool> failed = false;
  std::vector<std::thread> workers;
  for (unsigned t = 0; t < at_once(); ++t)
    workers.emplace_back([&] {
      for (size_t i; !failed && (i = next++) < missing.size();) {
        const std::string object = missing[i].object.string(), part = object + ".part";
        if (std::system(("'" + compiler + "'" + options + "-c '" + missing[i].source.string() + "' -o '" + part + "'").c_str())) {
          failed = true;
          break;
        }
        std::error_code wrong;
        fs::rename(part, object, wrong);
        if (wrong) {
          failed = true;
          break;
        }
        std::printf("compiled %s\n", missing[i].source.filename().c_str());
      }
    });
  for (auto& w : workers) w.join();
  std::string link = "'" + compiler + "' -shared -Wl,-s -o '" + out_path + "'";
  for (const auto& p : parts) link += " '" + p.object.string() + "'";
  if (failed || std::system((link + " " + link_flags).c_str())) {
    std::fputs("dsrecomp: the code could not be compiled\n", stderr);
    return 1;
  }
  if (!std::getenv("DS_KEEP")) fs::remove_all(folder);
}
