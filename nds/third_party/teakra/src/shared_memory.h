#pragma once
#include <array>
#include "common_types.h"

namespace Teakra {
// (Trinuki: the memory is the console's own, in 16 blocks of 32 KB that the game moves about: the program's eight, then the
// data's)
struct SharedMemory {
    std::array<u8*, 16> pages{};

    u16 ReadWord(u32 word_address) const {
        const u8* at = pages[(word_address >> 14) & 15] + (word_address & 0x3FFF) * 2;
        return at[0] | ((u16)at[1] << 8);
    }
    void WriteWord(u32 word_address, u16 value) {
        u8* at = pages[(word_address >> 14) & 15] + (word_address & 0x3FFF) * 2;
        at[0] = value & 0xFF;
        at[1] = value >> 8;
    }
};
} // namespace Teakra
