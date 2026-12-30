// A vertex program as the processor's own instructions (AArch64), four vertices at a time: part of vertex_batch.cpp.
// Each result is bit for bit what execute() gives. The code is for the booleans and integers a draw has: what they decide
// is followed as it is made, loops and routines written out, so that most of it is one straight run whose numbers stay in
// registers, less what no output needs. Vertices that branch apart end it with 1 and are done by a second one that goes
// both ways and keeps, of each result, what is each vertex's own. A program that cannot be followed is left to execute().
#pragma once

#if defined(__aarch64__) && defined(__linux__)

#include <arm_neon.h>
#include <bitset>
#include <atomic>
#include <bit>
#include <sys/mman.h>
#include <unistd.h>

namespace picanative::vertex_batch {
namespace {

struct Four { // what the code works on
  float32x4_t regs[48][4];
  uint32x4_t masks[63]; // flags x, y; the address registers; the vertices that go on here; those that jumped to each place
  float32x4_t scratch;
};

static_assert(offsetof(Four, scratch) < 4096); // what an instruction can add

void four_exp2(float* v) { for (int l = 0; l < 4; ++l) v[l] = std::exp2(v[l]); }
void four_log2(float* v) { for (int l = 0; l < 4; ++l) v[l] = std::log2(v[l]); }

using Ids = std::bitset<256>; // Four's numbers and masks

// the program as one of its draws goes through it: forwards only
struct Step {
  enum Kind : uint8_t { Compute, If, Go, Here, End } kind;
  uint8_t mask = 0; // the parts wanted of a result
  bool all = true;  // going both ways: every vertex is here
  uint16_t place = 0; // If, Go: to where; Here: which
  int32_t counter = 0;
  const Instruction* i = nullptr;
  Ids reads, after; // what it reads, and what is read later of what is known then
};

class Path {
public:
  std::vector<Step> steps;
  Ids first; // read before anything is put there
  static constexpr uint16_t kPlaces = 58;
  bool forks() const {
    return std::any_of(steps.begin(), steps.end(), [](const Step& s) { return s.kind == Step::If; });
  }

  bool follow(const std::vector<Instruction>& program, uint32_t entry, uint32_t booleans, const uint8_t (*integers)[4], uint64_t outputs, bool both) {
    program_ = &program, booleans_ = booleans, integers_ = integers;
    if (entry >= program.size()) return false;
    range(entry, static_cast<uint32_t>(program.size()));
    add(Step::End);
    if (failed_ || (both && places_ > kPlaces)) return false;
    if (both) meet();
    trim(outputs, both);
    return true;
  }

private:
  const std::vector<Instruction>* program_ = nullptr;
  uint32_t booleans_ = 0;
  const uint8_t (*integers_)[4] = nullptr;
  static constexpr int32_t kUnknown = INT32_MIN; // the loops' count where ways with different ones meet
  int32_t counter_ = 0;
  std::map<uint16_t, int32_t> counts_; // what those that jump to a place come with
  int depth_ = 0;
  uint16_t places_ = 0;
  bool failed_ = false, reached_ = true;
  std::vector<uint16_t> loops_;

  void add(Step::Kind kind, uint16_t place = 0, const Instruction* i = nullptr) {
    if (steps.size() >= 6000) { failed_ = true; return; }
    if (kind == Step::If || kind == Step::Go) {
      const auto [c, added] = counts_.try_emplace(place, counter_);
      if (!added && c->second != counter_) c->second = kUnknown;
    }
    if (i && counter_ == kUnknown)
      for (const Operand* o : {&i->a, &i->b, &i->c}) failed_ |= o->uniform && o->index == 3;
    Step s{};
    s.kind = kind, s.place = place, s.i = i, s.counter = counter_, s.mask = i ? i->mask : 0;
    steps.push_back(s);
  }
  void here(uint16_t place) {
    if (const auto c = counts_.find(place); c != counts_.end())
      counter_ = reached_ && counter_ != c->second ? kUnknown : c->second;
    add(Step::Here, place), reached_ = true;
  }
  void go(uint16_t place) {
    if (reached_) add(Step::Go, place);
    reached_ = false;
  }

