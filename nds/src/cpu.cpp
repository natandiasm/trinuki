// The two processors: they run converted code where there is some that memory still holds, and step through the rest.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <unordered_map>

#include "ds.hpp"
#include "interpreter.h"

extern "C" DsCore ds_core[2];
DsCore ds_core[2];

namespace ds {

using armv4t::Instr;
using armv4t::Interpreter;
using armv4t::PackedCpuStateView;

Processor processors[2];
int running = -1;
int next_fast;  // the ARM9's speed from its next slice on

namespace {

struct Chunk {
  uint8_t core;
  bool thumb;
  uint32_t start, end;
  const uint8_t* code;
  std::vector<uint32_t> entries;
  void (*run)(void) = nullptr;       // converted
  std::vector<uint8_t> bytes;        // or met in memory: what it was then
  std::vector<Instr> instructions;
  std::vector<uint16_t> index;       // by instruction from the start: where in `instructions`, or 0xFFFF
};

std::vector<std::unique_ptr<Chunk>> chunks;
std::unordered_map<uint64_t, std::vector<Chunk*>> by_entry;  // [core << 32 | address | Thumb]

struct Slot {
  uint32_t at = 0xFFFFFFFF, version = 0;
  Chunk* chunk = nullptr;
};
Slot slots[2][1 << 14];

struct CoreBus final : armv4t::Bus {
  int core;
  explicit CoreBus(int c) : core(c) {}
  template <class T>
  uint32_t read(uint32_t a) {
    if (const uint8_t* p = ds_core[core].read[a >> 12]) {
      T v;
      std::memcpy(&v, p + (a & 0xFFF), sizeof v);
      return v;
    }
    return sizeof(T) == 4 ? ds_read32(core, a) : sizeof(T) == 2 ? ds_read16(core, a) : ds_read8(core, a);
  }
  template <class T>
  void write(uint32_t a, T v) {
    uint8_t* p = ds_core[core].write[a >> 12];
    if (p && (sizeof(T) > 1 || a - 0x05000000u >= 0x03000000u)) std::memcpy(p + (a & 0xFFF), &v, sizeof v);
    else sizeof(T) == 4 ? ds_write32(core, a, v) : sizeof(T) == 2 ? ds_write16(core, a, v) : ds_write8(core, a, v);
  }
  uint8_t read8(uint32_t a) override { return uint8_t(read<uint8_t>(a)); }
  uint16_t read16(uint32_t a) override { return uint16_t(read<uint16_t>(a)); }
  uint32_t read32(uint32_t a) override { return read<uint32_t>(a); }
  void write8(uint32_t a, uint8_t v) override { write(a, v); }
  void write16(uint32_t a, uint16_t v) override { write(a, v); }
  void write32(uint32_t a, uint32_t v) override { write(a, v); }
  void coproc_write(uint32_t cp, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2, uint32_t v) override {
    ds_cp15_write(core, cp, op1, crn, crm, op2, v);
  }
  uint32_t coproc_read(uint32_t cp, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2) override {
    return ds_cp15_read(core, cp, op1, crn, crm, op2);
  }
};

int bank_of(uint32_t cpsr) {
  switch (cpsr & 0x1F) {
    case 0x11: return ARM_BANK_FIQ;
    case 0x12: return ARM_BANK_IRQ;
    case 0x13: return ARM_BANK_SUPERVISOR;
    case 0x17: return ARM_BANK_ABORT;
    case 0x1B: return ARM_BANK_UNDEFINED;
    default: return ARM_BANK_USER;
  }
}

uint32_t vectors(int core) { return core == Arm9 && cp15.control & 1 << 13 ? 0xFFFF0000 : 0; }

uint64_t key(int core, uint32_t at) { return uint64_t(core) << 32 | at; }

bool still_there(const Chunk& c) {
  for (uint32_t a = c.start; a < c.end;) {
    const uint32_t n = std::min(c.end, (a | 0xFFF) + 1) - a;
    const uint8_t* p = code_at(c.core, a);
    if (!p || std::memcmp(p, c.code + (a - c.start), n)) return false;
    a += n;
  }
  return true;
}

Chunk* meet(int core, uint32_t at) {
  const Code code = find_code([core](uint32_t a) { return code_at(core, a); }, at & ~1u, at & 1);
  if (code.instructions.empty()) return nullptr;
  auto c = std::make_unique<Chunk>();
  c->core = uint8_t(core), c->thumb = code.thumb, c->start = code.start, c->end = code.end, c->entries = code.entries;
  for (uint32_t a = c->start; a < c->end; ++a) {
    const uint8_t* p = code_at(core, a);
    c->bytes.push_back(p ? *p : 0);
  }
  c->code = c->bytes.data();
  c->instructions = code.instructions;
  const uint32_t step = c->thumb ? 2 : 4;
  c->index.assign((c->end - c->start) / step, 0xFFFF);
  for (size_t i = 0; i < c->instructions.size(); ++i) c->index[(c->instructions[i].pc - c->start) / step] = uint16_t(i);
  for (uint32_t e : c->entries) by_entry[key(core, e | (c->thumb ? 1 : 0))].push_back(c.get());
  chunks.push_back(std::move(c));
  return chunks.back().get();
}

// what runs from where the processor is
Chunk* chunk_here(int core) {
  const ArmCpuState& cpu = ds_core[core].cpu;
  const uint32_t at = cpu.R[15] | (cpu.cpsr >> 5 & 1);
  Slot& slot = slots[core][(at >> 1 ^ at) & (std::size(slots[0]) - 1)];
  if (slot.at == at && slot.version == code_version) return slot.chunk;
  Chunk* found = nullptr;
  if (const auto it = by_entry.find(key(core, at)); it != by_entry.end())
    for (Chunk* c : it->second)
      if ((!found || (c->run && !found->run)) && still_there(*c)) found = c;
  if (!found) found = meet(core, at);
  if (found) mark_code(core, found->start, found->end);
  slot = {at, code_version, found};
  return found;
}

// `ldm ..., {..., pc}^`: back from an exception. The registers and the base are those of before
void exception_load(int core, const Instr& i) {
  ArmCpuState& cpu = ds_core[core].cpu;
  CoreBus bus(core);
  const auto& b = i.block;
  const uint32_t n = uint32_t(__builtin_popcount(b.reg_list)) * 4, base = cpu.R[b.rn];
  uint32_t at = b.add ? base + (b.pre_indexed ? 4 : 0) : base - n + (b.pre_indexed ? 0 : 4);
  if (b.writeback) cpu.R[b.rn] = b.add ? base + n : base - n;
  uint32_t target = 0;
  for (int r = 0; r < 16; ++r)
    if (b.reg_list >> r & 1) {
      const uint32_t v = bus.read32(at & ~3u);
      r == 15 ? target = v : cpu.R[r] = v;
      at += 4;
    }
  ds_exception_return(core, target);
}

// up to a branch taken, or to where the chunk ends
void step_through(int core, const Chunk& chunk) {
  DsCore& d = ds_core[core];
  CoreBus bus(core);
  const uint32_t step = chunk.thumb ? 2 : 4;
  size_t at = chunk.index[(d.cpu.R[15] - chunk.start) / step];
  PackedCpuStateView view(d.cpu);
  uint64_t& count = processors[core].interpreted;
  for (;;) {
    const Instr& i = chunk.instructions[at];
    ++count;
    if (is_exception_load(i) && i.block.reg_list && Interpreter::cond_passes(i.cond, view.cpsr)) {
      view.publish_control();
      exception_load(core, i);
      --d.left;
      return;
    }
    switch (Interpreter::step(view, bus, i)) {
      case Interpreter::Result::Normal: break;
      case Interpreter::Result::Branched:
        view.publish_control();
        --d.left;
        // `bl` to the next instruction only asks where it is
        if (i.op == armv4t::IrOp::BL && i.branch_target == i.pc + 4) d.fell = 1;
        return;
      case Interpreter::Result::Swi:
        view.publish_control();
        d.cpu.R[15] = i.pc + step;
        ds_software_interrupt(core);
        return;
      default:
        view.publish_control();
        ds_undefined(core, i.pc);
        return;
    }
    --d.left;
    if (d.unwind || at + 1 >= chunk.instructions.size() || chunk.instructions[at + 1].pc != i.pc + step) {
      view.publish_control();
      d.fell = 1;
      return;
    }
    ++at;
  }
}

bool run_here(int core) {
  DsCore& d = ds_core[core];
  Chunk* c = chunk_here(core);
  d.fell = 0;
  if (!c) {
    ds_undefined(core, d.cpu.R[15]);
    return false;
  }
  c->run ? c->run() : step_through(core, *c);
  return true;
}

}  // namespace

void cpu_reset() {
  chunks.clear(), by_entry.clear();
  for (int c = 0; c < 2; ++c) {
    ds_core[c].cpu = {}, ds_core[c].left = 0;
    ds_core[c].unwind = ds_core[c].fell = ds_core[c].calling = ds_core[c].depth = 0;
    processors[c] = {};
    std::fill(std::begin(slots[c]), std::end(slots[c]), Slot{});
  }
  running = -1, next_fast = 0;
}

bool attach(const DsModule* module, const std::string& rom_sha256, std::string& why) {
  if (!module || module->abi != DS_ABI) {
    why = "this code was made by another version";
    return false;
  }
  if (rom_sha256 != module->rom) {
    why = "this code was made from another game";
    return false;
  }
  for (uint32_t i = 0; i < module->count; ++i) {
    const DsChunk& m = module->chunks[i];
    auto c = std::make_unique<Chunk>();
    c->core = m.core, c->thumb = m.thumb, c->start = m.start, c->end = m.end;
    c->code = static_cast<const uint8_t*>(m.code), c->run = m.run;
    c->entries.assign(m.entries, m.entries + m.entry_count);
    for (uint32_t e : c->entries) by_entry[key(m.core, e | (m.thumb ? 1 : 0))].push_back(c.get());
    chunks.push_back(std::move(c));
  }
  ++code_version;
  return true;
}

int64_t core_time(int core) {
  const Processor& p = processors[core];
  return core == running ? p.time + ((p.budget - p.cut - ds_core[core].left) >> p.fast) : p.time;
}

void cut_slice(int core) {
  if (core < 0 || core != running || ds_core[core].left <= 0) return;
  processors[core].cut += ds_core[core].left;
  ds_core[core].left = 0;
}

void run_until(int core, int64_t time) {
  Processor& p = processors[core];
  DsCore& d = ds_core[core];
  const Interrupts& irq = interrupts[core];
  if (p.time >= time) return;
  if (p.dead) {
    p.time = time;
    return;
  }
  if (asleep && core == Arm9) {
    p.time = time;
    return;
  }
  if (irq.pending()) {
    p.halted = false;
    if (core == Arm7) asleep = false;
    if (irq.master && !(d.cpu.cpsr & CPSR_I_BIT)) {
      PackedCpuStateView view(d.cpu);
      Interpreter::enter_irq(view, d.cpu.R[15]);
      view.publish_control();
      d.cpu.R[15] += vectors(core);
    }
  }
  if (p.halted) {
    p.time = time;
    return;
  }
  p.budget = d.left = (time - p.time) << p.fast, p.cut = 0;
  d.fell = 0;
  running = core;
  while (!p.halted && (d.left > 0 || d.fell)) {
    d.unwind = d.calling = d.depth = 0;
    if (!run_here(core)) break;
  }
  const int64_t spent = p.budget - p.cut - d.left;
  running = -1;
  p.time += (spent + p.fast) >> p.fast, p.executed += uint64_t(spent);
  if (p.halted && p.time < time) p.time = time;
  p.fast = core == Arm9 ? next_fast : 0;
}

std::vector<Seen> seen_code() {
  std::vector<Seen> out;
  for (const auto& c : chunks)
    if (!c->run) out.push_back({c->core, c->thumb, c->start, c->bytes, c->entries});
  return out;
}

bool save_seen(const std::filesystem::path& path, const std::vector<Seen>& all) {
  std::ofstream out(path, std::ios::binary);
  const auto word = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
  word(0x31534454);  // "TDS1"
  for (const Seen& s : all) {
    word(uint32_t(s.core) << 1 | s.thumb), word(s.start), word(uint32_t(s.bytes.size())), word(uint32_t(s.entries.size()));
    out.write(reinterpret_cast<const char*>(s.bytes.data()), std::streamsize(s.bytes.size()));
    for (uint32_t e : s.entries) word(e);
  }
  return bool(out.flush());
}

std::vector<Seen> load_seen(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::vector<Seen> all;
  const auto word = [&](uint32_t& v) { return bool(in.read(reinterpret_cast<char*>(&v), 4)); };
  uint32_t kind, start, bytes, entries;
  if (!word(kind) || kind != 0x31534454) return all;
  while (word(kind) && word(start) && word(bytes) && word(entries)) {
    if (kind > 3 || bytes == 0 || bytes > 0x10000 || entries > bytes) break;
    Seen s{uint8_t(kind >> 1), bool(kind & 1), start, std::vector<uint8_t>(bytes), std::vector<uint32_t>(entries)};
    if (!in.read(reinterpret_cast<char*>(s.bytes.data()), std::streamsize(bytes))) break;
    for (uint32_t& e : s.entries)
      if (!word(e)) return all;
    all.push_back(std::move(s));
  }
  return all;
}

}  // namespace ds

