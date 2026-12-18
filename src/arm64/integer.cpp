#include "emitter.hpp"
namespace psprecomp::arm64 {
bool Emitter::operation(const Instruction &i) {
  const auto &d = i.d;
  if (!d.valid())
    return false;
  if (!d.word || d.name == "cache")
    return true;
  if (d.name == "sync") {
    line("dmb ish");
    return true;
  }
  if (d.name == "break" || d.name == "syscall") {
    imm("w16", i.pc);
    imm("w8", d.word);
    line("str w8,[x19,#{}]\nstr w16,[x19,#{}]\nmov w8,#{}\nb Lexit",
         offsetof(State, fault_instruction), offsetof(State, fault_pc),
         int(d.name == "break" ? StopReason::breakpoint : StopReason::syscall));
    return true;
  }
  if (d.op == 50 || d.op == 53 || d.op == 54 || d.op == 58 || d.op == 61 ||
      d.op == 62)
    return memory(i);
  if (d.op == 17 || d.name.starts_with("v"))
    return floating(d);
  if (d.op >= 32)
    return memory(i);
  U f = d.function;
  if (d.op == 28)
    f = f == 32 ? 22 : f == 33 ? 23 : f;
  U dest = (d.op >= 8 && d.op <= 15) || (d.op == 31 && f != 32) ? d.rt : d.rd;
  auto out = reg(dest);
  if (out.empty() || !dest)
    out = "w10";
  auto left = [&] { return read(d.rs); };
  auto right = [&] { return read(d.rt, "w9"); };
  int n = std::int16_t(d.word);
  // Writes to $zero are elided only after side-effecting operations have
  // been handled. Arithmetic with a constant zero source folds directly.
  if (!dest && (d.op >= 8 && d.op <= 15))
    return true;
  if (d.op >= 10 && d.op <= 14 && !d.rs)
    imm(out, d.op == 10   ? n > 0
             : d.op == 11 ? n != 0
             : d.op == 12 ? 0
                          : d.word & 65535);
  else if (d.op == 15)
    imm(out, d.word << 16);
  else if (d.op == 8 || d.op == 9)
    offset(out, left(), n);
  else if (d.op >= 10 && d.op <= 14) {
    imm("w9", d.op < 12 ? U(n) : d.word & 65535);
    if (d.op < 12)
      line("cmp {}, w9\ncset {}, {}", left(), out, d.op == 10 ? "lt" : "lo");
    else
      line("{} {}, {}, w9",
           d.op == 12   ? "and"
           : d.op == 13 ? "orr"
                        : "eor",
           out, left());
  } else if (d.op == 31) {
    if (f == 0)
      line("ubfx {}, {}, #{}, #{}", out, left(), d.shift,
           std::min(d.rd + 1, 32 - d.shift));
    else if (f == 4) {
      auto src = left();
      auto old = right();
      if (old != out)
        line("mov {}, {}", out, old);
      line("bfi {}, {}, #{}, #{}", out, src, d.shift, d.rd - d.shift + 1);
    } else
      line("{} {}, {}",
           d.shift == 2    ? "rev16"
           : d.shift == 3  ? "rev"
           : d.shift == 16 ? "sxtb"
           : d.shift == 20 ? "rbit"
                           : "sxth",
           out, right());
  } else if (d.op == 0 || d.op == 28) {
    if (f < 8) {
      auto op = (f & 3) == 0               ? "lsl"
                : (f & 3) == 3             ? "asr"
                : (f < 4 ? d.rs : d.shift) ? "ror"
                                           : "lsr";
      line("{} {}, {}, {}", op, out, right(),
           f < 4 ? "#" + std::to_string(d.shift) : left());
    } else if (f == 10 || f == 11) {
      auto old = read(dest, "w10");
      line("cmp {}, wzr\ncsel {}, {}, {}, {}", right(), out, left(), old,
           f == 10 ? "eq" : "ne");
    } else if (f >= 16 && f <= 19) {
      auto slot = (f & 2) ? offsetof(State, lo) : offsetof(State, hi);
      if (f & 1) {
        line("str {}, [x19,#{}]", left(), slot);
        return true;
      }
      line("ldr {}, [x19,#{}]", out, slot);
    } else if (f == 22 || f == 23) {
      auto src = left();
      if (f == 23) {
        line("mvn w8, {}", src);
        src = "w8";
      }
      line("clz {}, {}", out, src);
    } else if (f == 26 || f == 27) {
      auto a = left(), b = right();
      line("{} w10, {}, {}\nmsub w11, w10, {}, {}", f == 26 ? "sdiv" : "udiv",
           a, b, b, a);
      line("cmp {}, wzr\nb.ne 1f", b);
      if (f == 26)
        line("asr w10, {}, #31\norr w10, w10, #1\nneg w10, w10", a);
      else
        line("lsr w10, {}, #16\ncmp w10, #0\nmov w10,#65535\ncsinv "
             "w10,w10,wzr,eq",
             a);
      line("1:");
      if (f == 26)
        line("mov w17,#1\ncmn {}, w17\nccmp w10, #0, #0, eq\nb.pl 2f\nmov "
             "w17,#0x80000000\ncmp w10,w17\ncsinv w11,w11,wzr,ne\n2:",
             b);
      line("stp w11,w10,[x19,#{}]", offsetof(State, hi));
      return true;
    } else if (f == 24 || f == 25 || f == 28 || f == 29 || f == 46 || f == 47) {
      line("{} x10, {}, {}", f & 1 ? "umull" : "smull", left(), right());
      if (f >= 28) {
        line("ldp w8,w9,[x19,#{}]\norr x9,x9,x8,lsl #32\n{} x10,x9,x10",
             offsetof(State, hi), f >= 46 ? "sub" : "add");
      }
      line("lsr x11,x10,#32\nstp w11,w10,[x19,#{}]", offsetof(State, hi));
      return true;
    } else if (f >= 32 && f <= 39) {
      static const char *ops[] = {"add", "add", "sub", "sub",
                                  "and", "orr", "eor", "orr"};
      line("{} {}, {}, {}", ops[f - 32], out, left(), right());
      if (f == 39)
        line("mvn {}, {}", out, out);
    } else if (f >= 42 && f <= 45) {
      auto a = left(), b = right();
      line("cmp {}, {}", a, b);
      if (f < 44)
        line("cset {}, {}", out, f == 42 ? "lt" : "lo");
      else
        line("csel {}, {}, {}, {}", out, a, b, f == 44 ? "gt" : "lt");
    } else
      return false;
  } else
    return false;
  write(dest, out);
  return true;
}
} // namespace psprecomp::arm64
