#pragma once

#include "picanative/shadergen.hpp"

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace picanative::shadergen {

// program_key reads the whole program, and a game sends its programs again each time it changes from one to another,
// many times a picture. Those met are kept with their key, and told by their words
class ProgramKeys {
public:
  // unit.key made right, if it is not
  void find(const pica::ShaderUnit& unit) {
    if (!unit.key_stale) return;
    const uint64_t sum = summed(unit);
    for (size_t i = 0; i < known_.size(); ++i) {
      const Known& k = *known_[i];
      if (k.sum != sum || k.entry_point != unit.entry_point || k.program != unit.program || k.descriptors != unit.descriptors) continue;
      unit.key = k.key, unit.key_stale = false;
      if (i) std::swap(known_[i], known_[i / 2]); // those used most come first
      return;
    }
    if (known_.size() < kMost) known_.push_back(std::make_unique<Known>());
    Known& k = *known_.back(); // full: the last, among those used least
    k.sum = sum, k.entry_point = unit.entry_point, k.program = unit.program, k.descriptors = unit.descriptors;
    k.key = program_key(unit);
  }

private:
  static constexpr size_t kMost = 48; // about 17 KB each
  struct Known {
    uint64_t sum = 0, key = 0;
    uint32_t entry_point = 0;
    decltype(pica::ShaderUnit::program) program;
    decltype(pica::ShaderUnit::descriptors) descriptors;
  };
  static uint64_t summed(const pica::ShaderUnit& unit) {
    // four sums side by side, two words at a time
    uint64_t s[4] = {1, 2, 3, unit.entry_point};
    const auto add = [&s](const auto& words) {
      const auto* at = reinterpret_cast<const uint8_t*>(words.data());
      for (size_t i = 0; i + 32 <= sizeof words; i += 32)
        for (int l = 0; l < 4; ++l) {
          uint64_t w;
          std::memcpy(&w, at + i + l * 8, 8);
          s[l] = (s[l] ^ w) * 0x9E3779B97F4A7C15ull;
          s[l] ^= s[l] >> 29;
        }
    };
    add(unit.program), add(unit.descriptors);
    return s[0] ^ s[1] * 3 ^ s[2] * 5 ^ s[3] * 7;
  }
  std::vector<std::unique_ptr<Known>> known_;
};

} // namespace picanative::shadergen
