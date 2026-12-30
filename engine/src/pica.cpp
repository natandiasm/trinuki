#include "picanative/pica.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include <bit>
#include <cstring>
#include <type_traits>
#include <vector>

namespace picanative::pica {
namespace {

// the bits of a register that the four byte-enable bits of a command write
constexpr uint32_t byte_mask(uint32_t mask) {
  return (mask & 1 ? 0xFFu : 0) | (mask & 2 ? 0xFF00u : 0) | (mask & 4 ? 0xFF0000u : 0) |
         (mask & 8 ? 0xFF000000u : 0);
}

// the registers that do something when written; the others only hold their value, and are most of a list
constexpr auto kActs = [] {
  std::array<bool, kRegisterCount> acts{};
  for (uint32_t r = 0; r < kRegisterCount; ++r)
    acts[r] = r == kRegNativeOperation || r == kRegDrawArrays || r == kRegDrawElements || r == kRegCmdBufJump0 ||
              r == kRegCmdBufJump1 || (r >= kRegFixedAttributeIndex && r <= kRegFixedAttributeDataEnd) ||
              (r >= kRegLightData && r <= kRegLightDataEnd) || (r >= kRegProcTexData && r <= kRegProcTexDataEnd) ||
              (r >= kRegFogData && r <= kRegFogDataEnd) || (r >= kRegGsBlock && r < kRegGsBlock + kShaderBlockSize) ||
              (r >= kRegVsBlock && r < kRegVsBlock + kShaderBlockSize);
  return acts;
}();

// the registers draw::configure() and vertex::decode() do not look at (or, the arrays' addresses, that are read again
// for each draw): what the others come to is kept by their hash (CommandProcessor::shape)
constexpr auto kShapes = [] {
  std::array<bool, kRegisterCount> shapes{};
  shapes.fill(true);
  const auto not_these = [&](uint32_t from, uint32_t to) {
    for (uint32_t r = from; r <= to; ++r) shapes[r] = false;
  };
  not_these(0x000, 0x03F), not_these(0x041, 0x046), not_these(0x048, 0x04B), not_these(0x065, 0x068); // viewport, scissor
  not_these(0x081, 0x082), not_these(0x084, 0x08E), not_these(0x090, 0x0A7), not_these(0x0AE, 0x0BF); // textures
  for (const uint32_t stage : {0x0C0, 0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8}) not_these(stage + 3, stage + 3); // constants
  not_these(0x0E1, 0x0EF), not_these(0x0FD, 0x0FD), not_these(0x103, 0x103), not_these(0x108, 0x112);
  not_these(0x11C, 0x11D), not_these(0x130, 0x130);
  for (uint32_t light = 0; light < 8; ++light) // all of a light but its settings
    not_these(0x140 + light * 0x10, 0x148 + light * 0x10), not_these(0x14A + light * 0x10, 0x14F + light * 0x10);
  not_these(0x1C0, 0x1C1), not_these(0x1C5, 0x1C5), not_these(0x1C7, 0x1CF);
  not_these(0x200, 0x200), not_these(0x227, 0x228), not_these(0x22A, 0x22A), not_these(0x22E, 0x241), not_these(0x245, 0x245); // what to draw
  for (uint32_t array = 0; array < 12; ++array) not_these(0x203 + array * 3, 0x203 + array * 3);
  not_these(kRegGsBlock, kRegVsBlock + kShaderIntUniformsEnd); // (record() looks at the programs' own marks)
  not_these(kRegVsBlock + kShaderUniformIndex, kRegisterCount - 1);
  return shapes;
}();

// a register's part of the hash (splitmix64's mixing)
inline uint64_t part(uint32_t reg, uint32_t value) {
  uint64_t x = (uint64_t{reg} << 32 | value) + 0x9E3779B97F4A7C15ull;
  x = (x ^ x >> 30) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ x >> 27) * 0x94D049BB133111EBull;
  return x ^ x >> 31;
}

constexpr bool within(uint32_t first, uint32_t last, uint32_t from, uint32_t to) { return first >= from && last <= to; }

} // namespace

