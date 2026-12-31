// What of memory is code: from where it is entered, along every way it can take.
#include <algorithm>
#include <map>
#include <set>

#include "arm_decode.h"
#include "ds.hpp"
#include "thumb_decode.h"

namespace ds {

using armv4t::Cond;
using armv4t::Instr;
using armv4t::IrOp;

bool is_exception_load(const Instr& i) { return i.op == IrOp::LDM && i.block.s_bit && (i.block.reg_list & 0x8000 || !i.block.reg_list); }

Code find_code(const Reader& memory, uint32_t start, bool thumb) {
  constexpr uint32_t kLongest = 0x4000, kFar = 0x800;  // bytes; how far beyond the rest a branch still stays inside
  const uint32_t step = thumb ? 2 : 4;
  std::map<uint32_t, Instr> found;
  std::set<uint32_t> ahead{start}, entries{start}, calls, literals;
  uint32_t top = start;
  bool whole = true;

  while (!ahead.empty()) {
    uint32_t pc = *ahead.begin();
    ahead.erase(ahead.begin());
    if (pc > top + kFar || pc - start >= kLongest) {
      calls.insert(pc | (thumb ? 1 : 0));
      continue;
    }
    while (!found.count(pc)) {
      const uint8_t* p = pc - start < kLongest ? memory(pc) : nullptr;
      if (!p) {
        whole = false;
        break;
      }
      const uint32_t raw = thumb ? uint32_t(p[0] | p[1] << 8) : uint32_t(p[0] | p[1] << 8 | p[2] << 16) | uint32_t(p[3]) << 24;
      const Instr i = thumb ? armv4t::ThumbDecoder::decode(uint16_t(raw), pc) : armv4t::ArmDecoder::decode(raw, pc);
      if (i.is_undefined || i.op == IrOp::Undefined) whole = false;
      // the first one is kept whatever it is, so that there is something to run
      if (!whole && (i.is_undefined || i.op == IrOp::Undefined) && !found.empty()) break;
      found.emplace(pc, i);
      const uint32_t next = pc + step;
      top = std::max(top, next);
      const bool always = i.cond == Cond::AL;
      bool ends = i.is_undefined || i.op == IrOp::Undefined;

      switch (i.op) {
        case IrOp::B:
          if (i.branch_target >= start && i.branch_target - start < kLongest) ahead.insert(i.branch_target), entries.insert(i.branch_target);
          else calls.insert(i.branch_target | (thumb ? 1 : 0));
          ends = always;
          break;
        case IrOp::BL:
          calls.insert(i.branch_target), entries.insert(next);
          break;
        case IrOp::BLX_imm:
          calls.insert(i.branch_target | 1), entries.insert(next);
          break;
        case IrOp::BL_suffix:
          if (const auto before = found.find(pc - 2); before != found.end() && before->second.op == IrOp::BL_prefix) {
            const uint32_t target = before->second.branch_target + i.swi_imm;
            calls.insert(i.branch_exchange ? target & ~3u : target | 1);
          }
          entries.insert(next);
          break;
        case IrOp::BLX_reg: case IrOp::SWI: case IrOp::MCR: entries.insert(next); break;
        case IrOp::BX: ends = always; break;
        case IrOp::LDR:
          if (i.mem.rn == 15 && !i.mem.by_register) {
            const uint32_t base = thumb ? (pc + 4) & ~3u : pc + 8, at = i.mem.add ? base + i.mem.imm_offset : base - i.mem.imm_offset;
            if (const uint8_t* q = memory(at & ~3u)) literals.insert(uint32_t(q[0] | q[1] << 8 | q[2] << 16) | uint32_t(q[3]) << 24);
          }
          if (i.rd == 15) ends = always;
          break;
        case IrOp::LDM:
          if (i.block.reg_list & 0x8000 || !i.block.reg_list) ends = always;
          break;
        default:
          if (i.is_pc_writing) {
            ends = always;
            // `mov lr, pc` before it: it comes back
            entries.insert(next);
          }
      }
      if (!always) entries.insert(next);
      if (ends) break;
      pc = next;
    }
  }

  Code code;
  code.start = start, code.end = start, code.thumb = thumb, code.whole = whole;
  for (auto& [pc, i] : found) code.instructions.push_back(i), code.end = std::max(code.end, pc + step);
  for (uint32_t e : entries)
    if (found.count(e)) code.entries.push_back(e);
  code.calls.assign(calls.begin(), calls.end());
  code.literals.assign(literals.begin(), literals.end());
  return code;
}

}  // namespace ds
