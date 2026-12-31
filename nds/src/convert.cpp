// From code in memory to C.
#include "convert.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "arm_codegen.h"
#include "interpreter.h"

namespace ds {

using armv4t::Cond;
using armv4t::Instr;
using armv4t::IrOp;

namespace {

struct Piece {
  int core;
  Code code;
  std::vector<uint8_t> bytes;
  std::set<uint32_t> entries;
};

enum : uint8_t { kN = 8, kZ = 4, kC = 2, kV = 1, kAll = 15 };

// the flags an instruction reads, and those it surely sets
struct Flags {
  uint8_t reads = 0, sets = 0;
};
Flags flags_of(const Instr& i) {
  static constexpr uint8_t kReads[16] = {kZ, kZ, kC, kC, kN, kN, kV, kV, kC | kZ, kC | kZ, kN | kV, kN | kV, kAll & ~kC, kAll & ~kC, 0, 0};
  Flags f{kReads[size_t(i.cond) & 15], 0};
  const auto shift_reads = [&](const armv4t::ShiftedRegister& r) {
    if (r.type == armv4t::ShiftType::RRX || (r.type == armv4t::ShiftType::ROR && !r.by_register && r.imm_or_rs == 0)) f.reads |= kC;
  };
  switch (i.op) {
    case IrOp::ADC: case IrOp::SBC: case IrOp::RSC: f.reads |= kC; [[fallthrough]];
    case IrOp::ADD: case IrOp::SUB: case IrOp::RSB: case IrOp::CMP: case IrOp::CMN:
      if (i.op2.kind == armv4t::Op2::Kind::Shifted) shift_reads(i.op2.shifted);
      if (i.set_flags) f.sets = kAll;
      break;
    case IrOp::AND: case IrOp::EOR: case IrOp::ORR: case IrOp::BIC: case IrOp::MOV: case IrOp::MVN: case IrOp::TST: case IrOp::TEQ:
      if (i.op2.kind == armv4t::Op2::Kind::Shifted) shift_reads(i.op2.shifted);
      // the carry may stay as it was
      if (i.set_flags) f.sets = kN | kZ | kC, f.reads |= kC;
      break;
    case IrOp::MUL: case IrOp::MLA: case IrOp::UMULL: case IrOp::UMLAL: case IrOp::SMULL: case IrOp::SMLAL:
      if (i.set_flags) f.sets = kN | kZ;
      break;
    case IrOp::LDR: case IrOp::STR: case IrOp::LDRB: case IrOp::STRB: case IrOp::LDRH: case IrOp::STRH: case IrOp::LDRSB: case IrOp::LDRSH:
    case IrOp::LDRD: case IrOp::STRD:
      if (i.mem.by_register) shift_reads(i.mem.reg_offset);
      break;
    case IrOp::MRS: case IrOp::MSR: case IrOp::MRC: f.reads = kAll; break;
    default: break;
  }
  if (i.rd == 15 && f.sets) f.reads = kAll;
  if (i.cond != Cond::AL) f.sets = 0;
  return f;
}

// by instruction: whether nobody reads the flags it sets
std::vector<bool> idle_flags(const Code& code) {
  const auto& all = code.instructions;
  const uint32_t step = code.thumb ? 2 : 4;
  std::map<uint32_t, size_t> at;
  for (size_t n = 0; n < all.size(); ++n) at[all[n].pc] = n;
  std::vector<uint8_t> before(all.size(), 0), after(all.size(), 0);
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t n = all.size(); n-- > 0;) {
      const Instr& i = all[n];
      const auto to = [&](uint32_t pc) { const auto it = at.find(pc); return it == at.end() ? uint8_t(kAll) : before[it->second]; };
      uint8_t live;
      if (i.op == IrOp::B) live = uint8_t(to(i.branch_target) | (i.cond == Cond::AL ? 0 : to(i.pc + step)));
      else if (i.is_branch || i.is_pc_writing || i.is_undefined || i.op == IrOp::SWI || is_exception_load(i)) live = kAll;
      else live = to(i.pc + step);
      const Flags f = flags_of(i);
      const uint8_t first = uint8_t((live & ~f.sets) | f.reads);
      after[n] = live;
      if (first != before[n]) before[n] = first, changed = true;
    }
  }
  std::vector<bool> idle(all.size());
  for (size_t n = 0; n < all.size(); ++n) {
    const uint8_t sets = [&] { Instr always = all[n]; always.cond = Cond::AL; return flags_of(always).sets; }();
    idle[n] = sets && !(after[n] & sets) && all[n].rd != 15;
  }
  return idle;
}