float decode_float24(uint32_t raw) {
  raw &= 0xFFFFFF;
  if (raw == 0) return 0.0f;
  const uint32_t sign = raw >> 23 & 1, exponent = raw >> 16 & 0x7F, mantissa = raw & 0xFFFF;
  if (exponent == 0) return sign ? -0.0f : 0.0f;
  if (exponent == 0x7F) return std::bit_cast<float>(sign << 31 | 0x7F800000u);
  return std::bit_cast<float>(sign << 31 | (exponent + 64) << 23 | mantissa << 7);
}

CommandProcessor::CommandProcessor(Memory& memory) : memory_(memory) {
  for (auto& attribute : state_.fixed_attributes) attribute = {0, 0, 0, 1};
}

void CommandProcessor::run(uint32_t address, uint32_t size) {
  static const bool counted = std::getenv("PN_REG_STATS") != nullptr;
  std::vector<uint32_t> words;
  words.swap(words_);
  auto load = [&](uint32_t at, uint32_t bytes) {
    if (const auto* data = reinterpret_cast<const uint32_t*>(memory_.map(at, bytes / 4 * 4))) words.assign(data, data + bytes / 4);
    else words.assign(bytes / 4, 0);
  };
  load(address, size);
  auto& regs = state_.regs;
  // a write() to a register that only holds its value, most of a list's: here, without the call
  const auto put = [&](uint32_t r, uint32_t value, uint32_t mask, uint32_t bits) {
    if (r >= kRegisterCount || kActs[r] || !immediate_.empty()) return write(r, value, mask);
    const uint32_t was = regs[r], merged = (was & ~bits) | (value & bits);
    if (was == merged) return;
    if (kShapes[r]) shape ^= part(r, was) ^ part(r, merged);
    regs[r] = merged;
  };
  uint32_t base = address; // the list the words come from, for the statistics
  uint32_t jumps = 0;
  jump_ = false;
  size_t i = 0;
  while (i + 1 < words.size()) {
    // a command: a parameter word, then a header word (register, byte
    // enables, extra word count, consecutive flag), then the extra words
    const uint32_t first = words[i], header = words[i + 1];
    i += 2;
    const uint32_t reg = header & 0xFFFF, mask = header >> 16 & 0xF, extra = header >> 20 & 0xFF;
    const bool consecutive = header >> 31;
    if (reg >= kRegisterCount) break; // not a command: the list is over
    const size_t available = std::min<size_t>(extra, words.size() - i);
    if (reg == kRegNativeSkip) { // a host's padding where a block was: its words are not read
      i += available;
      if (extra % 2) ++i;
      i = std::min(i, words.size());
      continue;
    }
    if (counted) {
      words_by_register[reg] += 1 + available;
      if (reg == 0x200) ++attribute_lists[base];
    }
    // PN_DUMP_LIST=n: the commands the n-th command list (and its jumps) still has, to stderr
    static const long dump_at = std::getenv("PN_DUMP_LIST") ? std::atol(std::getenv("PN_DUMP_LIST")) : -1;
    if (dump_at >= 0 && static_cast<long>(command_lists) >= dump_at && static_cast<long>(command_lists) < dump_at + 12 &&
        reg != kRegNativeOperation)
      std::fprintf(stderr, "[dump] %08x +%04zx  %03x mask %x x%zu  %08x\n", base, (i - 2) * 4, reg, mask,
                   available + 1, first);
    const uint32_t bits = byte_mask(mask);
    put(reg, first, mask, bits);
    if (available < 4 || mask != 0xF || !write_many(consecutive ? reg + 1 : reg, words.data() + i, static_cast<uint32_t>(available), consecutive))
      for (size_t k = 0; k < available; ++k) put(consecutive ? reg + 1 + static_cast<uint32_t>(k) : reg, words[i + k], mask, bits);
    i += available;
    if (extra % 2) ++i; // commands are padded to an even number of words
    i = std::min(i, words.size());
    if (jump_) {
      jump_ = false;
      if (++jumps > 0x10000) break;
      if (counted) jump_words += jump_size_ / 4, ++jump_targets[jump_address_];
      base = jump_address_;
      load(jump_address_, jump_size_);
      i = 0;
    }
  }
  flush_immediate();
  ++command_lists;
  words.swap(words_);
}

