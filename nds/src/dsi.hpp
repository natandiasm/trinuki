// What dsi.cpp and nand.cpp share.
#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "ds.hpp"

namespace ds {

void keep_going();

struct Sha1 {
  uint32_t words[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  uint64_t bits = 0;
  std::array<uint8_t, 64> rest{};
  uint32_t rest_size = 0;
  void add(std::span<const uint8_t> bytes);
  void finish(uint8_t* sum);  // 20 bytes; it can go on from there, as the system's does
};
void sha1(std::span<const uint8_t> bytes, uint8_t* sum);

// AES with a key of 128 bits, one way only, the lowest byte first as the DSi's engine takes everything
struct Cipher {
  std::array<uint8_t, 176> round{};
  void set_key(const uint8_t* key);
  void encrypt(const uint8_t* from, uint8_t* to) const;
};

// 128 bytes each, the highest first: `value` to that power, what is left of it by `by`
void power_of_65537(const uint8_t* value, const uint8_t* by, uint8_t* out);

void console_settings(uint8_t* to, uint8_t country, uint8_t languages, const uint8_t* player);  // 0x128 bytes
void device_list(const Rom& rom, uint8_t* to);  // 0x400 bytes: the parts of the disk the game may use

}  // namespace ds
