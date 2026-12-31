// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>

namespace arm_recomp {

// The m of a multiply on the ARM7TDMI: how many internal cycles the multiplier
// array works on `operand`, which is Rs (for Thumb MUL the old Rd).
//
// ARM7TDMI Technical Reference Manual r4p1, ARM DDI 0210C, section 6.20, notes
// to Table 6-23 (p. 6-29): m is 1 if bits [31:8] of the multiplier operand are
// all zero or all one, else 2 for bits [31:16], else 3 for bits [31:24],
// else 4.
//
// The manual does not tell signed from unsigned multiplies, and the ARM
// Architecture Reference Manual (ARM DDI 0100I, chapter A4, "Early
// termination" under MUL, UMULL and the others) leaves the kind of early
// termination to the implementation. GBATEK, "ARM Opcodes: Multiply and
// Multiply-Accumulate", gives it for this CPU: UMULL and UMLAL end early on
// leading zeros only, the other multiplies on leading zeros or ones.
// `leading_ones_count` is false for those two.
constexpr std::uint32_t multiplier_cycles(std::uint32_t operand,
                                          bool leading_ones_count) noexcept {
    for (std::uint32_t m = 1; m < 4; ++m) {
        const std::uint32_t upper = operand >> (8 * m);  // bits [31:8m]
        const std::uint32_t all_one = 0xFFFF'FFFFu >> (8 * m);
        if (upper == 0 || (leading_ones_count && upper == all_one)) return m;
    }
    return 4;
}

}  // namespace arm_recomp
