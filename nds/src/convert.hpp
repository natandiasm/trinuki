#pragma once
#include "ds.hpp"

namespace ds {

struct Converted {
  size_t chunks = 0, instructions = 0;
};
// Writes the C of a game's code into `folder`: what `seen` holds, and what can be reached from there in memory as it is now.
Converted write_code(const std::string& rom_sha256, const std::vector<Seen>& seen, const std::filesystem::path& folder);

}  // namespace ds