bool can_write(const Instr& i) {
  switch (i.op) {
    case IrOp::STR: case IrOp::STRB: case IrOp::STRH: case IrOp::STRD: case IrOp::STM: case IrOp::SWP: case IrOp::SWPB: case IrOp::MCR: return true;
    default: return false;
  }
}
// only registers: nobody sees when exactly it ran
bool is_plain(const Instr& i) {
  switch (i.op) {
    case IrOp::LDR: case IrOp::LDRB: case IrOp::LDRH: case IrOp::LDRSB: case IrOp::LDRSH: case IrOp::LDRD: case IrOp::LDM: case IrOp::SWI: case IrOp::MRC:
    case IrOp::MSR: return false;
    case IrOp::BL_prefix: return true;
    default: return !can_write(i) && !i.is_branch && !i.is_pc_writing;
  }
}

// The generator's text for an instruction without what only serves to watch the game run, and without what is the same for
// every one of them (the caller counts the time of those that stay inside).
void lean(std::string& out, const std::string& text, const Instr& i, bool plain) {
  std::istringstream lines(text);
  char account[24];
  std::snprintf(account, sizeof account, "_cost_%08X", i.pc);
  const bool leaves = i.is_branch || i.is_pc_writing || i.op == IrOp::SWI;
  std::vector<std::string> kept;
  for (std::string line; std::getline(lines, line);) {
    const size_t at = line.find_first_not_of(' ');
    if (at == std::string::npos) continue;
    const std::string_view body = std::string_view(line).substr(at);
    if (body.starts_with("++g_insn_count") || body.starts_with("if (g_insn_hook_armed)") || body.starts_with("runtime_trace_event(") ||
        body.starts_with("if (runtime_should_yield())") || body.starts_with("/*"))
      continue;
    if ((plain || !leaves) && at == 4 && body.find(account) != std::string_view::npos) continue;
    if (const size_t cond = line.find("arm_cond_passes_i(0x"); cond != std::string::npos) line = line.substr(0, cond) + "DS_COND_" + line[cond + 20] + ") {";
    kept.push_back(line);
  }
  // where it is, at both ends: only who looks at the PC needs it
  if (!kept.empty() && kept[0].starts_with("    g_cpu.R[15] =")) kept.erase(kept.begin());
  if (kept.size() >= 2 && kept.back() == "    if (runtime_unwinding()) return;") {
    kept.pop_back();
    size_t pc = kept.size();
    while (pc-- > 0)
      if (kept[pc].starts_with("    g_cpu.R[15] =")) break;
    if (pc < kept.size()) {
      if (can_write(i)) kept.push_back("    runtime_tick(1u);\n    if (runtime_unwinding()) {" + kept[pc].substr(3) + " return; }");
      kept.erase(kept.begin() + long(pc));
    }
  }
  for (const auto& line : kept) out += line, out += '\n';
}

// they are in order
bool has(const Code& code, uint32_t pc) {
  const auto at = std::lower_bound(code.instructions.begin(), code.instructions.end(), pc, [](const Instr& i, uint32_t v) { return i.pc < v; });
  return at != code.instructions.end() && at->pc == pc;
}

std::string hex(uint32_t v) {
  char text[16];
  std::snprintf(text, sizeof text, "0x%08Xu", v);
  return text;
}

