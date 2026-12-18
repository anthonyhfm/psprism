#include "emitter.hpp"
namespace psprecomp::arm64 {
bool Emitter::memory(const Instruction &i) {
  auto d = i.d;
  bool store = d.op & 8, fp = d.op == 49 || d.op == 57;
  bool linked = d.op == 48 || d.op == 56;
  bool partial = d.op == 53 || d.op == 61;
  bool vector = partial || d.op == 50 || d.op == 54 || d.op == 58 || d.op == 62;
  bool merge = d.op == 34 || d.op == 38 || d.op == 42 || d.op == 46;
  if (!vector && !linked && !fp && !merge && d.op != 32 && d.op != 33 &&
      d.op != 35 && d.op != 36 && d.op != 37 && d.op != 40 && d.op != 41 &&
      d.op != 43)
    return false;
  U width = linked || vector || fp || merge ? 4 : 1u << std::min(d.op & 3, 2u);
  offset("w9", read(d.rs), std::int16_t(vector ? d.word & ~3u : d.word));
  imm("w16", i.pc);
  if (merge)
    line("str w9,[sp,#96]\nand w9,w9,#0xfffffffc");
  line("bl L{}{}", store ? "store" : "load", width);
  if (linked) {
    if (store) {
      line("ldr x11,[x19,#{0}]\nstr xzr,[x19,#{0}]\ncmp x11,x10\nb.ne 1f",
           offsetof(State, reservation));
      line("str {},[x10]\n1: cset w8,eq", read(d.rt));
    } else {
      line("ldr w8,[x10]\nstr x10,[x19,#{}]", offsetof(State, reservation));
    }
    write(d.rt, "w8");
    return true;
  }
  if (store && p.linked)
    line("bl Linvalidate");
  if (vector) {
    int lanes = (d.op & 4) ? 4 : 1;
    U reg = d.rt | ((d.word & (lanes == 4 ? 1 : 3)) << 5);
    bool backwards = partial && !(d.word & 2);
    for (int k = 0; k < lanes; k++) {
      if (k) {
        if (partial)
          line("and w8,w9,#12\ncmp w8,#{}\nb.eq 7f", backwards ? 0 : 12);
        line("{} w9,w9,#4\nbl L{}4", backwards ? "sub" : "add",
             store ? "store" : "load");
        if (store && p.linked)
          line("bl Linvalidate");
      }
      auto slot = offsetof(State, vfpu) +
                  4 * vfpu_index(reg, lanes, backwards ? 3 - k : k);
      if (store)
        line("ldr w8,[x19,#{}]\nstr w8,[x10]", slot);
      else
        line("ldr w8,[x10]\nstr w8,[x19,#{}]", slot);
    }
    if (partial)
      line("7:");
    return true;
  }
  if (fp) {
    if (store)
      line("ldr s0,[x19,#{}]\nstr s0,[x10]", offsetof(State, fpr) + 4 * d.rt);
    else
      line("ldr s0,[x10]\nstr s0,[x19,#{}]", offsetof(State, fpr) + 4 * d.rt);
    return true;
  }
  if (merge) {
    // Little endian left operations count from the high byte.
    line("ldr w9,[sp,#96]");
    line("ldr w11,[x10]\nlsl w17,w9,#3");
    if (!(d.op & 4))
      line("eor w17,w17,#24");
    auto r = read(d.rt, "w16");
    line("mov w9,#-1");
    bool lsl = store == bool(d.op & 4);
    auto shift = lsl ? "lsl" : "lsr";
    line("{} w9,w9,w17\n{} w8,{},w17\nbic w11,{},w9\norr w8,w8,w11", shift,
         shift, store ? r : "w11", store ? "w11" : r);
    if (store)
      line("str w8,[x10]");
    else
      write(d.rt, "w8");
  } else if (store)
    line("{} {},[x10]",
         width == 1   ? "strb"
         : width == 2 ? "strh"
                      : "str",
         read(d.rt));
  else {
    line("{} w8,[x10]", width == 4   ? "ldr"
                        : width == 1 ? (d.op == 32 ? "ldrsb" : "ldrb")
                                     : (d.op == 33 ? "ldrsh" : "ldrh"));
    write(d.rt, "w8");
  }
  return true;
}
void Emitter::regions() {
  line("Linvalidate:\nldr x11,[x19,#{0}]\nand x8,x10,#0xfffffffffffffffc\ncmp "
       "x8,x11\nb.ne 1f\nstr xzr,[x19,#{0}]\n1: ret",
       offsetof(State, reservation));
  for (int width : {1, 2, 4}) {
    line("Lstore{}:\nand w8,w9,#0x1fffffff", width);
    // Most writes are above the last executable section. Skip all
    // individual comparisons for heap and stack addresses.
    if (p.ranges.size() > 1) {
      imm("w17", p.ranges.back().end);
      line("cmp w8,w17\nb.hs Lload{}", width);
    }
    for (auto range : p.ranges) {
      imm("w17", range.begin - width + 1);
      line("sub w11,w8,w17");
      imm("w17", range.end - range.begin + width - 1);
      line("cmp w11,w17\nb.lo Lcodewrite");
    }
    line("Lload{}:\nand w8,w9,#0x1fffffff", width);
    if (width > 1)
      line("tst w9,#{}\nb.ne Lfault", width - 1);
    auto region = [&](U base, size_t pointer, size_t size) {
      if (base)
        imm("w17", base);
      else
        line("ldr w17,[x19,#{}]", offsetof(State, memory_base));
      line("sub w11,w8,w17\nadd x17,x11,#{}\nldr x10,[x19,#{}]\ncmp "
           "x17,x10\nb.hi 1f",
           width, size);
      if (base)
        line("ldr x10,[x19,#{}]", pointer);
      else
        line("mov x10,x20");
      line("cbz x10,Lfault\nadd x10,x10,x11\nret\n1:");
    };
    region(0, 0, offsetof(State, memory_size));
    region(0x10000, offsetof(State, scratchpad),
           offsetof(State, scratchpad_size));
    region(0x04000000, offsetof(State, video_memory),
           offsetof(State, video_memory_size));
    region(0x08400000, offsetof(State, volatile_memory),
           offsetof(State, volatile_memory_size));
    line("b Lfault");
  }
  line("Lcodewrite:\nmov w8,#{}\nb Lmemory_stop", int(StopReason::code_write));
  line("Lfault:\nmov w8,#{}\nLmemory_stop:", int(StopReason::memory_fault));
  line("\nstr w9,[x19,#{}]\nstr w16,[x19,#{}]\nb Lexit",
       offsetof(State, fault_address), offsetof(State, fault_pc));
}
} // namespace psprecomp::arm64
