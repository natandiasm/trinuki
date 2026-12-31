// cost_policy.hpp - the consumer's answer to "what does this instruction cost?"
//
// The core lowers ARM and Thumb instructions; it does not know what they cost
// on a given machine. A code generator asks a CostPolicy and prints what it
// answers. No timing value of any console belongs in this repository.
//
// There are two ways to use it:
//
//  - cycles() is a number known at translation time. A generator that charges
//    a whole block at once adds it up over the block's instructions.
//  - The other functions return C text, for a generator that keeps an account
//    for each instruction while the generated code runs. A policy with costs
//    that depend on addresses or operands overrides these.
//
// For one instruction the generator calls, in this order:
//   open      declare the account; from here on it covers an instruction
//             that is fetched but whose condition fails
//   execute   the condition passed
//   transfer  once for each data transfer, before it
//   multiply  once for a multiply, before the registers change
//   total     an expression for the whole cost, once on every way out
//   settle    after a total that is charged before a call, so that a second
//             total for the same instruction, after the call, yields zero
// An instruction for which open is not called is charged with unopened.
//
// The default charges one cycle for every instruction and nothing else.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace armv4t { struct Instr; }

namespace arm_recomp {

// One data transfer. The first one of an instruction is nonsequential (an
// N-cycle in ARM's bus vocabulary); those that follow it in a burst are
// sequential (S-cycles).
struct CostTransfer {
    std::string address;  // C expression
    unsigned bytes;       // 1, 2 or 4
    bool sequential;
};

// How control leaves the instruction.
enum class CostExit {
    Next,             // to the following instruction, executed or not
    Branch,           // a branch instruction, taken
    WritesPc,         // any other instruction that wrote the PC
    ExceptionReturn,  // wrote the PC and restored the saved status register
};

class CostPolicy {
public:
    virtual ~CostPolicy() = default;

    // Cost known at translation time. `executed` is false when the
    // instruction is fetched but its condition fails.
    virtual uint32_t cycles(const armv4t::Instr& ins, bool executed) const {
        (void)ins;
        (void)executed;
        return 1u;
    }

    // `pc` identifies the instruction, so names derived from it are unique in
    // a function. Statements end in a newline and start with `indent`.
    virtual std::string open(const armv4t::Instr& ins, uint32_t pc,
                             const std::string& indent) const {
        return indent + "uint32_t " + account(pc) + " = " +
               literal(cycles(ins, false)) + ";\n";
    }
    virtual std::string execute(const armv4t::Instr& ins, uint32_t pc,
                                const std::string& indent) const {
        const uint32_t cost = cycles(ins, true);
        if (cost == cycles(ins, false)) return {};
        return indent + account(pc) + " = " + literal(cost) + ";\n";
    }
    virtual std::string transfer(const armv4t::Instr&, uint32_t /*pc*/,
                                 const CostTransfer&,
                                 const std::string& /*indent*/) const {
        return {};
    }
    virtual std::string multiply(const armv4t::Instr&, uint32_t /*pc*/,
                                 const std::string& /*indent*/) const {
        return {};
    }
    virtual std::string settle(const armv4t::Instr&, uint32_t pc,
                               const std::string& indent) const {
        return indent + account(pc) + " = 0u;\n";
    }
    // `target` is a C expression for the new PC, with bit 0 set for Thumb. It
    // is empty for Next.
    virtual std::string total(const armv4t::Instr&, uint32_t pc, CostExit,
                              const std::string& /*target*/) const {
        return account(pc);
    }
    // The same for an instruction that has no account. Next means here that it
    // did not execute.
    virtual std::string unopened(const armv4t::Instr& ins, uint32_t /*pc*/,
                                 CostExit exit,
                                 const std::string& /*target*/) const {
        return literal(cycles(ins, exit != CostExit::Next));
    }

    static const CostPolicy& constant() {
        static const CostPolicy policy;
        return policy;
    }

protected:
    static std::string account(uint32_t pc) {
        char text[24];
        std::snprintf(text, sizeof text, "_cost_%08X",
                      static_cast<unsigned>(pc));
        return text;
    }
    static std::string literal(uint32_t value) {
        return std::to_string(value) + "u";
    }
};

}  // namespace arm_recomp
