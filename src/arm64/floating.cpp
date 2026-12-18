#include "emitter.hpp"
namespace psprecomp::arm64 {
bool Emitter::floating(const DecodedInstruction &d) {
  if (d.op == 63)
    return true;
  if (d.op == 18) {
    U r = d.word & 255;
    U slot = r < 128 ? offsetof(State, vfpu) + 4 * vfpu_index(r, 1)
                     : offsetof(State, vfpu_ctrl) + 4 * (r & 15);
    if (d.rs == 3) {
      line("ldr w8,[x19,#{}]", slot);
      write(d.rt, "w8");
      return true;
    }
    if (d.rs != 7)
      return false;
    line("str {},[x19,#{}]", read(d.rt), slot);
    return true;
  }
  if (d.op != 17)
    return vector(d);
  auto fs = offsetof(State, fpr) + 4 * d.rd,
       fd = offsetof(State, fpr) + 4 * d.shift;
  if (d.rs == 0 || d.rs == 2) {
    if (!d.rs || d.rd == 31)
      line("ldr w8,[x19,#{}]", d.rs ? offsetof(State, fcr31) : fs);
    else
      imm("w8", d.rd ? 0 : 0x3351);
    write(d.rt, "w8");
    return true;
  }
  if (d.rs == 4 || d.rs == 6) {
    if (d.rs == 4 || d.rd == 31)
      line("str {},[x19,#{}]", read(d.rt),
           d.rs == 4 ? fs : offsetof(State, fcr31));
    return true;
  }
  line("ldr s0,[x19,#{}]", fs);
  auto f = d.function;
  if (d.rs == 20)
    line("scvtf s0,s0");
  else if (f < 4) {
    static const char *ops[] = {"fadd", "fsub", "fmul", "fdiv"};
    line("ldr s1,[x19,#{}]\n{} s0,s0,s1", offsetof(State, fpr) + 4 * d.rt,
         ops[f]);
  } else if (f == 4 || f == 5 || f == 7)
    line("{} s0,s0", f == 4 ? "fsqrt" : f == 5 ? "fabs" : "fneg");
  else if (f == 17) {
    U cc = d.rt >> 2;
    line("ldr w8,[x19,#{}]\n{} w8,#{},1f\nstr s0,[x19,#{}]\n1:",
         offsetof(State, fcr31), d.rt & 1 ? "tbz" : "tbnz", cc ? 24 + cc : 23,
         fd);
    return true;
  } else if ((f >= 12 && f <= 15) || f == 36) {
    if (f == 36) {
      line("ldr w8,[x19,#{}]\nand w8,w8,#3\ncbz w8,1f\ncmp w8,#1\nb.eq 2f\ncmp "
           "w8,#2\nb.eq 3f\nfcvtms s1,s0\nb 4f\n1: fcvtns s1,s0\nb 4f\n2: "
           "fcvtzs s1,s0\nb 4f\n3: fcvtps s1,s0\n4:",
           offsetof(State, fcr31));
    } else {
      static const char *ops[] = {"fcvtas", "fcvtzs", "fcvtps", "fcvtms"};
      line("{} s1,s0", ops[f - 12]);
    }
    // AArch64 saturates overflow. Allegrex returns the indefinite word.
    line("mov w8,#0x4f000000\nfmov s2,w8\nfcmp s0,s2\nb.mi 1f\nmov "
         "w8,#0x80000000\nfmov s1,w8\n1: fmov s0,s1");
  } else if (f >= 48) {
    U cc = (d.word >> 8) & 7;
    line("ldr s1,[x19,#{}]\nfcmp s0,s1\nmov w8,#0",
         offsetof(State, fpr) + 4 * d.rt);
    for (int bit : {1, 2, 4})
      if (f & bit)
        line("cset w9,{}\norr w8,w8,w9", bit == 1   ? "vs"
                                         : bit == 2 ? "eq"
                                                    : "mi");
    line("ldr w9,[x19,#{0}]\nbfi w9,w8,#{1},#1\nstr w9,[x19,#{0}]",
         offsetof(State, fcr31), cc ? 24 + cc : 23);
    return true;
  } else if (f != 6 && f != 32)
    return false;
  line("str s0,[x19,#{}]", fd);
  return true;
}
} // namespace psprecomp::arm64
