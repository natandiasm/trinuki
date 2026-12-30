// A vertex program as one kind of its draws goes through it: part of vertex_batch.cpp, for those that write it out as the
// processor's code (vertex_native.hpp) and as the GPU's (vertex_straight.hpp). What the draw's booleans and integers decide
// is followed, loops and routines written out, and what no output needs left out.
#pragma once

#include <algorithm>
#include <bitset>
#include <cstdint>
#include <map>
#include <vector>

namespace picanative::vertex_batch {
namespace {

using Ids = std::bitset<256>; // the registers' parts (inputs, temporaries, outputs), from 192 the flags, the address registers and what else is known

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
  int depth_ = 0, back_ = 0; // blocks under way; jumps back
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
        const bool ahead = to >= next && to <= end;
        at = next;
        if (op == 0x2D && set == static_cast<bool>(n & 1)) break;
        // back too, outside of every block: a program that begins at one of several entries and goes on in a shared part
        if (op == 0x2D && wanted.empty() && (ahead || (depth_ == 1 && to < end && ++back_ < 64))) { at = to; break; }
        if (!ahead) { failed_ = true; break; }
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

} // namespace
} // namespace picanative::vertex_batch