  // the instructions from `at` up to `end`, where the one that came here goes on
  void range(uint32_t at, uint32_t end) {
    if (++depth_ > 24 || end > program_->size()) failed_ = true;
    std::map<uint32_t, uint16_t> wanted; // jumped to from before
    while (!failed_ && at < end) {
      if (const auto l = wanted.find(at); l != wanted.end()) here(l->second), wanted.erase(l);
      const Instruction& i = (*program_)[at];
      const uint32_t next = at + 1, op = i.word >> 26, to = i.word >> 10 & 0xFFF, n = i.word & 0xFF;
      if (i.what != Do::Flow) {
        if (reached_ && i.what != Do::Nothing) add(Step::Compute, 0, &i);
        at = next;
        continue;
      }
      const bool set = booleans_ >> (i.word >> 22 & 0xF) & 1;
      if (!reached_ && op != 0x27 && op != 0x28) { at = next; continue; }
      switch (op) {
      case 0x22: add(Step::End), reached_ = false, at = next; break;
      case 0x24: range(to, to + n), at = next; break;
      case 0x26:
        if (set) range(to, to + n);
        at = next;
        break;
      case 0x25: {
        const uint16_t yes = places_++, over = places_++;
        add(Step::If, yes, &i), go(over);
        here(yes), range(to, to + n), here(over);
        at = next;
        break;
      }
      case 0x27: case 0x28: {
        if (to < next || to + n > end) { failed_ = true; break; }
        at = to + n;
        if (!reached_) break; // shortcut: nothing jumps into one from outside
        if (op == 0x27) {
          if (set) range(next, to);
          else range(to, to + n);
          break;
        }
        const uint16_t yes = places_++, over = places_++;
        add(Step::If, yes, &i), range(to, to + n), go(over);
        here(yes), range(next, to), here(over);
        break;
      }
      case 0x29: {
        if (to + 1 > end || to < next || loops_.size() > 8) { failed_ = true; break; }
        const uint8_t* count = integers_[i.word >> 22 & 3];
        const uint16_t out = places_++;
        counter_ = count[1];
        loops_.push_back(out);
        for (uint32_t k = 0; k <= count[0] && reached_ && !failed_; ++k) {
          range(next, to + 1);
          if (counter_ != kUnknown) counter_ += static_cast<int8_t>(count[2]);
        }
        loops_.pop_back();
        here(out);
        at = to + 1;
        break;
      }
      case 0x20: case 0x23:
        if (loops_.empty()) { failed_ = true; break; }
        if (op == 0x20) go(loops_.back());
        else add(Step::If, loops_.back(), &i);
        at = next;
        break;
      case 0x2C: case 0x2D: {
        if (to <= at || to > end) { failed_ = true; break; }
        at = next;
        if (op == 0x2D && set == static_cast<bool>(n & 1)) break;
        if (op == 0x2D && wanted.empty()) { at = to; break; }
        const auto [l, added] = wanted.try_emplace(to, places_);
        if (added) ++places_;
        if (op == 0x2C) add(Step::If, l->second, &i);
        else go(l->second);
        break;
      }
      default: failed_ = true;
      }
    }
    if (const auto l = wanted.find(end); l != wanted.end()) here(l->second), wanted.erase(l);
    if (!wanted.empty()) failed_ = true; // into the middle of something
    --depth_;
  }

  static void reads(const Operand& o, int part, Ids& of) {
    if (!o.uniform) of.set(o.reg * 4u + o.part[part]);
  }
  // where every vertex is, whichever way each went
  void meet() {
    std::bitset<kPlaces> away;
    bool ended = false;
    for (Step& s : steps) {
      s.all = !ended && away.none();
      if (s.kind == Step::If || s.kind == Step::Go) away.set(s.place);
      if (s.kind == Step::Here) away.reset(s.place);
      if (s.kind == Step::End) ended = true;
    }
  }
  // from the end: what nothing reads is not made
  void trim(uint64_t outputs, bool both) {
    std::vector<Ids> at(places_);
    Ids live;
    std::vector<Step> kept;
    for (size_t n = steps.size(); n-- > 0;) {
      Step& s = steps[n];
      s.after = live;
      Ids& in = s.reads;
      switch (s.kind) {
      case Step::End:
        if (!both) live.reset();
        for (uint32_t k = 0; k < 64; ++k)
          if (outputs >> k & 1) live.set(128 + k);
        s.after = live;
        break;
      case Step::Go: live = both ? live | at[s.place] : at[s.place], s.after = live; break;
      case Step::Here: at[s.place] = live; break;
      case Step::If: {
        const uint32_t how = s.i->word >> 22 & 3;
        if (how != 3) in.set(192);
        if (how != 2) in.set(193);
        live |= at[s.place], s.after = live, live |= in;
        break;
      }
      case Step::Compute: {
        const Instruction& i = *s.i;
        const uint32_t to = i.to * 4u;
        if (i.what == Do::Cmp) {
          s.mask = static_cast<uint8_t>((live[192] ? 1 : 0) | (live[193] ? 2 : 0));
        } else if (i.what != Do::Mova) {
          for (uint32_t k = 0; k < 4; ++k)
            if (!live[to + k]) s.mask &= static_cast<uint8_t>(~(1u << k));
          if (i.what == Do::LitP) s.mask |= static_cast<uint8_t>((live[192] ? 16 : 0) | (live[193] ? 32 : 0));
        } else {
          s.mask &= 3;
        }
        if (!s.mask) continue;
        const auto has = [&](int k) { return (s.mask >> k & 1) != 0; };
        switch (i.what) {
        case Do::Cmp:
          for (int k = 0; k < 2; ++k)
            if (has(k)) {
              if (s.all) live.reset(192u + static_cast<uint32_t>(k));
              reads(i.a, k, in), reads(i.b, k, in);
            }
          break;
        case Do::Rcp: case Do::Rsq: case Do::Ex2: case Do::Lg2: reads(i.a, 0, in); break;
        case Do::Dp3: case Do::Dp4: case Do::Dph:
          for (int k = 0; k < (i.what == Do::Dp4 ? 4 : 3); ++k) reads(i.a, k, in), reads(i.b, k, in);
          if (i.what == Do::Dph) reads(i.b, 3, in);
          break;
        case Do::Dst:
          if (has(1)) reads(i.a, 1, in), reads(i.b, 1, in);
          if (has(2)) reads(i.a, 2, in);
          if (has(3)) reads(i.b, 3, in);
          break;
        case Do::LitP:
          if (has(0) || has(4)) reads(i.a, 0, in);
          if (has(1)) reads(i.a, 1, in);
          if (has(3) || has(5)) reads(i.a, 3, in);
          if (s.all) live.reset(192), live.reset(193);
          break;
        default:
          for (int k = 0; k < 4; ++k) {
            if (!has(k)) continue;
            reads(i.a, k, in);
            if (i.what == Do::Mov || i.what == Do::Mova || i.what == Do::Flr) continue;
            reads(i.b, k, in);
            if (i.what == Do::Mad) reads(i.c, k, in);
          }
        }
        if (i.what != Do::Cmp && i.what != Do::Mova && s.all)
          for (uint32_t k = 0; k < 4; ++k)
            if (s.mask >> k & 1) live.reset(to + k);
        live |= in;
        break;
      }
      }
      kept.push_back(s);
    }
    std::reverse(kept.begin(), kept.end());
    steps = std::move(kept), first = live;
  }
};

class Assembler {
public:
  Assembler(const Path& path, bool both) : steps_(path.steps), both_(both) {}