void CommandProcessor::print_register_stats() const {
  // PN_REG_STATS: which registers the command lists wrote, by words (what a host doing libraries natively has left)
  if (!std::getenv("PN_REG_STATS")) return;
  uint64_t total = 0;
  std::vector<std::pair<uint64_t, uint32_t>> rows;
  for (uint32_t r = 0; r < kRegisterCount; ++r)
    if (words_by_register[r]) total += words_by_register[r], rows.emplace_back(words_by_register[r], r);
  std::sort(rows.rbegin(), rows.rend());
  std::fprintf(stderr, "[picanative] %llu command words by register; %llu read through jumps, to %zu places:\n",
               static_cast<unsigned long long>(total), static_cast<unsigned long long>(jump_words), jump_targets.size());
  for (size_t i = 0; i < rows.size() && i < 40; ++i)
    std::fprintf(stderr, "[picanative]   %03x %6.2f %%\n", rows[i].second, 100.0 * rows[i].first / total);
  for (const auto& [address, n] : attribute_lists)
    std::fprintf(stderr, "[picanative]   0x200 written by the list at %08x: %llu times\n", address,
                 static_cast<unsigned long long>(n));
  for (const auto& [address, n] : jump_targets)
    std::fprintf(stderr, "[picanative]   jump to %08x: %llu times\n", address, static_cast<unsigned long long>(n));
}

void CommandProcessor::flush_immediate() {
  if (immediate_.empty()) return;
  std::vector<Vertex> vertices;
  vertices.swap(immediate_);
  ++draws;
  if (on_immediate) on_immediate(state_, vertices);
}

void CommandProcessor::write(uint32_t reg, uint32_t value, uint32_t mask) {
  if (reg >= kRegisterCount) return;
  // immediate vertices are drawn with the state they were sent under: any
  // other write draws them first
  if ((reg < kRegFixedAttributeData || reg > kRegFixedAttributeDataEnd) && !immediate_.empty()) flush_immediate();
  auto& regs = state_.regs;
  const uint32_t bits = byte_mask(mask);
  const uint32_t merged = (regs[reg] & ~bits) | (value & bits);
  if (kShapes[reg] && regs[reg] != merged) shape ^= part(reg, regs[reg]) ^ part(reg, merged);
  regs[reg] = merged;
  if (!kActs[reg]) return;

  if (reg == kRegNativeOperation) {
    if (on_native) on_native(merged);
  } else if (reg == kRegDrawArrays || reg == kRegDrawElements) {
    ++draws;
    if (on_draw) on_draw(state_, reg == kRegDrawElements);
  } else if (reg == kRegCmdBufJump0 || reg == kRegCmdBufJump1) {
    const uint32_t channel = reg - kRegCmdBufJump0;
    jump_ = true;
    jump_size_ = (regs[kRegCmdBufSize0 + channel] & 0x1FFFFF) * 8;
    jump_address_ = (regs[kRegCmdBufAddr0 + channel] & 0x1FFFFFFF) * 8;
  } else if (reg == kRegFixedAttributeIndex) {
    fixed_words_ = 0;
    immediate_next_ = 0;
  } else if (reg >= kRegFixedAttributeData && reg <= kRegFixedAttributeDataEnd) {
    fixed_staging_[fixed_words_++] = merged;
    if (fixed_words_ == 3) {
      fixed_words_ = 0;
      // four 24-bit floats in three words, w first
      const uint32_t a = fixed_staging_[0], b = fixed_staging_[1], c = fixed_staging_[2];
      const Vec4 attribute = {decode_float24(c & 0xFFFFFF), decode_float24((b & 0xFFFF) << 8 | c >> 24),
                              decode_float24((a & 0xFF) << 16 | b >> 16), decode_float24(a >> 8)};
      const uint32_t index = regs[kRegFixedAttributeIndex] & 0xF;
      if (index < 15) {
        state_.fixed_attributes[index] = attribute;
        regs[kRegFixedAttributeIndex] = (regs[kRegFixedAttributeIndex] & ~0xFu) | (index + 1);
      } else {
        // immediate mode: attributes arrive in order, the last one completes a vertex
        attributes_[immediate_next_ & 0xF] = attribute;
        if (immediate_next_ < (regs[kRegVsAttributeCount] & 0xF)) {
          ++immediate_next_;
        } else {
          immediate_next_ = 0;
          immediate_.push_back(attributes_);
          ++immediate_vertices;
        }
      }
    }
  } else if (reg >= kRegLightData && reg <= kRegLightDataEnd) {
    const uint32_t index = regs[kRegLightIndex], entry = index & 0xFF;
    const uint32_t table = index >> 8 & 0x1F;
    keep_light(table << 8 | entry, merged);
    regs[kRegLightIndex] = (index & ~0xFFu) | ((entry + 1) & 0xFF);
  } else if (reg >= kRegProcTexData && reg <= kRegProcTexDataEnd) {
    const uint32_t index = regs[kRegProcTexIndex], entry = index & 0xFF;
    state_.proctex_tables[index >> 8 & 0xF][entry] = merged;
    regs[kRegProcTexIndex] = (index & ~0xFFu) | ((entry + 1) & 0xFF);
  } else if (reg >= kRegFogData && reg <= kRegFogDataEnd) {
    const uint32_t index = regs[kRegFogIndex];
    const uint32_t entry = index % state_.fog_table.size();
    uint32_t& kept = state_.fog_table[entry];
    if (kept != merged) tables += (uint64_t{merged} - kept) * kPlaces[kFogPart + entry], kept = merged;
    regs[kRegFogIndex] = index + 1;
  } else if (reg >= kRegGsBlock && reg < kRegGsBlock + kShaderBlockSize) {
    configure(state_.gs, reg - kRegGsBlock, merged);
  } else if (reg >= kRegVsBlock && reg < kRegVsBlock + kShaderBlockSize) {
    const uint32_t offset = reg - kRegVsBlock;
    configure(state_.vs, offset, merged);
    // unless the geometry unit is configured on its own, it takes the vertex
    // shader's program and descriptors too
    const bool program = (offset >= kShaderProgramIndex && offset <= kShaderProgramDataEnd) ||
                         (offset >= kShaderDescriptorIndex && offset <= kShaderDescriptorDataEnd);
    if (program && !(regs[kRegVsComMode] & 1)) configure(state_.gs, offset, merged);
  }
}

