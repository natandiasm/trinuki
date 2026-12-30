// A vertex program as the body of the GPU's vertex stage, for the booleans and integers a draw has: part of
// vertex_batch.cpp. Phones' compilers made 10 to 30 thousand instructions of a whole program, with its arrays and every
// way through it, in seconds; the one way a draw goes is a few hundred. Each part of a register is a variable of its own,
// and what a vertex skips where they branch apart is behind `here`: no loop, no array, no routine.
#pragma once

#include "vertex_path.hpp"

#include <sstream>
#include <string>

namespace picanative::vertex_batch {
namespace {

class Writer {
public:
  Writer(const Path& path, uint64_t outputs) : steps_(path.steps) {
    for (uint32_t k = 0; k < 64; ++k)
      if (outputs >> k & 1) used_.set(128 + k);
  }

  std::string make() {
    std::ostringstream head;
    for (const Step& s : steps_) {
      apart_ |= s.kind == Step::If;
      if (s.kind != Step::Compute && s.kind != Step::End) places_ = std::max(places_, s.place + 1);
    }
    if (apart_) {
      head << "  var here = true;\n";
      for (int i = 0; i < places_; ++i) head << "  var j" << i << " = false;\n";
    }
    for (const Step& s : steps_)
      if (s.kind == Step::Compute) {
        guard(apart_ && !s.all), compute(*s.i, s.mask, s.counter), endless(*s.i, s.mask, s.all);
      } else if (apart_) {
        guard(false), turn(s);
      }
    guard(false);
    for (uint32_t id = 64; id < 192; ++id)
      if (used_[id]) head << "  var " << name(id) << " = " << (id < 128 && id % 4 == 3 ? "1.0" : "0.0") << ";\n";
    if (used_[192]) head << "  var ccx = false;\n";
    if (used_[193]) head << "  var ccy = false;\n";
    if (used_[194]) head << "  var ax = 0;\n";
    if (used_[195]) head << "  var ay = 0;\n";
    return head.str() + out_.str();
  }
  uint32_t inputs = 0; // read, a bit each
  bool leaner = false; // than with Instruction::exact alone

private:
  const std::vector<Step>& steps_;
  std::ostringstream out_;
  Ids used_, endless_; // the registers' parts in the text; those that may hold an infinity where the program is
  int places_ = 0, temporaries_ = 0;
  bool apart_ = false, guarded_ = false;
  std::map<std::pair<int, int>, std::string> bones_; // the uniforms read by an address register, while it stays as it is