  // x19 the state, x20 the uniforms, x21-x24 and x25-x28 each vertex's place in them by either address register
  bool make() {
    out(0xA9800000 | (-20 & 127) << 15 | 30 << 10 | 31 << 5 | 29); // stp x29, x30, [sp, -160]!
    for (uint32_t i = 0; i < 5; ++i) out(0xA9000000 | (2 + 2 * i) << 15 | (20 + 2 * i) << 10 | 31 << 5 | (19 + 2 * i));
    for (uint32_t i = 0; i < 4; ++i) out(0x6D000000 | (12 + 2 * i) << 15 | (9 + 2 * i) << 10 | 31 << 5 | (8 + 2 * i));
    out(0xAA0003E0 | 0 << 16 | 19), out(0xAA0003E0 | 1 << 16 | 20);
    for (uint32_t i = 21; i < 29; ++i) out(0xAA0003E0 | 1 << 16 | i);
    uint32_t places = 0;
    for (const Step& s : steps_)
      if (s.kind != Step::Compute && s.kind != Step::End) places = std::max(places, s.place + 1u);
    places_.resize(places);
    for (at_ = 0; at_ < steps_.size() && !failed_; ++at_) {
      const Step& s = steps_[at_];
      live_ = s.after;
      if (both_) {
        for (size_t id = kAddress; id < 256; ++id) live_.set(id);
        s.kind == Step::Compute ? compute(*s.i, s.mask) : split(s);
      } else switch (s.kind) {
      case Step::Compute: compute(*s.i, s.mask); break;
      case Step::If: branch(*s.i, places_[s.place]); break;
      case Step::Go: flush(), jump(0x14000000, places_[s.place]), forget(); break;
      case Step::Here: flush(), bind(places_[s.place]), forget(); break;
      case Step::End: flush(), out(0x52800000), jump(0x14000000, leave_), forget(); break;
      }
      release();
      for (Slot& slot : slots_)
        if (slot.id >= 0 && slot.id < kUniform && !live_[static_cast<size_t>(slot.id)]) slot = {};
    }
    if (both_) flush(), out(0x52800000), jump(0x14000000, leave_);
    bind(bail_);
    out(0x52800020); // mov w0, 1
    bind(leave_);
    for (uint32_t i = 0; i < 4; ++i) out(0x6D400000 | (12 + 2 * i) << 15 | (9 + 2 * i) << 10 | 31 << 5 | (8 + 2 * i));
    for (uint32_t i = 0; i < 5; ++i) out(0xA9400000 | (2 + 2 * i) << 15 | (20 + 2 * i) << 10 | 31 << 5 | (19 + 2 * i));
    out(0xA8C00000 | 20 << 15 | 30 << 10 | 31 << 5 | 29);
    out(0xD65F03C0);
    return !failed_;
  }
  std::vector<uint32_t> code;

  static constexpr uint32_t kBeyond = 96; // zeros before and after the uniforms

private:
  static constexpr uint32_t kLimit = 60000; // instructions
  static constexpr int kFlagX = 192, kFlagY = 193, kAddress = 194, kHere = 196, kJumped = 197, kUniform = 1000, kBone = 4000;
  struct Slot { int id = -1; bool dirty = false, held = false; uint32_t used = 0; };
  struct Label { int at = -1; std::vector<uint32_t> from; };

  const std::vector<Step>& steps_;
  const bool both_;
  size_t at_ = 0;
  Ids live_;
  Slot slots_[32];
  uint32_t now_ = 0;
  bool failed_ = false;
  Label bail_, leave_;
  std::vector<Label> places_;
  std::bitset<Path::kPlaces> waits_;

  void out(uint32_t word) {
    if (code.size() >= kLimit) failed_ = true;
    else code.push_back(word);
  }
  int three(uint32_t op, int d, int n, int m) { return out(op | uint32_t(m) << 16 | uint32_t(n) << 5 | uint32_t(d)), d; }
  void two(uint32_t op, int d, int n) { out(op | uint32_t(n) << 5 | uint32_t(d)); }
  void copy(int d, int n) { three(0x4EA01C00, d, n, n); }

  // branches: their distance filled in once the place is known
  void jump(uint32_t op, Label& to) {
    if (to.at >= 0) { out(op), patch(static_cast<uint32_t>(code.size() - 1), to.at); return; }
    to.from.push_back(static_cast<uint32_t>(code.size())), out(op);
  }
  void patch(uint32_t from, int to) {
    if (failed_) return;
    const int32_t by = to - static_cast<int32_t>(from);
    uint32_t& word = code[from];
    if ((word & 0xFC000000) == 0x14000000) word |= uint32_t(by) & 0x3FFFFFF;
    else if ((word & 0x7E000000) == 0x36000000) failed_ |= by >= 8192 || by < -8192, word |= (uint32_t(by) & 0x3FFF) << 5;
    else word |= (uint32_t(by) & 0x7FFFF) << 5;
  }
  void bind(Label& l) {
    l.at = static_cast<int>(code.size());
    for (const uint32_t from : l.from) patch(from, l.at);
  }