std::string function(const Piece& p, const std::string& name) {
  const uint32_t step = p.code.thumb ? 2 : 4;
  armv4t::CodegenCtx context;
  context.current_function_addr = p.code.start, context.current_function_end_addr = p.code.end;
  context.current_function_thumb = p.code.thumb, context.msr_fast_path = false;

  std::string body;
  std::set<uint32_t> here, wanted(p.entries);
  for (const Instr& i : p.code.instructions) {
    here.insert(i.pc);
    if (i.op == IrOp::B && i.branch_target >= p.code.start && i.branch_target < p.code.end) wanted.insert(i.branch_target);
  }
  uint32_t waiting = 0;  // instructions whose time is not counted yet
  const auto settle = [&] {
    if (waiting) body += "  runtime_tick(" + std::to_string(waiting) + "u);\n";
    waiting = 0;
  };
  const std::vector<bool> idle = idle_flags(p.code);
  const auto leave = [&](uint32_t pc) { settle(), body += "  g_cpu.R[15] = " + hex(pc) + "; DS.fell = 1; return;\n"; };
  for (size_t n = 0; n < p.code.instructions.size(); ++n) {
    Instr i = p.code.instructions[n];
    const bool test = i.op == IrOp::TST || i.op == IrOp::TEQ || i.op == IrOp::CMP || i.op == IrOp::CMN;
    if (wanted.count(i.pc)) settle(), body += "L_" + hex(i.pc).substr(2, 8) + ":;\n";
    if (idle[n] && test) {
      ++waiting;
      if (!here.count(i.pc + step)) leave(i.pc + step);
      continue;
    }
    if (idle[n]) i.set_flags = false;
    bool missing = false;
    const std::string text = armv4t::ArmCodegen::emit_instr(i, context, &missing);
    if (missing || i.is_undefined || is_exception_load(i)) {
      settle();
      body += "  g_cpu.R[15] = " + hex(i.pc) + "; ds_step(DS_CORE); return;\n";
      continue;
    }
    const bool plain = is_plain(i), leaves = i.is_branch || i.is_pc_writing || i.op == IrOp::SWI;
    if (!plain) settle();
    body += "  {\n";
    lean(body, text, i, plain);
    body += "  }\n";
    if (plain || (!leaves && !can_write(i))) ++waiting;
    // `bl` to the next instruction goes on; everything that ends a way has returned by now
    if (!here.count(i.pc + step)) leave(i.pc + step);
  }
  // branches to what could not be read
  for (uint32_t w : wanted)
    if (!here.count(w)) body += "L_" + hex(w).substr(2, 8) + ":;\n", leave(w);

  std::string out = "void " + name + "(void) {\n  switch (g_cpu.R[15]) {\n";
  for (uint32_t e : p.entries) out += "    case " + hex(e) + ": goto L_" + hex(e).substr(2, 8) + ";\n";
  return out + "    default: __builtin_unreachable();\n  }\n" + body + "}\n\n";
}

// Whether what was reached without having run looks like code. Zeros do not: as instructions they do nothing at all
bool credible(const Code& code, const std::vector<uint8_t>& bytes) {
  if (!code.whole) return false;
  const size_t step = code.thumb ? 2 : 4;
  size_t zeros = 0;
  for (const Instr& i : code.instructions) {
    const uint8_t* p = bytes.data() + (i.pc - code.start);
    if (std::all_of(p, p + step, [](uint8_t b) { return !b; }) && ++zeros * step >= 4) return false;
  }
  return std::all_of(code.calls.begin(), code.calls.end(), [](uint32_t c) { return (c >> 24 >= 1 && c >> 24 <= 3) || c >= 0xFFFF0000; });
}

// whether what a word points to looks like a function: it keeps where to return to, or is short and returns
bool plausible(const Code& code) {
  const auto& all = code.instructions;
  if (all.size() < 2 || all[0].cond != Cond::AL) return false;
  const bool keeps = (all[0].op == IrOp::STM && all[0].block.rn == 13 && all[0].block.reg_list & 0x4000) || (all[0].op == IrOp::STR && all[0].rd == 14 && all[0].mem.rn == 13);
  const bool returns = std::any_of(all.begin(), all.end(), [](const Instr& i) { return i.op == IrOp::BX || (i.op == IrOp::LDM && i.block.reg_list & 0x8000); });
  if (!returns || (!keeps && all.size() > 48)) return false;
  size_t always = 0;
  for (const Instr& i : all) always += i.cond == Cond::AL;
  return code.thumb || always * 10 >= all.size() * 6;
}

}  // namespace