// What a command sends in one go to a shader's program, descriptors or uniforms, or to the lighting tables: the same as
// a write() for each word, but told apart once. False: it is none of those, nothing was done. Follows a write() of the
// command's first word, so that nothing is left to draw
const std::array<uint64_t, CommandProcessor::kFogPart + 128> CommandProcessor::kPlaces = [] {
  std::array<uint64_t, kFogPart + 128> all{};
  uint64_t seed = 0;
  for (uint64_t& one : all) { // splitmix64
    uint64_t x = seed += 0x9E3779B97F4A7C15ull;
    x = (x ^ x >> 30) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ x >> 27) * 0x94D049BB133111EBull;
    one = (x ^ x >> 31) | 1;
  }
  return all;
}();

bool CommandProcessor::write_many(uint32_t reg, const uint32_t* values, uint32_t count, bool consecutive) {
  const uint32_t last = consecutive ? reg + count - 1 : reg;
  auto& regs = state_.regs;
  const auto keep = [&] { // what the registers hold after it
    if (consecutive) std::memcpy(&regs[reg], values, count * 4);
    else regs[reg] = values[count - 1];
  };
  if (within(reg, last, kRegLightData, kRegLightDataEnd)) {
    keep();
    uint32_t index = regs[kRegLightIndex];
    const uint32_t table = index & 0x1F00;
    for (uint32_t k = 0; k < count; ++k) keep_light(table | ((index + k) & 0xFF), values[k]);
    regs[kRegLightIndex] = (index & ~0xFFu) | ((index + count) & 0xFF);
    return true;
  }
  const bool vertex = reg >= kRegVsBlock;
  const uint32_t block = vertex ? kRegVsBlock : kRegGsBlock;
  if (reg < block) return false;
  const uint32_t from = reg - block, to = last - block;
  ShaderUnit& unit = vertex ? state_.vs : state_.gs;
  if (within(from, to, kShaderUniformData, kShaderUniformDataEnd)) {
    keep();
    for (uint32_t k = 0; k < count; ++k) upload_uniform(unit, values[k]);
    return true;
  }
  const bool program = within(from, to, kShaderProgramData, kShaderProgramDataEnd);
  if (!program && !within(from, to, kShaderDescriptorData, kShaderDescriptorDataEnd)) return false;
  keep();
  const auto send = [&](ShaderUnit& u) {
    uint32_t* words = program ? u.program.data() : u.descriptors.data();
    uint32_t& cursor = program ? u.program_cursor : u.descriptor_cursor;
    const uint32_t size = program ? kProgramSize : kDescriptorSize, n = std::min(count, size - std::min(cursor, size));
    if (std::memcmp(words + cursor, values, n * 4) != 0) u.key_stale = true, std::memcpy(words + cursor, values, n * 4);
    cursor += n;
  };
  send(unit);
  if (vertex && !(regs[kRegVsComMode] & 1)) send(state_.gs); // as in write()
  return true;
}