  // registers
  static uint32_t place(int id) { return static_cast<uint32_t>(id); } // in vectors from the state's start
  void store(Slot& s, int reg) {
    if (s.dirty && live_[static_cast<size_t>(s.id)]) out(0x3D800000 | place(s.id) << 10 | 19 << 5 | uint32_t(reg));
    s.dirty = false;
  }
  int find(int id) {
    for (int r = 0; r < 32; ++r)
      if (slots_[r].id == id) return slots_[r].used = ++now_, slots_[r].held = true, r;
    return -1;
  }
  int fresh() {
    int best = -1;
    uint32_t taken = 0; // that could be given up
    for (int r = 0; r < 32 && best < 0; ++r) {
      if (slots_[r].held) continue;
      if (slots_[r].id < 0) best = r;
      else taken |= 1u << r;
    }
    if (best < 0 && !taken) return failed_ = true, 0;
    if (best < 0) best = last_needed(taken);
    store(slots_[best], best);
    slots_[best] = {-1, false, true, ++now_};
    return best;
  }
  // the one read again last, of those (as far as the next instructions tell; else the one used longest ago)
  int last_needed(uint32_t of) const {
    const auto needs = [&](int id) {
      const Step& s = steps_[at_]; // this one may still ask for it
      return id < kUniform && s.reads[static_cast<size_t>(id)];
    };
    uint32_t others = of;
    for (int r = 0; r < 32; ++r)
      if (of >> r & 1 && needs(slots_[r].id)) others &= ~(1u << r);
    if (others) of = others;
    for (size_t n = at_ + 1; n < steps_.size() && n < at_ + 40 && std::popcount(of) > 1 && steps_[n].kind == Step::Compute; ++n) {
      uint32_t left = of;
      for (int r = 0; r < 32; ++r) {
        if (!(of >> r & 1)) continue;
        const int id = slots_[r].id;
        if (id < kUniform ? steps_[n].reads[static_cast<size_t>(id)] : looks_up(steps_[n], id)) left &= ~(1u << r);
      }
      if (!left) break;
      of = left;
    }
    int best = -1;
    for (int r = 0; r < 32; ++r)
      if (of >> r & 1 && (best < 0 || slots_[r].used < slots_[best].used)) best = r;
    return best;
  }
  static bool looks_up(const Step& s, int id) {
    for (const Operand* o : {&s.i->a, &s.i->b, &s.i->c}) {
      if (!o->uniform) continue;
      if (alike(*o) ? id == kUniform + number_of(*o, s.counter) : id >= bone_id(*o) && id < bone_id(*o) + 4) return true;
    }
    return false;
  }
  static int number_of(const Operand& o, int32_t counter) {
    const int32_t n = o.reg + (o.index == 3 ? counter : 0);
    return n >= 0 && n < 96 ? n : 96; // 96: zeros
  }
  static int bone_id(const Operand& o) { return kBone + ((o.index - 1) * 128 + o.reg) * 4; }
  void name(int reg, int id, bool dirty) { // it holds that from now on
    for (int r = 0; r < 32; ++r)
      if (r != reg && slots_[r].id == id) slots_[r].id = -1, slots_[r].dirty = false;
    slots_[reg].id = id, slots_[reg].dirty = dirty;
  }
  int value(int id) {
    if (const int r = find(id); r >= 0) return r;
    const int r = fresh();
    out(0x3DC00000 | place(id) << 10 | 19 << 5 | uint32_t(r));
    return name(r, id, false), r;
  }
  void release() { for (Slot& s : slots_) s.held = false; }
  void flush() { for (int r = 0; r < 32; ++r) store(slots_[r], r); }
  void forget() { for (Slot& s : slots_) s = {}; }
  void forget_from(int first, int count) {
    for (Slot& s : slots_)
      if (s.id >= first && s.id < first + count) s.id = -1;
  }

  // a uniform all four vertices read alike: its four parts in a register
  int uniform(const Operand& o) {
    const int n = number_of(o, steps_[at_].counter), id = kUniform + n;
    if (const int r = find(id); r >= 0) return r;
    const int r = fresh();
    out(0x3DC00000 | uint32_t(n) << 10 | 20 << 5 | uint32_t(r));
    return name(r, id, false), r;
  }
  // each vertex's own (a bone's): the four parts, made together
  int bone(const Operand& o, int part) {
    const int id = bone_id(o);
    if (const int r = find(id + part); r >= 0) return r;
    int in[4], half[4];
    for (int l = 0; l < 4; ++l) in[l] = fresh(), out(0x3DC00000 | uint32_t(o.reg) << 10 | uint32_t(21 + (o.index - 1) * 4 + l) << 5 | uint32_t(in[l]));
    for (int& r : half) r = fresh();
    three(0x4E803800, half[0], in[0], in[1]), three(0x4E807800, half[1], in[0], in[1]);
    three(0x4E803800, half[2], in[2], in[3]), three(0x4E807800, half[3], in[2], in[3]);
    three(0x4EC03800, in[0], half[0], half[2]), three(0x4EC07800, in[1], half[0], half[2]);
    three(0x4EC03800, in[2], half[1], half[3]), three(0x4EC07800, in[3], half[1], half[3]);
    for (int k = 0; k < 4; ++k) name(in[k], id + k, false), slots_[in[k]].held = k == part;
    for (const int r : half) slots_[r] = {};
    return in[part];
  }
  static bool alike(const Operand& o) { return o.uniform && (o.index == 0 || o.index == 3); }
  // an operand's part for the four, its sign left to the one that asks
  int bare(const Operand& o, int k) {
    if (!o.uniform) return value(o.reg * 4 + o.part[k]);
    if (!alike(o)) return bone(o, o.part[k]);
    const int from = uniform(o), r = fresh();
    out(0x4E000400 | uint32_t(o.part[k] << 3 | 4) << 16 | uint32_t(from) << 5 | uint32_t(r));
    return r;
  }
  int signed_part(const Operand& o, int k) {
    const int r = bare(o, k);
    if (!o.negated) return r;
    const int t = fresh();
    return two(0x6EA0F800, t, r), t;
  }
  // a part of one times that of another; true: to be taken away rather than added
  int times(const Instruction& i, int k, bool& less) {
    const int t = fresh();
    if (i.exact) {
      const int a = signed_part(i.a, k), b = signed_part(i.b, k), u = fresh(), v = fresh();
      three(0x6E20DC00, t, a, b);
      three(0x4E20E400, u, a, a), three(0x4E20E400, v, b, b), three(0x4E201C00, u, u, v);
      three(0x4E20E400, v, t, t), three(0x4E601C00, u, u, v), three(0x4E601C00, t, t, u);
      slots_[u] = {}, slots_[v] = {};
      return less = false, t;
    }
    less = i.a.negated != i.b.negated;
    const Operand *one = &i.a, *all = &i.b;
    if (alike(*one)) std::swap(one, all);
    const int a = bare(*one, k);
    if (alike(*all)) {
      const uint32_t part = all->part[k];
      three(0x4F809000 | (part & 1) << 21 | (part >> 1) << 11, t, a, uniform(*all));
    } else {
      three(0x6E20DC00, t, a, bare(*all, k));
    }
    return t;
  }
  int negated(int r) { return two(0x6EA0F800, r, r), r; }
  int larger(int a, int b) { const int t = fresh(); return three(0x6EA0E400, t, a, b), three(0x6E601C00, t, a, b), t; }
  int smaller(int a, int b) { const int t = fresh(); return three(0x6EA0E400, t, b, a), three(0x6E601C00, t, a, b), t; }
  int zero() { const int t = fresh(); return out(0x6F00E400 | uint32_t(t)), t; }
  int one() { const int t = fresh(); return out(0x4F03F600 | uint32_t(t)), t; }
  int number(float v) {
    uint32_t b;
    std::memcpy(&b, &v, 4);
    const int t = fresh();
    out(0x52800000 | (b & 0xFFFF) << 5 | 9), out(0x72A00000 | (b >> 16) << 5 | 9);
    return two(0x4E040C00, t, 9), t;
  }