Converted write_code(const Rom& rom, const std::vector<Seen>& seen, const std::filesystem::path& folder) {
  std::vector<Piece> pieces;
  // [core, address, Thumb]: the pieces an instruction is in
  std::map<std::tuple<int, uint32_t, bool>, std::vector<size_t>> inside;

  const auto same = [](const Piece& p, uint32_t start, const std::vector<uint8_t>& bytes) {
    const uint32_t from = std::max(start, p.code.start), to = std::min(start + uint32_t(bytes.size()), p.code.end);
    return from < to && !std::memcmp(p.bytes.data() + (from - p.code.start), bytes.data() + (from - start), to - from);
  };
  const auto add = [&](int core, Code code, std::vector<uint8_t> bytes, const std::vector<uint32_t>& entries) {
    if (const auto it = inside.find({core, code.start, code.thumb}); it != inside.end())
      for (size_t i : it->second)
        if (pieces[i].code.end >= code.end && same(pieces[i], code.start, bytes)) {
          for (uint32_t e : entries)
            if (has(pieces[i].code, e)) pieces[i].entries.insert(e);
          return false;
        }
    Piece p{core, std::move(code), std::move(bytes), {entries.begin(), entries.end()}};
    for (const Instr& i : p.code.instructions) inside[{core, i.pc, p.code.thumb}].push_back(pieces.size());
    pieces.push_back(std::move(p));
    return true;
  };

  std::vector<std::tuple<int, uint32_t, bool>> ahead;  // core, address with bit 0, whether it is only a guess
  const auto follow = [&](int core, const std::vector<uint32_t>& calls, const std::vector<uint32_t>& literals, bool guess) {
    for (uint32_t c : calls) ahead.emplace_back(core, c, guess);
    for (uint32_t w : literals)
      if (w & 1 || !(w & 3)) ahead.emplace_back(core, w, true);
  };

  // the longest first: the others are likely to be inside of them
  std::vector<const Seen*> order;
  for (const Seen& s : seen) order.push_back(&s);
  std::stable_sort(order.begin(), order.end(), [](auto* a, auto* b) { return a->bytes.size() > b->bytes.size(); });
  for (const Seen* s : order) {
    const Reader from_seen = [s](uint32_t a) { return a >= s->start && a - s->start + 3 < s->bytes.size() + 2 ? s->bytes.data() + (a - s->start) : nullptr; };
    Code code = find_code(from_seen, s->start, s->thumb);
    code.end = s->start + uint32_t(s->bytes.size());
    std::vector<uint32_t> entries = code.entries;
    for (uint32_t e : s->entries)
      if (has(code, e)) entries.push_back(e);
    const auto calls = code.calls, literals = code.literals;
    if (add(s->core, std::move(code), s->bytes, entries)) follow(s->core, calls, literals, false);
  }

  // main memory is both processors': a word there may be of either, and what it points to is of who runs the code around it
  std::map<uint32_t, int> ran;
  for (const Seen& s : seen)
    if (s.start >> 24 == 2) ran[s.start] = s.core;
  const auto whose = [&](uint32_t address) {
    auto next = ran.lower_bound(address);
    if (next == ran.end()) return ran.empty() ? -1 : std::prev(next)->second;
    if (next == ran.begin() || next->first - address < address - std::prev(next)->first) return next->second;
    return std::prev(next)->second;
  };

  // functions that memory points to: `push {..., lr}` where a word says there is code
  for (int core = 0; core < 2; ++core)
    for (uint32_t a = 0x02000000; a < 0x02400000; a += 4) {
      uint32_t w, first = 0;
      std::memcpy(&w, memory + kMain + (a & 0x3FFFFF), 4);
      if (w >> 24 != 2 && w >> 24 != 3 && w >> 24 != 1) continue;
      const uint8_t* p = code_at(core, w & ~1u);
      if (!p || w & 2 || (w >> 24 == 2 && whose(w) != core)) continue;
      if (w & 1) {
        if (p[1] == 0xB5) ahead.emplace_back(core, w, true);
      } else if (std::memcpy(&first, p, 4); first >> 16 == 0xE92D && first & 0x4000) ahead.emplace_back(core, w, true);
    }

  // what is surely called first, then the guesses
  std::stable_partition(ahead.begin(), ahead.end(), [](const auto& x) { return std::get<2>(x); });
  const std::pair<uint32_t, uint32_t> everywhere{0, 0xFFFFFFFF};
  std::set<std::pair<int, uint32_t>> done;
  // only what lies in `range`
  const auto reach = [&](std::pair<uint32_t, uint32_t> range, bool brought) {
  while (!ahead.empty()) {
    const auto [core, at, guess] = ahead.back();
    ahead.pop_back();
    if (at < range.first || at >= range.second) continue;
    if (at >> 24 > 3 && at < 0xFFFF0000) continue;
    if (guess && !brought && at >> 24 == 2 && whose(at) != core) continue;
    if (!done.emplace(core, at).second) continue;
    Code code = find_code([core = core](uint32_t a) { return code_at(core, a); }, at & ~1u, at & 1);
    if (code.instructions.empty() || code.instructions[0].is_undefined) continue;
    std::vector<uint8_t> bytes;
    bytes.reserve(code.end - code.start);
    for (uint32_t a = code.start; a < code.end; ++a) {
      const uint8_t* p = code_at(core, a);
      bytes.push_back(p ? *p : 0);
    }
    if (!credible(code, bytes) || (guess && !plausible(code))) continue;
    const auto calls = code.calls, literals = code.literals, entries = code.entries;
    if (add(core, std::move(code), std::move(bytes), entries)) follow(core, calls, literals, guess);
   }
  };
  // by how functions start, or what they come after
  const auto starts = [&](int core, uint32_t from, uint32_t to) {
    uint32_t last = 0;
    for (uint32_t at = from & ~3u; at + 4 <= to; at += 4) {
      const uint8_t* p = code_at(core, at);
      if (!p) continue;
      uint32_t w;
      std::memcpy(&w, p, 4);
      const bool returned = last == 0xE12FFF1E || (last & 0xFFFF8000) == 0xE8BD8000 || last == 0xE49DF004;
      if (p[1] == 0xB5) ahead.emplace_back(core, at | 1, true);
      if (p[3] == 0xB5) ahead.emplace_back(core, at | 3, true);
      if ((w >> 16 == 0xE92D && w & 0x4000) || w == 0xE52DE004 || returned) ahead.emplace_back(core, at, true);
      if (w & 1 || !(w & 3)) ahead.emplace_back(core, w, true);  // it points to a short one, perhaps
      last = w;
    }
  };
  reach(everywhere, false);
  for (int core = 0; core < 2; ++core) {
    const Binary& its = core ? rom.arm7 : rom.arm9;
    starts(core, its.address, its.address + uint32_t(its.bytes.size()));
    core ? starts(core, 0x037F8000, 0x03810000) : starts(core, 0x01FF8000, 0x02000000);
    reach(everywhere, false);
  }

  // What is brought in later is put where it will run, one at a time: many take the same place. What is reached from the
  // rest is found by how functions start
  for (const Overlay& o : rom.overlays) {
    const uint32_t end = o.address + uint32_t(o.bytes.size());
    std::vector<uint8_t> before;
    const auto put = [&](const std::vector<uint8_t>& bytes) {
      for (uint32_t i = 0; i < bytes.size(); ++i)
        if (const uint8_t* p = code_at(o.core, o.address + i)) const_cast<uint8_t*>(p)[0] = bytes[i];
    };
    for (uint32_t a = o.address; a < end; ++a) {
      const uint8_t* p = code_at(o.core, a);
      before.push_back(p ? *p : 0);
    }
    put(o.bytes);
    done.clear();
    starts(o.core, o.address, end);
    for (const Piece& p : pieces)
      if (p.core == o.core)
        for (uint32_t c : p.code.calls)
          if ((c & ~1u) >= o.address && (c & ~1u) < end) ahead.emplace_back(o.core, c, true);
    reach({o.address, end}, true);
    put(before);
  }

  // the same code found from halfway before it was found from its start: once is enough
  std::vector<bool> spare(pieces.size());
  for (size_t i = 0; i < pieces.size(); ++i) {
    Piece& p = pieces[i];
    for (size_t in : inside[{p.core, p.code.start, p.code.thumb}]) {
      Piece& larger = pieces[in];
      if (in == i || spare[in] || larger.code.end < p.code.end || larger.bytes.size() <= p.bytes.size() || !same(larger, p.code.start, p.bytes)) continue;
      if (!std::all_of(p.entries.begin(), p.entries.end(), [&](uint32_t e) { return has(larger.code, e); })) continue;
      larger.entries.insert(p.entries.begin(), p.entries.end());
      spare[i] = true;
      break;
    }
  }
  std::vector<Piece> kept;
  for (size_t i = 0; i < pieces.size(); ++i)
    if (!spare[i]) kept.push_back(std::move(pieces[i]));
  pieces = std::move(kept);

  std::filesystem::create_directories(folder);
  Converted result{pieces.size(), 0};
  std::ofstream table(folder / "table.c");
  table << "#include \"abi.h\"\n";
  std::string rows;
  // A piece is named after what it is, and its file chosen by where it runs: code met later comes in groups, side by side,
  // so the next conversion makes most of the other files the same, letter for letter, and they are not compiled again.
  std::vector<std::string> names;
  std::map<std::string, std::ostringstream> files;
  std::vector<size_t> by_name(pieces.size());
  size_t of_core[2] = {}, buckets[2] = {1, 1};
  for (size_t n = 0; n < pieces.size(); ++n) {
    const Piece& p = pieces[n];
    std::vector<uint8_t> all = p.bytes;
    for (uint32_t v : {p.code.start, uint32_t(p.core * 2 + p.code.thumb)})
      for (int i = 0; i < 4; ++i) all.push_back(uint8_t(v >> (8 * i)));
    names.push_back("ds_" + sha256(all).substr(0, 24));
    by_name[n] = n;
    ++of_core[p.core];
  }
  for (int core = 0; core < 2; ++core)
    while (buckets[core] * 100 < of_core[core]) buckets[core] *= 2;
  std::sort(by_name.begin(), by_name.end(), [&](size_t a, size_t b) { return names[a] < names[b]; });
  for (size_t n : by_name) {
    const Piece& p = pieces[n];
    std::ostringstream& file = files["arm" + std::to_string(p.core ? 7 : 9) + "_" + std::to_string((p.code.start >> 12) * 0x9E3779B1u >> 16 & (buckets[p.core] - 1))];
    if (file.tellp() == 0) file << "#define DS_CORE " << int(p.core) << "\n#include \"abi.h\"\n\n";
    file << function(p, names[n]);
  }
  for (const auto& [name, text] : files) std::ofstream(folder / (name + ".c")) << text.str();
  for (size_t n = 0; n < pieces.size(); ++n) {
    const Piece& p = pieces[n];
    result.instructions += p.code.instructions.size();
    table << "void " << names[n] << "(void);\nstatic const uint32_t e" << n << "[] = {";
    for (uint32_t e : p.entries) table << hex(e) << ",";
    table << "};\nstatic const uint8_t b" << n << "[] = {";
    for (uint8_t b : p.bytes) table << int(b) << ",";
    table << "};\n";
    rows += "  {" + hex(p.code.start) + ", " + hex(p.code.end) + ", " + std::to_string(p.core) + ", " + (p.code.thumb ? "1" : "0") + ", " +
            std::to_string(p.entries.size()) + ", e" + std::to_string(n) + ", b" + std::to_string(n) + ", " + names[n] + "},\n";
  }
  table << "static const DsChunk chunks[] = {\n" << rows << "};\nstatic const DsModule module = {DS_ABI, \"" << rom.sha256 << "\", " << pieces.size()
        << ", chunks};\n__attribute__((visibility(\"default\"))) const DsModule* ds_module(void) { return &module; }\n";
  return result;
}

}  // namespace ds