void CommandProcessor::configure(ShaderUnit& unit, uint32_t offset, uint32_t value) {
  if (offset == kShaderBoolUniforms) {
    unit.bool_uniforms = static_cast<uint16_t>(value);
  } else if (offset >= kShaderIntUniforms && offset <= kShaderIntUniformsEnd) {
    std::memcpy(unit.int_uniforms[offset - kShaderIntUniforms].data(), &value, 4);
  } else if (offset == kShaderEntryPoint) {
    const uint32_t entry = value & (kProgramSize - 1);
    unit.key_stale |= unit.entry_point != entry;
    unit.entry_point = entry;
  } else if (offset == kShaderUniformIndex) {
    unit.uniform_index = value & 0x7F;
    unit.uniform_component = 0;
    unit.uniform_wide = value >> 31;
  } else if (offset >= kShaderUniformData && offset <= kShaderUniformDataEnd) {
    upload_uniform(unit, value);
  } else if (offset == kShaderProgramIndex) {
    unit.program_cursor = value & (kProgramSize - 1);
  } else if (offset >= kShaderProgramData && offset <= kShaderProgramDataEnd) {
    if (unit.program_cursor < kProgramSize) {
      unit.key_stale |= unit.program[unit.program_cursor] != value;
      unit.program[unit.program_cursor++] = value;
    }
  } else if (offset == kShaderDescriptorIndex) {
    unit.descriptor_cursor = value & (kDescriptorSize - 1);
  } else if (offset >= kShaderDescriptorData && offset <= kShaderDescriptorDataEnd) {
    if (unit.descriptor_cursor < kDescriptorSize) {
      unit.key_stale |= unit.descriptors[unit.descriptor_cursor] != value;
      unit.descriptors[unit.descriptor_cursor++] = value;
    }
  }
}

void CommandProcessor::run_program(const uint32_t* w, size_t n) {
  for (size_t i = 0; i < n;) {
    const uint32_t step = w[i];
    if ((step >> 30) == 3) { // one register, many values (uniform data, program code, a table)
      const uint32_t reg = step & 0xFFFF, mask = step >> 16 & 0xF, count = i + 1 < n ? w[i + 1] : 0;
      for (uint32_t k = 0; k < count && i + 2 + k < n; ++k) write(reg, w[i + 2 + k], mask);
      i += 2 + count;
    } else if (step >> 31) { // float uniforms, vertex or geometry
      const uint32_t first = step >> 8 & 0x7F, rows = step & 0xFF;
      if (i + 1 + rows * 4 <= n) vertex_uniforms(first, w + i + 1, rows, (step >> 15 & 1) != 0);
      i += 1 + rows * 4;
    } else { // a register
      if (i + 1 < n) write(step & 0xFFFF, w[i + 1], step >> 16 & 0xF);
      i += 2;
    }
  }
}

void CommandProcessor::vertex_uniforms(uint32_t first, const uint32_t* words, uint32_t count, bool geometry) {
  if (!immediate_.empty()) flush_immediate();
  ShaderUnit& unit = geometry ? state_.gs : state_.vs;
  for (uint32_t i = 0; i < count && first + i < kFloatUniforms; ++i) {
    const uint32_t* w = words + i * 4;
    unit.float_uniforms[first + i] = {std::bit_cast<float>(w[3]), std::bit_cast<float>(w[2]),
                                      std::bit_cast<float>(w[1]), std::bit_cast<float>(w[0])};
  }
}