  void condition(uint32_t word, int& mask) {
    const bool wants_x = word >> 25 & 1, wants_y = word >> 24 & 1;
    const int how = word >> 22 & 3, t = fresh(), u = fresh();
    if (how != 3) { const int x = value(kFlagX); if (wants_x) copy(t, x); else two(0x6E205800, t, x); }
    if (how != 2) { const int y = value(kFlagY); if (wants_y) copy(u, y); else two(0x6E205800, u, y); }
    if (how == 0) three(0x4EA01C00, t, t, u);
    if (how == 1) three(0x4E201C00, t, t, u);
    mask = how == 3 ? u : t;
  }
  // there when an instruction's condition holds
  void branch(const Instruction& i, Label& there) {
    flush();
    int mask;
    condition(i.word, mask);
    two(0x0E612800, mask, mask);
    two(0x9E660000, 9, mask);
    out(0xB1000400 | 9 << 5 | 31); // cmn x9, 1
    jump(0x54000000, there);       // all four
    jump(0xB5000000 | 9, bail_);   // some
  }

  // going both ways: which vertices go on, and which wait where they jumped to
  void split(const Step& s) {
    const int waits = kJumped + s.place;
    const auto join = [&](int id, int with, bool there) { // `with` is its own from then on
      if (there) three(0x4EA01C00, with, with, value(id));
      name(with, id, true);
    };
    const bool waited = waits_[s.place];
    const auto none = [&] { name(zero(), kHere, true); };
    const auto here = [&] { // a copy
      const int t = fresh();
      if (s.all) out(0x6F07E7E0 | uint32_t(t)); // all of them
      else copy(t, value(kHere));
      return t;
    };
    switch (s.kind) {
    case Step::If: {
      int mask;
      condition(s.i->word, mask);
      const int left = here();
      three(0x4E601C00, left, left, mask);
      if (!s.all) three(0x4E201C00, mask, mask, value(kHere));
      name(left, kHere, true), join(waits, mask, waited), waits_[s.place] = true;
      break;
    }
    case Step::Go: join(waits, here(), waited), waits_[s.place] = true, release(), none(); break;
    case Step::Here:
      if (waited && !s.all && !(at_ + 1 < steps_.size() && steps_[at_ + 1].all)) join(kHere, here_with(waits), false);
      if (const int r = find(waits); r >= 0) slots_[r] = {};
      waits_[s.place] = false;
      break;
    default: none(); break;
    }
  }
  int here_with(int waits) {
    const int t = fresh();
    return three(0x4EA01C00, t, value(kHere), value(waits));
  }
  // a result: of the vertices that are not here, what it was
  void result(int reg, int id) {
    if (both_ && !steps_[at_].all) three(0x6EE01C00, reg, value(id), value(kHere));
    name(reg, id, true);
  }

