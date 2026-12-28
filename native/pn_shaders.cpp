// libpn_shaders.so <translations file> <shader binary or folder>...: picanative's tools/shaders.cpp, but run by the
// translator inside the APK's own libpicanative_engine.so. The engine refuses a file written by another build of the
// translator, and that build's sources are not published; its C++ functions are exported, so they are called here.
// Its ShaderUnit is larger than the published one: units are handled by address only, their size measured from what
// read_dvlb returns.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

namespace picanative {
namespace pica {
struct ShaderUnit { uint8_t first; }; // opaque
}
namespace shadergen {
using Translations = std::unordered_map<uint64_t, std::string>;
std::vector<pica::ShaderUnit> read_dvlb(const uint8_t *data, size_t size, uint32_t &geometry, uint64_t *);
uint64_t program_key(const pica::ShaderUnit &unit);
std::string vertex_function(const pica::ShaderUnit &unit, const std::string &name, bool);
bool save_translations(const std::string &path, const Translations &translations);
} // namespace shadergen
} // namespace picanative
using namespace picanative;

// the vertex shaders (DVLE of type 0) of a DVLB, counted as read_dvlb keeps them
static size_t vertex_shaders(const std::vector<uint8_t> &d) {
  const auto word = [&](size_t at) {
    uint32_t v = 0;
    if (at + 4 <= d.size()) std::memcpy(&v, &d[at], 4);
    return v;
  };
  size_t count = 0;
  const uint32_t shaders = word(4);
  for (uint32_t s = 0; s < shaders && s < 256; ++s) {
    const size_t dvle = word(8 + size_t{s} * 4);
    if (dvle + 12 <= d.size() && std::memcmp(&d[dvle], "DVLE", 4) == 0 && d[dvle + 6] == 0) ++count;
  }
  return count;
}

int main(int argc, char **argv) {
  if (argc < 3) return std::fprintf(stderr, "usage: pn_shaders <translations file> <shader binary or folder>...\n"), 2;
  std::vector<std::filesystem::path> files;
  for (int i = 2; i < argc; ++i) {
    if (!std::filesystem::is_directory(argv[i])) files.emplace_back(argv[i]);
    else
      for (const auto &entry : std::filesystem::directory_iterator(argv[i])) files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  shadergen::Translations translations;
  uint32_t binaries = 0, programs = 0, geometry = 0, skipped = 0;
  for (const auto &file : files) {
    std::ifstream in(file, std::ios::binary);
    const std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto units = shadergen::read_dvlb(data.data(), data.size(), geometry, nullptr);
    const size_t bytes = units.size(), count = vertex_shaders(data);
    if (!bytes) continue;
    // not a whole number of units: this engine reads the file differently; the game translates it as it runs instead
    if (!count || bytes % count || bytes / count < 0x4818) { ++skipped; continue; }
    ++binaries;
    for (size_t i = 0; i < count; ++i, ++programs) {
      const pica::ShaderUnit &unit = units[i * (bytes / count)];
      const uint64_t key = shadergen::program_key(unit);
      if (!translations.count(key)) translations.emplace(key, shadergen::vertex_function(unit, "vsu", false));
    }
  }
  if (!shadergen::save_translations(argv[1], translations)) return std::fprintf(stderr, "pn_shaders: cannot write %s\n", argv[1]), 1;
  std::printf("pn_shaders: %u binaries, %u vertex programs (%zu different), %u geometry shaders left out, %u files skipped\n",
              binaries, programs, translations.size(), geometry, skipped);
}