void CommandProcessor::upload_uniform(ShaderUnit& unit, uint32_t word) {
  // a vector comes as four 32-bit floats, or as four 24-bit floats packed in
  // three words, most significant first
  const uint32_t needed = unit.uniform_wide ? 4 : 3;
  if (unit.uniform_component < 4) unit.uniform_staging[unit.uniform_component] = word;
  if (++unit.uniform_component < needed) return;
  unit.uniform_component = 0;
  const auto& s = unit.uniform_staging;
  Vec4 value;
  if (unit.uniform_wide) {
    value = {std::bit_cast<float>(s[3]), std::bit_cast<float>(s[2]), std::bit_cast<float>(s[1]),
             std::bit_cast<float>(s[0])};
  } else {
    value = {decode_float24(s[2] & 0xFFFFFF), decode_float24((s[1] & 0xFFFF) << 8 | s[2] >> 24),
             decode_float24((s[0] & 0xFF) << 16 | s[1] >> 16), decode_float24(s[0] >> 8)};
  }
  if (unit.uniform_index < kFloatUniforms) unit.float_uniforms[unit.uniform_index] = value;
  ++unit.uniform_index;
}

uint64_t fingerprint(const State& state) {
  uint64_t hash = 0xCBF29CE484222325ull;
  auto add = [&hash](uint32_t word) {
    for (int b = 0; b < 4; ++b) hash = (hash ^ (word >> (8 * b) & 0xFF)) * 0x100000001B3ull;
  };
  for (uint32_t reg : state.regs) add(reg);
  for (const ShaderUnit* unit : {&state.vs, &state.gs}) {
    for (uint32_t word : unit->program) add(word);
    for (uint32_t word : unit->descriptors) add(word);
    for (const Vec4& vector : unit->float_uniforms)
      for (float component : vector) add(std::bit_cast<uint32_t>(component));
    for (const auto& vector : unit->int_uniforms) add(vector[0] | vector[1] << 8 | vector[2] << 16 | vector[3] << 24);
    add(unit->bool_uniforms);
    add(unit->entry_point);
  }
  return hash;
}

namespace {
constexpr uint32_t kSavedMagic = 0x31534E50; // "PNS1"
}

size_t CommandProcessor::saved_size() { return 8 + sizeof(State) + sizeof(Cursors); }

void CommandProcessor::save(uint8_t* out) const {
  static_assert(std::is_trivially_copyable_v<State> && std::is_trivially_copyable_v<Cursors>);
  const uint32_t head[2] = {kSavedMagic, static_cast<uint32_t>(saved_size())};
  Cursors c{};
  std::memcpy(c.fixed_staging, fixed_staging_, sizeof c.fixed_staging);
  c.fixed_words = fixed_words_, c.immediate_next = immediate_next_, c.attributes = attributes_;
  std::memcpy(out, head, 8);
  std::memcpy(out + 8, &state_, sizeof state_);
  std::memcpy(out + 8 + sizeof state_, &c, sizeof c);
}

bool CommandProcessor::load(const uint8_t* in, size_t size) {
  uint32_t head[2] = {};
  if (size != saved_size()) return false;
  std::memcpy(head, in, 8);
  if (head[0] != kSavedMagic || head[1] != size) return false;
  Cursors c;
  std::memcpy(&state_, in + 8, sizeof state_);
  std::memcpy(&c, in + 8 + sizeof state_, sizeof c);
  std::memcpy(fixed_staging_, c.fixed_staging, sizeof fixed_staging_);
  fixed_words_ = c.fixed_words, immediate_next_ = c.immediate_next, attributes_ = c.attributes;
  immediate_.clear();
  state_.vs.key_stale = state_.gs.key_stale = true;
  tables = 0;
  for (uint32_t i = 0; i < kLightEntries; ++i) tables += state_.light_tables[i >> 8][i & 0xFF] * kPlaces[i];
  for (uint32_t i = 0; i < state_.fog_table.size(); ++i) tables += state_.fog_table[i] * kPlaces[kFogPart + i];
  shape = 0;
  for (uint32_t r = 0; r < kRegisterCount; ++r)
    if (kShapes[r]) shape ^= part(r, 0) ^ part(r, state_.regs[r]);
  return true;
}

} // namespace picanative::pica