  void compute(const Instruction& i, uint32_t mask) {
    int made[4] = {-1, -1, -1, -1};
    const auto each = [&](const auto& f) {
      for (int k = 0; k < 4; ++k)
        if (mask >> k & 1) made[k] = f(k);
    };
    const auto own = [&](int r) { const int t = fresh(); return copy(t, r), t; }; // not one that has a name
    const auto same = [&](const auto& f) {
      if (!mask) return;
      const int r = f();
      bool first = true;
      each([&](int) { return std::exchange(first, false) ? r : own(r); });
    };
    const auto dot = [&](int parts) {
      bool less;
      int sum = times(i, 0, less);
      if (less) negated(sum);
      for (int k = 1; k < parts; ++k) {
        const int p = times(i, k, less);
        three(less ? 0x4EA0D400 : 0x4E20D400, sum, sum, p);
        slots_[p] = {};
      }
      return sum;
    };
    switch (i.what) {
    case Do::Mov: each([&](int k) { return own(signed_part(i.a, k)); }); break;
    case Do::Mova:
      for (int k = 0; k < 2; ++k)
        if (mask >> k & 1) {
          const int t = made[k] = fresh(), edge = fresh();
          two(0x4EA1B800, t, signed_part(i.a, k));
          out(0x4F000400 | (kBeyond >> 5) << 16 | (kBeyond & 31) << 5 | uint32_t(edge)); // all that is further is zeros too
          three(0x4EA06C00, t, t, edge), two(0x6EA0B800, edge, edge), three(0x4EA06400, t, t, edge);
        }
      for (int k = 0; k < 2; ++k) {
        if (made[k] < 0) continue;
        if (both_) result(made[k], kAddress + k);
        for (int l = 0; l < 4; ++l) {
          out(0x4E002C00 | uint32_t(l << 3 | 4) << 16 | uint32_t(made[k]) << 5 | 9); // smov x9
          out(0x8B000000 | 9 << 16 | 4 << 10 | 20 << 5 | uint32_t(21 + k * 4 + l));
        }
        forget_from(kBone + k * 512, 512);
      }
      return;
    case Do::Rcp: same([&] { const int a = signed_part(i.a, 0), t = one(); return three(0x6E20FC00, t, t, a), t; }); break;
    case Do::Rsq: same([&] { const int a = signed_part(i.a, 0), r = fresh(), t = one(); return two(0x6EA1F800, r, a), three(0x6E20FC00, t, t, r), t; }); break;
    case Do::Ex2: case Do::Lg2:
      same([&] {
        const int a = signed_part(i.a, 0);
        out(0x3D800000 | uint32_t(offsetof(Four, scratch)) / 16 << 10 | 19 << 5 | uint32_t(a));
        flush(), forget();
        out(0x91000000 | uint32_t(offsetof(Four, scratch)) << 10 | 19 << 5 | 0);
        const uint64_t to = reinterpret_cast<uint64_t>(i.what == Do::Ex2 ? &four_exp2 : &four_log2);
        for (uint32_t k = 0; k < 4; ++k) out((k ? 0xF2800000 : 0xD2800000) | k << 21 | uint32_t(to >> (16 * k) & 0xFFFF) << 5 | 9);
        out(0xD63F0000 | 9 << 5);
        const int r = fresh();
        out(0x3DC00000 | uint32_t(offsetof(Four, scratch)) / 16 << 10 | 19 << 5 | uint32_t(r));
        return r;
      });
      break;
    case Do::Flr: each([&](int k) { const int t = fresh(); return two(0x4E219800, t, signed_part(i.a, k)), t; }); break;
    case Do::LitP: {
      const int none = zero();
      const int fx = mask & 16 ? three(0x6E20E400, fresh(), signed_part(i.a, 0), none) : -1, fy = mask & 32 ? three(0x6E20E400, fresh(), signed_part(i.a, 3), none) : -1;
      each([&](int k) {
        if (k == 1) return smaller(number(127.9961f), larger(number(-127.9961f), signed_part(i.a, 1)));
        return k == 2 ? own(none) : larger(signed_part(i.a, k), none);
      });
      if (fx >= 0) result(fx, kFlagX);
      if (fy >= 0) result(fy, kFlagY);
      break;
    }
    case Do::Add:
      each([&](int k) {
        const int a = bare(i.a, k), b = bare(i.b, k), t = fresh();
        if (i.a.negated && i.b.negated) return three(0x4E20D400, t, a, b), negated(t);
        if (i.a.negated) return three(0x4EA0D400, t, b, a), t;
        return three(i.b.negated ? 0x4EA0D400 : 0x4E20D400, t, a, b), t;
      });
      break;
    case Do::Mul: each([&](int k) { bool less; const int t = times(i, k, less); return less ? negated(t) : t; }); break;
    case Do::Mad:
      each([&](int k) {
        bool less;
        const int t = times(i, k, less), c = signed_part(i.c, k);
        return less ? three(0x4EA0D400, t, c, t) : three(0x4E20D400, t, t, c), t;
      });
      break;
    case Do::Dp3: same([&] { return dot(3); }); break;
    case Do::Dp4: same([&] { return dot(4); }); break;
    case Do::Dph: same([&] { const int t = dot(3), b = signed_part(i.b, 3); return three(0x4E20D400, t, t, b), t; }); break;
    case Do::Dst:
      each([&](int k) {
        if (k == 0) return one();
        if (k == 1) { bool less; const int t = times(i, 1, less); return less ? negated(t) : t; }
        return own(signed_part(k == 2 ? i.a : i.b, k));
      });
      break;
    case Do::Sge: case Do::Slt:
      each([&](int k) {
        const int a = signed_part(i.a, k), b = signed_part(i.b, k), t = one(), m = fresh();
        if (i.what == Do::Sge) three(0x6E20E400, m, a, b);
        else three(0x6EA0E400, m, b, a);
        return three(0x4E201C00, t, t, m), t;
      });
      break;
    case Do::Max: each([&](int k) { const int a = signed_part(i.a, k), b = signed_part(i.b, k); return larger(a, b); }); break;
    case Do::Min: each([&](int k) { const int a = signed_part(i.a, k), b = signed_part(i.b, k); return smaller(a, b); }); break;
    case Do::Cmp: {
      int flag[2] = {-1, -1};
      for (int k = 0; k < 2; ++k) {
        if (!(mask >> k & 1)) continue;
        const int a = signed_part(i.a, k), b = signed_part(i.b, k), t = flag[k] = fresh();
        switch (i.word >> (k ? 21 : 24) & 7) {
        case 0: three(0x4E20E400, t, a, b); break;
        case 1: three(0x4E20E400, t, a, b), two(0x6E205800, t, t); break;
        case 2: three(0x6EA0E400, t, b, a); break;
        case 3: three(0x6E20E400, t, b, a); break;
        case 4: three(0x6EA0E400, t, a, b); break;
        case 5: three(0x6E20E400, t, a, b); break;
        default: three(0x6EA08C00, t, t, t); break;
        }
      }
      if (flag[0] >= 0) result(flag[0], kFlagX);
      if (flag[1] >= 0) result(flag[1], kFlagY);
      return;
    }
    default: failed_ = true; return;
    }
    for (int k = 0; k < 4; ++k)
      if (made[k] >= 0) result(made[k], i.to * 4 + k);
  }
};

// the uniforms between zeros: a vertex's place in them is looked up as it is
struct Padded { float vectors[Assembler::kBeyond + 96 + Assembler::kBeyond][4]; };

struct Code {
  using Run = uint32_t (*)(Four*, const float (*)[4]);
  Run run = nullptr;
  size_t bytes = 0;
  uint32_t inputs = 0;              // read by the program, a bit each
  std::vector<uint8_t> zeros, ones; // Four::regs' numbers read before anything is put there, set before each four