  static std::string name(uint32_t id) { return (id < 128 ? "r" : "o") + std::to_string(id / 4 % 16) + "xyzw"[id % 4]; }
  void guard(bool on) {
    if (on == guarded_) return;
    out_ << (on ? "  if (here) {\n" : "  }\n");
    guarded_ = on, bones_.clear();
  }
  void turn(const Step& s) {
    const std::string j = "j" + std::to_string(s.place);
    switch (s.kind) {
    case Step::If: {
      const uint32_t word = s.i->word, how = word >> 22 & 3;
      if (how != 3) used_.set(192);
      if (how != 2) used_.set(193);
      const std::string x = word >> 25 & 1 ? "ccx" : "!ccx", y = word >> 24 & 1 ? "ccy" : "!ccy";
      out_ << "  " << j << " = " << j << " || (here && " << (how == 0 ? "(" + x + " || " + y + ")" : how == 1 ? x + " && " + y : how == 2 ? x : y) << ");\n"
           << "  here = here && !" << j << ";\n";
      break;
    }
    case Step::Go: out_ << "  " << j << " = " << j << " || here;\n  here = false;\n"; break;
    case Step::Here: out_ << "  here = here || " << j << ";\n"; break;
    default: out_ << "  here = false;\n";
    }
  }
  std::string read(const Operand& o, int part, int32_t counter) {
    const std::string sign = o.negated ? "-" : "";
    const char p = "xyzw"[o.part[part]];
    if (!o.uniform) {
      if (o.reg < 16) return inputs |= 1u << o.reg, sign + "v" + std::to_string(o.reg) + "." + p;
      const uint32_t id = o.reg * 4u + o.part[part];
      return used_.set(id), sign + name(id);
    }
    if (o.index == 0 || o.index == 3) {
      const int64_t n = int64_t{o.reg} + (o.index ? counter : 0);
      return n >= 0 && n < 96 ? sign + "vsu.c[" + std::to_string(n) + "]." + p : sign + "0.0";
    }
    used_.set(193u + o.index);
    std::string& bone = bones_[{o.index, o.reg}];
    if (bone.empty()) {
      bone = "b" + std::to_string(temporaries_++);
      out_ << "  let " << bone << " = cu(" << static_cast<int>(o.reg) << " + " << (o.index == 1 ? "ax" : "ay") << ");\n";
    }
    return sign + bone + "." + p;
  }
  bool may_end(const Operand& o, int part) const { return o.uniform || o.reg < 16 || !endless_[o.reg * 4u + o.part[part]]; }
  // Instruction::exact is for a register anywhere in the program: 0 times infinity costs six steps for one, and the most of
  // a program with bones is before the one reciprocal, of its normal. Here for each part, as far as the program has come
  void endless(const Instruction& i, uint8_t mask, bool all) {
    if (i.what >= Do::Cmp && i.what != Do::Mad) return;
    if (i.what == Do::Mova) return;
    const auto a = [&](int k) { return !may_end(i.a, k); };
    const auto b = [&](int k) { return !may_end(i.b, k); };
    Ids now;
    for (int k = 0; k < 4; ++k) {
      if (!(mask >> k & 1)) continue;
      bool on = false;
      switch (i.what) {
      case Do::Rcp: case Do::Rsq: case Do::Ex2: case Do::Lg2: on = true; break;
      case Do::Sge: case Do::Slt: break;
      case Do::Mov: case Do::Flr: case Do::LitP: on = a(k); break;
      case Do::Mad: on = a(k) || b(k) || !may_end(i.c, k); break;
      case Do::Dp3: case Do::Dp4: case Do::Dph:
        for (int n = 0; n < 4; ++n) on |= a(n) || b(n);
        break;
      default: on = a(k) || b(k);
      }
      const uint32_t id = i.to * 4u + static_cast<uint32_t>(k);
      now.set(id, on);
      if (all) endless_.reset(id);
    }
    endless_ |= now;
  }
  void compute(const Instruction& i, uint8_t mask, int32_t counter) {
    const auto has = [&](int k) { return (mask >> k & 1) != 0; };
    const auto a = [&](int k) { return read(i.a, k, counter); };
    const auto b = [&](int k) { return read(i.b, k, counter); };
    const auto c = [&](int k) { return read(i.c, k, counter); };
    const auto product = [&](int k) {
      const std::string x = a(k), y = b(k);
      const bool exact = i.exact && !(may_end(i.a, k) && may_end(i.b, k));
      leaner |= i.exact && !exact;
      return exact ? "pmul1(" + x + ", " + y + ")" : x + " * " + y;
    };
    // all made before any is stored: an instruction may read what it writes
    std::vector<std::pair<std::string, std::string>> made; // where to, what
    const auto put = [&](int k, const std::string& value) {
      const uint32_t id = i.to * 4u + static_cast<uint32_t>(k);
      used_.set(id), made.emplace_back(name(id), value);
    };
    const auto same = [&](const std::string& value) {
      const std::string t = "t" + std::to_string(temporaries_++);
      out_ << "  let " << t << " = " << value << ";\n";
      for (int k = 0; k < 4; ++k)
        if (has(k)) put(k, t);
    };
    const auto each = [&](const auto& value) {
      for (int k = 0; k < 4; ++k)
        if (has(k)) put(k, value(k));
    };
    const auto call = [&](const char* f, int k) { const std::string x = a(k); return f + ("(" + x + ", ") + b(k) + ")"; };
    const auto compared = [&](uint32_t mode, int k) -> std::string {
      static const char* const kHow[6] = {" == ", " != ", " < ", " <= ", " > ", " >= "};
      if (mode > 5) return "true";
      const std::string x = a(k);
      return x + kHow[mode] + b(k);
    };
    const auto dot3 = [&] { const std::string x = product(0), y = product(1); return "(" + x + " + " + y + ") + " + product(2); };
    switch (i.what) {
    case Do::Mov: each(a); break;
    case Do::Add: each([&](int k) { const std::string x = a(k); return x + " + " + b(k); }); break;
    case Do::Mul: each(product); break;
    case Do::Mad: each([&](int k) { const std::string x = product(k); return x + " + " + c(k); }); break;
    case Do::Max: each([&](int k) { return call("pmax1", k); }); break;
    case Do::Min: each([&](int k) { return call("pmin1", k); }); break;
    case Do::Flr: each([&](int k) { return "floor(" + a(k) + ")"; }); break;
    case Do::Sge: each([&](int k) { return "select(0.0, 1.0, " + compared(5, k) + ")"; }); break;
    case Do::Slt: each([&](int k) { return "select(0.0, 1.0, " + compared(2, k) + ")"; }); break;
    case Do::Dp3: same(dot3()); break;
    case Do::Dp4: { const std::string x = dot3(); same("(" + x + ") + " + product(3)); break; }
    case Do::Dph: { const std::string x = dot3(); same("(" + x + ") + " + b(3)); break; }
    case Do::Rcp: same("1.0 / " + ("(" + a(0) + ")")); break;
    case Do::Rsq: same("1.0 / sqrt(" + a(0) + ")"); break;
    case Do::Ex2: same("exp2(" + a(0) + ")"); break;
    case Do::Lg2: same("log2(" + a(0) + ")"); break;
    case Do::Dst:
      if (has(0)) put(0, "1.0");
      if (has(1)) put(1, product(1));
      if (has(2)) put(2, a(2));
      if (has(3)) put(3, b(3));
      break;
    case Do::LitP:
      if (has(0)) put(0, "pmax1(" + a(0) + ", 0.0)");
      if (has(1)) put(1, "clamp(" + a(1) + ", -127.9961, 127.9961)");
      if (has(2)) put(2, "0.0");
      if (has(3)) put(3, "pmax1(" + a(3) + ", 0.0)");
      if (has(4)) used_.set(192), made.emplace_back("ccx", a(0) + " >= 0.0");
      if (has(5)) used_.set(193), made.emplace_back("ccy", a(3) + " >= 0.0");
      break;
    case Do::Cmp:
      if (has(0)) used_.set(192), made.emplace_back("ccx", compared(i.word >> 24 & 7, 0));
      if (has(1)) used_.set(193), made.emplace_back("ccy", compared(i.word >> 21 & 7, 1));
      break;
    case Do::Mova:
      if (has(0)) used_.set(194), made.emplace_back("ax", "i32(" + a(0) + ")");
      if (has(1)) used_.set(195), made.emplace_back("ay", "i32(" + a(1) + ")");
      std::erase_if(bones_, [&](const auto& bone) { return has(bone.first.first - 1); });
      break;
    default: break;
    }
    if (made.size() > 1)
      for (auto& [to, value] : made)
        if (value.find_first_of(" (") != std::string::npos || value[0] == 'r' || value[0] == '-') { // a number, a uniform or what same() named is as it is
          const std::string t = "t" + std::to_string(temporaries_++);
          out_ << "  let " << t << " = " << value << ";\n";
          value = t;
        }
    for (const auto& [to, value] : made) out_ << "  " << to << " = " << value << ";\n";
  }
};

} // namespace
} // namespace picanative::vertex_batch
