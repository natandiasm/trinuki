#pragma once
#include "ds.hpp"

namespace ds {

struct Converted {
  size_t chunks = 0, instructions = 0;
};
// Writes the C of a game's code into `folder`: what `seen` holds, and what can be reached from there in memory as it is now,
// and in the code the game brings in later.
Converted write_code(const Rom& rom, const std::vector<Seen>& seen, const std::filesystem::path& folder);

}  // namespace ds