  Code() = default;
  Code(const Code&) = delete;
  ~Code() { if (run) munmap(reinterpret_cast<void*>(run), bytes); }

  void make(const Path& path, bool both) {
    Assembler to(path, both);
    if (!to.make()) return;
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    bytes = (to.code.size() * 4 + page - 1) / page * page;
    void* at = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (at == MAP_FAILED) return;
    std::memcpy(at, to.code.data(), to.code.size() * 4);
    if (mprotect(at, bytes, PROT_READ | PROT_EXEC) != 0) { munmap(at, bytes); return; } // a system that does not let it
    __builtin___clear_cache(static_cast<char*>(at), static_cast<char*>(at) + to.code.size() * 4);
    run = reinterpret_cast<Run>(at);
    for (uint32_t id = 0; id < 192; ++id)
      if (path.first[id]) {
        if (id < 64) inputs |= 1u << (id / 4);
        else (id < 128 && id % 4 == 3 ? ones : zeros).push_back(static_cast<uint8_t>(id));
      }
  }
};

struct Native {
  uint32_t booleans = 0;
  uint8_t integers[4][4] = {};
  uint64_t outputs = 0;
  Code one, both;                             // the way all four go; every way
  mutable std::atomic<int> apart{0};          // over kApart: its vertices rarely go one way
  static constexpr int kApart = 64;

  void make(const std::vector<Instruction>& code, uint32_t entry) {
    static const bool never = std::getenv("PN_NO_NATIVE_VERTICES") != nullptr;
    Path path;
    if (never || !path.follow(code, entry, booleans, integers, outputs, false)) return;
    one.make(path, false);
    Path every;
    if (path.forks() && every.follow(code, entry, booleans, integers, outputs, true)) both.make(every, true);
  }
};

// a program's, for each of the booleans, integers and outputs its draws came with
struct Natives {
  uint32_t booleans = 0;     // those it looks at
  uint8_t integers = 0;
  std::vector<std::unique_ptr<Native>> made;

  void look(const std::vector<Instruction>& code) {
    for (const Instruction& i : code) {
      const uint32_t op = i.word >> 26;
      if (i.what != Do::Flow) continue;
      if (op == 0x26 || op == 0x27 || op == 0x2D) booleans |= 1u << (i.word >> 22 & 0xF);
      if (op == 0x29) integers |= static_cast<uint8_t>(1u << (i.word >> 22 & 3));
    }
  }
  const Native* of(const std::vector<Instruction>& code, uint32_t entry, const draw::DrawUniforms& du, const Uniforms& u) {
    Native like;
    like.booleans = u.booleans & booleans;
    for (int k = 0; k < 4; ++k)
      if (integers >> k & 1) std::memcpy(like.integers[k], u.integers[k], 3);
    for (uint32_t k = 0; k < 24; ++k)
      if (const uint32_t at = du.loaders[4 + k / 4][2] >> (k % 4 * 8) & 0xFF; at < 64) like.outputs |= uint64_t{1} << at;
    for (const auto& n : made)
      if (n->booleans == like.booleans && n->outputs == like.outputs && std::memcmp(n->integers, like.integers, sizeof like.integers) == 0) return n.get();
    if (made.size() >= 64) return nullptr; // one that changes all the time: not worth its making
    auto& n = made.emplace_back(std::make_unique<Native>());
    n->booleans = like.booleans, n->outputs = like.outputs, std::memcpy(n->integers, like.integers, sizeof like.integers);
    n->make(code, entry);
    return n.get();
  }
};

// four numbers turned: a vertex each in, a part each out, or back
inline void turn(float32x4_t (&v)[4]) {
  const float32x4_t a = vzip1q_f32(v[0], v[1]), b = vzip2q_f32(v[0], v[1]), c = vzip1q_f32(v[2], v[3]), d = vzip2q_f32(v[2], v[3]);
  v[0] = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(a), vreinterpretq_f64_f32(c)));
  v[1] = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(a), vreinterpretq_f64_f32(c)));
  v[2] = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(b), vreinterpretq_f64_f32(d)));
  v[3] = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(b), vreinterpretq_f64_f32(d)));
}

