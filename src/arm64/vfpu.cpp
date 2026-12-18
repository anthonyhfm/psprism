#include "emitter.hpp"
namespace psprecomp::arm64 {
namespace {
constexpr auto ctrl = offsetof(State, vfpu_ctrl);
auto slot(U r, int lanes, int k = 0) {
  return offsetof(State, vfpu) + 4 * vfpu_index(r & 127, lanes, k);
}
} // namespace
void Emitter::math_helpers() {
  for (int i = 0; i < 6; ++i) {
    if (!trig[i])
      continue;
    line("Ltrig{}:", i);
    // libSystem scalar math follows the Apple ABI. Preserve all volatile
    // cached guest registers, budget, return PC and delay-slot inputs.
    line("sub sp,sp,#64\nstr x30,[sp,#48]\nstp w0,w1,[sp]\nstp "
         "w2,w3,[sp,#8]\nstp "
         "w4,w5,[sp,#16]\nstp w6,w7,[sp,#24]\nstp w12,w13,[sp,#32]\nstp "
         "w14,w15,[sp,#40]");
    static const char *names[] = {"sin", "cos", "exp2", "log2", "asin", "exp2"};
    if (i < 2) {
      imm("w8", 0x3fc90fdb);
      line("fmov s1,w8\nfmul s0,s0,s1");
    }
    if (i == 5) {
      imm("w8", std::bit_cast<U>(127.0f));
      line("fmov s1,w8\nfcmp s0,s1\nb.ge 1f\nfneg s0,s0");
    }
    line("bl _{}f", names[i]);
    if (i == 4) {
      imm("w8", std::bit_cast<U>(vfpu_constants[5]));
      line("fmov s1,w8\nfmul s0,s0,s1");
    }
    if (i == 5)
      line("b 2f\n1: fmov s0,wzr\n2:");
    line("ldp w0,w1,[sp]\nldp w2,w3,[sp,#8]\nldp w4,w5,[sp,#16]\nldp "
         "w6,w7,[sp,#24]\nldp w12,w13,[sp,#32]\nldp w14,w15,[sp,#40]\nldr "
         "x30,[sp,#48]\nadd sp,sp,#64\nret");
  }
}
// v2 contains the unmodified lanes, w8 the source prefix. The stack
// scratch area lets a dynamic swizzle select from the original values.
void Emitter::prefixes() {
  if (!p.prefix)
    return;
  line("Lprefix:\ncmp w8,#228\nb.eq 9f\nstr q2,[sp,#96]\nadd x17,sp,#96\nadr "
       "x11,Lconstants");
  for (int k = 0; k < 4; k++) {
    line("ubfx w9,w8,#{},#2\ntbz w8,#{},1f", 2 * k, 12 + k);
    line("ubfx w10,w8,#{},#1\norr w9,w9,w10,lsl #2\nldr w10,[x11,x9,lsl #2]\nb "
         "2f",
         8 + k);
    line("1: ldr w10,[x17,x9,lsl #2]\ntbz w8,#{},2f\nand w10,w10,#0x7fffffff",
         8 + k);
    line("2: tbz w8,#{},3f\neor w10,w10,#0x80000000\n3: mov v2.s[{}],w10",
         16 + k, k);
  }
  line("9: ret\nLconstants:\n.long "
       "0,0x3f800000,0x40000000,0x3f000000,0x40400000,0x3eaaaaab,0x3e800000,"
       "0x3e2aaaab");
  line("Lclamp:\ntbz w9,#0,9f\nfmov s3,w8\nfmov s4,#1.0\nfcmp s3,s4\nfcsel "
       "s3,s4,s3,gt\nfmov s4,#-1.0\ntbnz w9,#1,1f\nfmov s4,wzr\n1: fcmp "
       "s3,s4\nfcsel s3,s4,s3,mi\nfmov w8,s3\n9: ret");
}
bool Emitter::vector(const DecodedInstruction &d) {
  U w = d.word, vd = w & 127, vs = (w >> 8) & 127, vt = (w >> 16) & 127,
    type = (w >> 23) & 7;
  int n = vfpu_size(w);
  auto reset = [&] {
    if (p.prefix)
      line("mov w8,#228\nstr w8,[x19,#{}]\nstr w8,[x19,#{}]\nstr wzr,[x19,#{}]",
           ctrl, ctrl + 4, ctrl + 8);
  };
  auto load = [&](U r, int lanes, int v, bool prefix = true) {
    line("movi v2.4s,#0");
    for (int k = 0; k < lanes; k++)
      line("ldr w8,[x19,#{}]\nmov v2.s[{}],w8", slot(r, lanes, k), k);
    if (prefix && p.prefix)
      line("ldr w8,[x19,#{}]\nbl Lprefix", ctrl + 4 * v);
    line("mov v{}.16b,v2.16b", v);
  };
  auto store = [&](U r, int lanes, bool saturate = true) {
    if (p.prefix)
      line("ldr w11,[x19,#{}]", ctrl + 8);
    for (int k = 0; k < lanes; k++) {
      if (p.prefix)
        line("tbnz w11,#{},8f", 8 + k);
      line("mov w8,v0.s[{}]", k);
      if (p.prefix && saturate)
        line("ubfx w9,w11,#{},#2\nbl Lclamp", k * 2);
      line("str w8,[x19,#{}]", slot(r, lanes, k));
      if (p.prefix)
        line("8:");
    }
    reset();
    return true;
  };
  if (d.op == 55) {
    if (type <= 5) {
      U index = type >> 1;
      imm("w8", w & (index == 2 ? 4095 : 0xfffff));
      line("str w8,[x19,#{}]", ctrl + index * 4);
      return true;
    }
    float x = type == 6 ? float(std::int16_t(w)) : vfpu_half_to_float(w);
    imm("w8", std::bit_cast<U>(x));
    line("fmov s0,w8");
    return store(vt, 1);
  }
  auto row = [](U r, int j) { return (r & ~3u) | ((r + j) & 3); };
  if ((w & 0xffff0000) == 0xf3800000 || (w & 0xff808080) == 0xf2008080 ||
      (w & 0xffffff80) == 0xf3838080 || (w & 0xffffff80) == 0xf3868080 ||
      (w & 0xffffff80) == 0xf3878080) {
    const bool scale = (w & 0xff808080) == 0xf2008080;
    if (scale)
      load(vt, 1, 1);
    for (int j = 0; j < n; j++) {
      if (scale || !d.rt) {
        load(row(vs, j), n, 16 + j, false);
        if (scale)
          line("fmul v{0}.4s,v{0}.4s,v1.s[0]", 16 + j);
      } else if (d.rt == 7)
        line("fmov v{}.4s,#1.0", 16 + j);
      else {
        line("movi v{}.4s,#0", 16 + j);
        if (d.rt == 3)
          line("fmov s0,#1.0\nmov v{}.s[{}],v0.s[0]", 16 + j, j);
      }
    }
    for (int j = 0; j < n; j++)
      for (int k = 0; k < n; k++)
        line("mov w8,v{}.s[{}]\nstr w8,[x19,#{}]", 16 + j, k,
             slot(row(vd, j), n, k));
    reset();
    return true;
  }
  if (d.op == 60 && (d.rs <= 3 || (d.rs >= 12 && d.rs <= 15) ||
                     (w & 0xff808080) == 0xf1008000)) {
    bool matrix = d.rs <= 3;
    if (n < 2 || (!matrix && n != 4 && n != 3))
      return false;
    // Stage all rows before writing so overlapping sources remain intact.
    for (int j = 0; j < n; j++) {
      load(row(vs, j), n, 16 + j, false);
      load(matrix ? row(vt, j) : vt, n, 20 + j, false);
    }
    for (int j = 0; j < (matrix ? n : 1); j++) {
      line("movi v0.4s,#0");
      for (int col = 0; col < n; col++) {
        line("fmul v1.4s,v{}.4s,v{}.4s\nmovi v3.4s,#0", 16 + col, 20 + j);
        for (int k = 0; k < n; k++)
          line("dup s2,v1.s[{}]\nfadd s3,s3,s2", k);
        line("mov v0.s[{}],v3.s[0]", col);
      }
      if (!matrix)
        return store(vd, n, false);
      for (int k = 0; k < n; k++)
        line("mov w8,v0.s[{}]\nstr w8,[x19,#{}]", k, slot(row(vd, j), n, k));
    }
    reset();
    return true;
  }
  load(vs, n, 0);
  if (d.op == 52) {
    if (d.rs == 0) {
      switch (d.rt) {
      case 0:
        break;
      case 1:
        line("fabs v0.4s,v0.4s");
        break;
      case 2:
        line("fneg v0.4s,v0.4s");
        break;
      case 3:
        line("movi v0.4s,#0");
        if (p.prefix)
          line("ldr w9,[x19,#{}]", ctrl);
        for (int k = 0; k < n; k++) {
          imm("w8", (vd & (n >= 3 ? 3 : 1)) == U(k) ? 0x3f800000 : 0);
          if (p.prefix)
            line("tbz w9,#{},1f\neor w8,w8,#0x80000000\n1:", 16 + k);
          line("mov v0.s[{}],w8", k);
        }
        break;
      case 4:
      case 5:
        line("fmov v1.4s,#1.0\nfmin v0.4s,v0.4s,v1.4s");
        line("{}", d.rt == 4 ? "movi v1.4s,#0" : "fneg v1.4s,v1.4s");
        line("fmax v0.4s,v0.4s,v1.4s");
        break;
      case 6:
        line("movi v0.4s,#0");
        break;
      case 7:
        line("fmov v0.4s,#1.0");
        break;
      case 18:
      case 19:
      case 20:
      case 21:
      case 23:
      case 25:
      case 26: {
        U fn = d.rt == 23 ? 4 : d.rt == 25 ? 0 : d.rt == 26 ? 5 : d.rt - 18;
        trig[fn] = true;
        if (n == 1)
          line("bl Ltrig{}", fn);
        else {
          line("str q0,[sp,#-16]!");
          for (int k = 0; k < n; k++)
            line("ldr s0,[sp,#{0}]\nbl Ltrig{1}\nstr s0,[sp,#{0}]", k * 4, fn);
          line("ldr q0,[sp],#16");
        }
        if (d.rt == 25)
          line("fneg v0.4s,v0.4s");
        break;
      }
      case 16:
      case 17:
      case 22:
      case 24:
        if (d.rt == 17 || d.rt == 22)
          line("fsqrt v0.4s,v0.4s");
        if (d.rt != 22)
          line("fmov v1.4s,#{}.0\nfdiv v0.4s,v1.4s,v0.4s", d.rt == 24 ? -1 : 1);
        break;
      default:
        return false;
      }
    } else if (d.rs == 3 && d.rt < vfpu_constants.size()) {
      imm("w8", std::bit_cast<U>(vfpu_constants[d.rt]));
      line("dup v0.4s,w8");
    } else if (d.rs == 21) {
      load(vd, n, 1);
      line("ldr w8,[x19,#{}]", ctrl + 12);
      for (int k = 0; k < n; k++)
        line("{} w8,#{},1f\nmov v0.s[{}],v1.s[{}]\n1:",
             d.rt & 8 ? "tbnz" : "tbz", (d.rt & 7) == 6 ? k : d.rt & 7, k, k);
    } else if (d.rs == 1 && d.rt >= 24 && d.rt <= 27) {
      if (d.rt < 26) {
        line("ushll v0.8h,v0.8b,#0\nushll v0.4s,v0.4h,#0");
        if (d.rt == 24) {
          imm("w8", 0x01010101);
          line("dup v1.4s,w8\nmul v0.4s,v0.4s,v1.4s\nushr v0.4s,v0.4s,#1");
        } else
          line("shl v0.4s,v0.4s,#24");
        return store(vd, 4, false);
      }
      line("ushll v0.4s,v0.4h,#0\nshl v0.4s,v0.4s,#{}", d.rt == 26 ? 15 : 16);
      return store(vd, std::min(n, 2) * 2, false);
    } else if (d.rs == 1 && d.rt >= 30) {
      if (d.rt == 30)
        line("movi v1.4s,#0\nsmax v0.4s,v0.4s,v1.4s");
      line("shrn v0.4h,v0.4s,#{}", d.rt == 30 ? 15 : 16);
      return store(vd, (n + 1) / 2, false);
    } else if (d.rs == 2 && (d.rt == 6 || d.rt == 7)) {
      line("movi v1.4s,#0");
      for (int k = 0; k < n; k++)
        line("dup s2,v0.s[{}]\nfadd s1,s1,s2", k);
      if (d.rt == 7)
        line("fmov s2,#{}.0\nfdiv s1,s1,s2", n);
      line("fmov s0,s1");
      return store(vd, 1);
    } else if (d.rs == 2 && (d.rt == 1 || d.rt == 8 || d.rt == 9)) {
      for (int k = 0; k < n; k++) {
        int a = d.rt == 8 ? k & 2 : std::min(k, 3 - k);
        int b = d.rt == 8 ? a + 1 : 3 - a;
        bool maximum = d.rt == 8 ? !(k & 1) : d.rt == 1 ? k >= 2 : k < 2;
        line("dup s1,v0.s[{}]\ndup s2,v0.s[{}]\nfcmp s1,s2\nfcsel "
             "s1,s2,s1,{}\nmov v3.s[{}],v1.s[0]",
             a, b, maximum ? "mi" : "gt", k);
      }
      line("mov v0.16b,v3.16b");
    } else if (d.rs == 2 && (d.rt == 2 || d.rt == 3)) {
      for (int k = 0; k < n; k++) {
        int a = d.rt == 2 ? k & ~1 : k & 1;
        int b = a + (d.rt == 2 ? 1 : 2);
        line("dup s1,v0.s[{}]\ndup s2,v0.s[{}]\n{} s1,s1,s2\nmov "
             "v3.s[{}],v1.s[0]",
             a, b, k & (d.rt == 2 ? 1 : 2) ? "fsub" : "fadd", k);
      }
      line("mov v0.16b,v3.16b");
    } else if (d.rs == 2 && d.rt == 5 && n <= 2) {
      line("fmov v1.4s,#1.0\nfsub v2.4s,v1.4s,v0.4s\nzip1 "
           "v0.4s,v2.4s,v0.4s\nfmin v0.4s,v0.4s,v1.4s\nmovi v2.4s,#0\nfmax "
           "v0.4s,v0.4s,v2.4s");
      return store(vd, n * 2);
    } else if (d.rs == 2 && d.rt == 10) {
      line("fcmgt v1.4s,v0.4s,#0.0\nfcmlt v2.4s,v0.4s,#0.0\nsub "
           "v0.4s,v2.4s,v1.4s\nscvtf v0.4s,v0.4s");
    } else if (d.rs >= 16 && d.rs <= 20) {
      if (d.rs == 20)
        line("scvtf v0.4s,v0.4s");
      imm("w8", U(127 + (d.rs == 20 ? -int(d.rt) : int(d.rt))) << 23);
      line("dup v1.4s,w8\nfmul v0.4s,v0.4s,v1.4s");
      if (d.rs != 20) {
        static const char *ops[] = {"fcvtns", "fcvtzs", "fcvtps", "fcvtms"};
        line("{} v0.4s,v0.4s", ops[d.rs - 16]);
        return store(vd, n, false);
      }
    } else if (d.rs == 1 && (d.rt == 28 || d.rt == 29) && n == 4) {
      if (d.rt == 28)
        line("movi v1.4s,#0\nsmax v0.4s,v0.4s,v1.4s");
      line("ushr v0.4s,v0.4s,#{}\nxtn v0.4h,v0.4s\nxtn v0.8b,v0.8h",
           d.rt == 28 ? 23 : 24);
      return store(vd, 1, false);
    } else if (d.rs == 2 && d.rt == 25 && n == 4) {
      line("ushr v0.16b,v0.16b,#4\nushr v1.8h,v0.8h,#4\nmovi v2.8h,#15\nand "
           "v0.16b,v0.16b,v2.16b\norr v0.16b,v0.16b,v1.16b\nxtn v0.8b,v0.8h");
      return store(vd, 2, false);
    } else
      return false;
    return store(vd, n);
  }
  bool scale = d.op == 25 && type == 2;
  load(vt, scale ? 1 : n, 1);
  if (d.op == 60 && d.rs == 29) {
    trig[0] = trig[1] = true;
    U sine = (d.rt >> 2) & 3, cosine = d.rt & 3;
    line("str s0,[sp,#-16]!\nbl Ltrig0");
    if (d.rt & 16)
      line("fneg s0,s0");
    line("str s0,[sp,#4]\nldr s0,[sp]\nbl Ltrig1\nldr s1,[sp,#4]\nadd "
         "sp,sp,#16");
    if (sine == cosine)
      line("dup v2.4s,v1.s[0]");
    else
      line("movi v2.4s,#0\nmov v2.s[{}],v1.s[0]", sine);
    line("mov v2.s[{}],v0.s[0]\nmov v0.16b,v2.16b", cosine);
    return store(vd, n);
  }
  if (d.op == 60 && d.rs >= 20 && d.rs <= 23 && n == 4) {
    // Quaternion products retain the guest's exact add/subtract order.
    static constexpr int lanes[4][4] = {
        {0, 1, 2, 3}, {1, 0, 3, 2}, {2, 3, 0, 1}, {3, 2, 1, 0}};
    for (int k = 0; k < 4; k++) {
      for (int j = 0; j < 4; j++) {
        line("dup s2,v0.s[{}]\nfmul s2,s2,v1.s[{}]", 3 - j, lanes[k][j]);
        if (!j)
          line("fmov s3,s2");
        else
          line("{} s3,s3,s2", (k == 3 || (k == 0 && j == 1) ||
                               (k == 1 && j == 3) || (k == 2 && j == 2))
                                  ? "fsub"
                                  : "fadd");
      }
      line("mov v4.s[{}],v3.s[0]", k);
    }
    line("mov v0.16b,v4.16b");
    return store(vd, 4);
  }
  if ((w & 0xff808080) == 0x66808000) {
    for (int k = 0; k < 3; k++)
      line("dup s2,v0.s[{}]\nfmul s2,s2,v1.s[{}]\nmov v3.s[{}],v2.s[0]",
           (k + 1) % 3, (k + 2) % 3, k);
    line("mov v0.16b,v3.16b");
    return store(vd, 3);
  }
  if (d.op == 25 && type == 6) {
    line("rev64 v1.2s,v1.2s\nfmul v0.2s,v0.2s,v1.2s\ndup s1,v0.s[1]\nfsub "
         "s0,s0,s1");
    return store(vd, 1);
  }
  if ((w & 0xff808080) == 0x6e808000 || (w & 0xff808080) == 0x6f808080) {
    line("fcmgt v2.4s,v1.4s,v0.4s");
    if (type == 5)
      line("fcmgt v3.4s,v0.4s,v1.4s\nsub v0.4s,v2.4s,v3.4s");
    else
      line("neg v0.4s,v2.4s");
    line("scvtf v0.4s,v0.4s");
    return store(vd, n);
  }
  if (d.op == 24 && type == 2 && n == 1) {
    line("fmov w8,s0\nand w9,w8,#0x7fffffff\ncbz w9,1f\nmov "
         "w10,#0x7f800000\ncmp w9,w10\nb.hs 1f\nfmov w9,s1\nadd "
         "w9,w9,#127\nbfi w8,w9,#23,#8\nfmov s0,w8\n1:");
    return store(vd, 1);
  }
  if (d.op == 60 && d.rs >= 20 && d.rs <= 23 && n == 3) {
    for (int k = 0; k < 3; k++) {
      int a = (k + 1) % 3, b = (k + 2) % 3;
      line("dup s2,v0.s[{0}]\ndup s3,v0.s[{1}]\nfmul s2,s2,v1.s[{1}]\nfmul "
           "s3,s3,v1.s[{0}]\nfsub s2,s2,s3\nmov v4.s[{2}],v2.s[0]",
           a, b, k);
    }
    line("mov v0.16b,v4.16b");
    return store(vd, 3);
  }
  if (d.op == 27 && type == 0) {
    U cond = w & 15;
    static const char *ops[] = {"",   "eq", "mi", "ls", "",   "ne", "ge", "gt",
                                "eq", "vs", "",   "",   "ne", "vc", "",   ""};
    line("mov w10,#0");
    for (int k = 0; k < n; k++) {
      if (cond == 0 || cond == 4)
        imm("w8", cond == 4);
      else if (cond == 10 || cond == 11 || cond == 14 || cond == 15) {
        line("mov w8,v0.s[{}]\nand w8,w8,#0x7fffffff\nmov w9,#0x7f800000\ncmp "
             "w8,w9\ncset w8,{}",
             k,
             cond == 10   ? "eq"
             : cond == 11 ? "hs"
             : cond == 14 ? "ne"
                          : "lo");
      } else {
        line("dup s2,v0.s[{}]\ndup s3,v1.s[{}]\nfcmp s2,{}\ncset w8,{}", k, k,
             cond >= 8 ? "#0.0" : "s3", ops[cond]);
      }
      line("orr w10,w10,w8,lsl #{}", k);
    }
    U mask = (1u << n) - 1;
    line("cmp w10,#0\ncset w8,ne\ncmp w10,#{}\ncset w9,eq\norr w10,w10,w8,lsl "
         "#4\norr w10,w10,w9,lsl #5",
         mask);
    line("ldr w8,[x19,#{0}]\nmov w9,#{1}\nbic w8,w8,w9\norr w8,w8,w10\nstr "
         "w8,[x19,#{0}]",
         ctrl + 12, mask | 48);
    reset();
    return true;
  }
  if (d.op == 27 && (type == 2 || type == 3)) {
    line("fcmgt v2.4s,v{}.4s,v{}.4s\nbit v0.16b,v1.16b,v2.16b",
         type == 2 ? 0 : 1, type == 2 ? 1 : 0);
  } else if (d.op == 24 && type != 2)
    line("{} v0.4s,v0.4s,v1.4s", type == 0   ? "fadd"
                                 : type == 1 ? "fsub"
                                             : "fdiv");
  else if (d.op == 25 && (type <= 2 || type == 4)) {
    if (scale)
      line("dup v1.4s,v1.s[0]");
    if (type == 4)
      line("fmov s2,#1.0\nmov v0.s[{}],v2.s[0]", n - 1);
    line("fmul v0.4s,v0.4s,v1.4s");
    if (type == 1 || type == 4) {
      line("movi v1.4s,#0");
      for (int k = 0; k < n; k++)
        line("dup s2,v0.s[{}]\nfadd s1,s1,s2", k);
      line("fmov s0,s1");
      return store(vd, 1);
    }
  } else
    return false;
  return store(vd, n);
}
} // namespace psprecomp::arm64
