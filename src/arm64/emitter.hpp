#pragma once
#include "allegrex/ir.hpp"
#include <format>
#include <ostream>
#include <psprecomp/runtime.hpp>
namespace psprecomp::arm64 {
using allegrex::Instruction;
using allegrex::Program;
using allegrex::U;
// w8-11 and w17 are transient. Preserve w12 (budget), w13 (return PC),
// w14 (branch predicate), w15 (indirect target) across every delay slot.
struct Emitter {
  const Program &p;
  std::ostream &o;
  template <typename... A> void line(std::format_string<A...> fmt, A &&...a) {
    o << std::format(fmt, std::forward<A>(a)...) << '\n';
  }
  static std::string reg(U r) {
    if (!r)
      return "wzr";
    if (r >= 2 && r <= 9)
      return "w" + std::to_string(r - 2);
    if (r >= 16 && r <= 19)
      return "w" + std::to_string(r + 9);
    if (r == 29)
      return "w22";
    if (r == 28)
      return "w23";
    if (r == 31)
      return "w24";
    return "";
  }
  std::string read(U r, std::string temp = "w8") {
    auto s = reg(r);
    if (!s.empty())
      return s;
    line("ldr {}, [x19,#{}]", temp, r * 4);
    return temp;
  }
  void write(U r, const std::string &v) {
    if (!r)
      return;
    auto s = reg(r);
    if (s.empty())
      line("str {}, [x19,#{}]", v, r * 4);
    else if (s != v)
      line("mov {}, {}", s, v);
  }
  void imm(const std::string &r, U value) {
    if (value >= 0xffff0000)
      line("movn {}, #{}", r, ~value);
    else if (!(value & 65535))
      line("movz {}, #{}, lsl #16", r, value >> 16);
    else {
      line("movz {}, #{}", r, value & 65535);
      if (value >> 16)
        line("movk {}, #{}, lsl #16", r, value >> 16);
    }
  }
  void offset(const std::string &dst, const std::string &src, int n) {
    if (src == "wzr")
      imm(dst, n);
    else if (!n) {
      if (dst != src)
        line("mov {}, {}", dst, src);
    } else if (std::abs(n) < 4096)
      line("{} {}, {}, #{}", n < 0 ? "sub" : "add", dst, src, std::abs(n));
    else {
      imm("w17", n);
      line("add {}, {}, w17", dst, src);
    }
  }
  bool trig[6]{};
  void math_helpers();
  bool operation(const Instruction &);
  bool memory(const Instruction &);
  bool vector(const DecodedInstruction &);
  void prefixes();
  bool floating(const DecodedInstruction &);
  bool branch(const Instruction &);
  void jump(U);
  void cache(bool);
  void services();
  void boundary(bool);
  void lookup();
  void regions();
};
} // namespace psprecomp::arm64