// as shade(), by the program's own code; the first vertex left to it: `end`, or where it is better done there
uint32_t shade_native(const Work& w, const Native& native, const draw::DrawUniforms& du, const Uniforms& u, uint32_t first, uint32_t end,
                      const auto& others) {
  Four s;
  std::memset(&s, 0, sizeof s);
  Padded padded;
  std::memset(&padded, 0, sizeof padded);
  std::memcpy(padded.vectors[Assembler::kBeyond], u.vectors, sizeof u.vectors);
  struct Array { const uint8_t* from; size_t room; uint32_t stride, kind, parts; uint8_t input; };
  Array arrays[16];
  uint32_t count = 0;
  for (uint32_t i = 0; i < 16; ++i) {
    if (!((native.one.inputs | native.both.inputs) >> i & 1)) continue;
    const uint32_t f = i < 12 ? du.loaders[i][3] : du.loaders[i - 12][2];
    if (f == 0) {
      for (int k = 0; k < 4; ++k) s.regs[i][k] = vdupq_n_f32(du.defaults[i][k]);
      continue;
    }
    const uint32_t* of = du.loaders[f >> 20 & 15];
    const size_t at = size_t{of[0]} + (f & 0xFFFF);
    arrays[count++] = {w.arena + at, at < w.arena_bytes ? w.arena_bytes - at : 0, of[1], f >> 16 & 3, (f >> 18 & 3) + 1, static_cast<uint8_t>(i)};
  }
  const float32x4_t zero = vdupq_n_f32(0), one = vdupq_n_f32(1);
  uint32_t place[24]; // of each output's numbers in the state
  for (uint32_t k = 0; k < 24; ++k) {
    const uint32_t at = du.loaders[4 + k / 4][2] >> (k % 4 * 8) & 0xFF;
    place[k] = at > 63 ? UINT32_MAX : 128 + at;
  }
  const auto output = [&](uint32_t k) { return place[k] == UINT32_MAX ? zero : s.regs[place[k] >> 2][place[k] & 3]; };
  const auto run = [&](const Code& code) {
    for (const uint8_t n : code.zeros) s.regs[n >> 2][n & 3] = zero;
    for (const uint8_t n : code.ones) s.regs[n >> 2][n & 3] = one;
    std::memset(s.masks, 0, 5 * sizeof s.masks[0]);
    return code.run(&s, padded.vectors + Assembler::kBeyond) == 0;
  };
  uint32_t apart = 0, done = 0;
  bool every = native.both.run && native.apart.load(std::memory_order_relaxed) > Native::kApart;
  for (; first < end; first += 4) {
    const uint32_t lanes = std::min(end - first, 4u);
    for (uint32_t a = 0; a < count; ++a) {
      const Array& in = arrays[a];
      const uint32_t size = in.kind < 2 ? 1 : in.kind == 2 ? 2 : 4, bytes = in.parts * size;
      float32x4_t v[4];
      for (uint32_t l = 0; l < 4; ++l) {
        const size_t at = size_t{first + std::min(l, lanes - 1)} * in.stride;
        alignas(16) uint8_t part[16] = {};
        if (at + 16 <= in.room) {
          const uint8_t* from = in.from + at;
          if (in.kind == 3) v[l] = vreinterpretq_f32_u8(vld1q_u8(from));
          else if (in.kind == 2) v[l] = vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u8(vld1_u8(from))));
          else if (in.kind == 1) v[l] = vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(vld1_u8(from)))));
          else v[l] = vcvtq_f32_s32(vmovl_s16(vget_low_s16(vmovl_s8(vreinterpret_s8_u8(vld1_u8(from))))));
          continue;
        }
        if (at + bytes <= in.room) std::memcpy(part, in.from + at, bytes); // the last ones; none past the end
        if (in.kind == 3) v[l] = vreinterpretq_f32_u8(vld1q_u8(part));
        else if (in.kind == 2) v[l] = vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u8(vld1_u8(part))));
        else if (in.kind == 1) v[l] = vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(vld1_u8(part)))));
        else v[l] = vcvtq_f32_s32(vmovl_s16(vget_low_s16(vmovl_s8(vreinterpret_s8_u8(vld1_u8(part))))));
      }
      turn(v);
      float32x4_t* to = s.regs[in.input];
      for (uint32_t k = 0; k < 4; ++k) to[k] = k < in.parts ? v[k] : k == 3 ? one : zero;
    }
    if (every) {
      run(native.both);
    } else if (!run(native.one)) {
      if (native.both.run) {
        native.apart.fetch_add(4, std::memory_order_relaxed);
        run(native.both);
        every = ++apart > 4 && apart * 2 > done;
      } else {
        others(first, first + lanes);
        if (++apart > 16 && apart * 4 > done) return std::min(first + 4, end); // most branch apart: sixteen at a time then
        ++done;
        continue;
      }
    } else if (native.both.run && native.apart.load(std::memory_order_relaxed) > 0) {
      native.apart.fetch_sub(1, std::memory_order_relaxed);
    }
    ++done;
    const float32x4_t x = output(0), y = output(1), z = output(2), pw = output(3);
    const float32x4_t up = vaddq_f32(vmulq_n_f32(y, du.clip[2]), vmulq_n_f32(pw, du.clip[3]));
    float32x4_t beyond = vaddq_f32(vmulq_n_f32(x, du.clip_plane[0]), vmulq_n_f32(y, du.clip_plane[1]));
    beyond = vaddq_f32(vaddq_f32(beyond, vmulq_n_f32(z, du.clip_plane[2])), vmulq_n_f32(pw, du.clip_plane[3]));
    float32x4_t row[draw::kWorkedVectors][4] = {
        {vaddq_f32(vmulq_n_f32(x, du.clip[0]), vmulq_n_f32(pw, du.clip[1])), du.loaders[10][2] ? vnegq_f32(up) : up, vnegq_f32(z), pw},
        {output(8), output(9), output(10), output(11)}, {output(12), output(13), output(14), output(15)},
        {output(4), output(5), output(6), output(7)}, {output(18), output(19), output(20), output(16)},
        {output(22), output(23), beyond, zero}};
    float* to = w.out + size_t{first} * draw::kWorkedVectors * 4;
    for (uint32_t r = 0; r < draw::kWorkedVectors; ++r) {
      turn(row[r]);
      for (uint32_t l = 0; l < lanes; ++l) vst1q_f32(to + (l * draw::kWorkedVectors + r) * 4, row[r][l]);
    }
  }
  return end;
}

} // namespace
} // namespace picanative::vertex_batch

#endif