using namespace ds;
extern "C" {

// a call: runs until what was called returns, or everything has to unwind
void ds_call(int core) {
  DsCore& d = ds_core[core];
  if (d.left <= 0 || d.depth >= DS_DEEPEST) {
    d.unwind = 1;
    return;
  }
  const uint16_t outside = d.depth++;
  for (;;) {
    Chunk* c = chunk_here(core);
    if (!c || !c->run) {  // stepped through from the bottom
      d.unwind = 1;
      return;
    }
    d.fell = 0;
    c->run();
    if (d.unwind || d.depth == outside) return;
    if (d.left <= 0 && !d.fell) {
      d.unwind = 1;
      return;
    }
  }
}

void ds_set_cpsr(int core, uint32_t value) {
  ArmCpuState& cpu = ds_core[core].cpu;
  value &= 0xF80000FF;
  const int from = bank_of(cpu.cpsr), to = bank_of(value);
  if (from != to) {
    cpu.banked_sp[from] = cpu.R[13], cpu.banked_lr[from] = cpu.R[14];
    if (from == ARM_BANK_FIQ || to == ARM_BANK_FIQ)
      for (int i = 0; i < 5; ++i) {
        (from == ARM_BANK_FIQ ? cpu.r8_12_fiq : cpu.r8_12_user)[i] = cpu.R[8 + i];
        cpu.R[8 + i] = (to == ARM_BANK_FIQ ? cpu.r8_12_fiq : cpu.r8_12_user)[i];
      }
    cpu.R[13] = cpu.banked_sp[to], cpu.R[14] = cpu.banked_lr[to];
  }
  cpu.cpsr = value;
}

void ds_step(int core) {
  DsCore& d = ds_core[core];
  const uint32_t pc = d.cpu.R[15], step = d.cpu.cpsr & CPSR_T_BIT ? 2 : 4;
  const Code one = find_code([=](uint32_t a) { return a >= pc && a < pc + step ? code_at(core, a) : nullptr; }, pc, step == 2);
  if (one.instructions.empty()) return ds_undefined(core, pc);
  Chunk c{uint8_t(core), step == 2, pc, pc + step, nullptr, {}, nullptr, {}, one.instructions, {0}};
  step_through(core, c);
}

uint32_t* ds_spsr(int core) { return &ds_core[core].cpu.banked_spsr[bank_of(ds_core[core].cpu.cpsr)]; }

uint32_t* ds_user_register(int core, uint32_t r) {
  ArmCpuState& cpu = ds_core[core].cpu;
  const int bank = bank_of(cpu.cpsr);
  if (r >= 8 && r <= 12 && bank == ARM_BANK_FIQ) return &cpu.r8_12_user[r - 8];
  if (bank != ARM_BANK_USER && r == 13) return &cpu.banked_sp[ARM_BANK_USER];
  if (bank != ARM_BANK_USER && r == 14) return &cpu.banked_lr[ARM_BANK_USER];
  return &cpu.R[r];
}

void ds_software_interrupt(int core) {
  if (dsi && dsi_call(core)) return;
  ArmCpuState& cpu = ds_core[core].cpu;
  PackedCpuStateView view(cpu);
  Interpreter::enter_swi(view, cpu.R[15], cpu.cpsr & CPSR_T_BIT);
  view.publish_control();
  cpu.R[15] += vectors(core);
  --ds_core[core].left;
}

void ds_exception_return(int core, uint32_t target) {
  ArmCpuState& cpu = ds_core[core].cpu;
  if (bank_of(cpu.cpsr) != ARM_BANK_USER) ds_set_cpsr(core, *ds_spsr(core));
  cpu.R[15] = target & ~(cpu.cpsr & CPSR_T_BIT ? 1u : 3u);
}

void ds_undefined(int core, uint32_t pc) {
  std::fprintf(stderr, "ds: the ARM%d stopped: no instruction at %08X (from %08X)\n", core == Arm9 ? 9 : 7, pc, ds_core[core].cpu.R[14]);
  processors[core].halted = processors[core].dead = true;
  ds_core[core].cpu.R[15] = pc;
  ds_core[core].unwind = 1, ds_core[core].fell = 0;
  --ds_core[core].left;
}
}
