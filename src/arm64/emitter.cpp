#include "emitter.hpp"
#include "arm64/backend.hpp"
namespace psprecomp::arm64 {
void Emitter::boundary(bool enter) {
  if (enter) {
    line(".text\n.p2align 2\n.globl "
         "_psprism_guest_run\n_psprism_guest_run:\nsub sp,sp,#112");
    for (int n = 19; n < 31; n += 2)
      line("stp x{},x{},[sp,#{}]", n, n + 1, (n - 19) * 8);
    line("mov x19,x0\nmov w13,w1\nmov w12,w2\nldr x20,[x19,#{}]\nldr "
         "w16,[x19,#{}]",
         offsetof(State, memory), offsetof(State, pc));
  } else
    line("Lexit:\nstrb w8,[x19,#{}]\nstr w16,[x19,#{}]",
         offsetof(State, stop_reason), offsetof(State, pc));
  cache(enter);
  if (!enter) {
    for (int n = 19; n < 31; n += 2)
      line("ldp x{},x{},[sp,#{}]", n, n + 1, (n - 19) * 8);
    line("add sp,sp,#112\nret");
  }
}
void Emitter::cache(bool enter) {
  for (U n : {2, 4, 6, 8, 16, 18, 28})
    line("{} {},{},[x19,#{}]", enter ? "ldp" : "stp", reg(n), reg(n + 1),
         n * 4);
  line("{} w24,[x19,#124]", enter ? "ldr" : "str");
}
void Emitter::services() {
  if (p.imports.empty())
    return;
  line("Lservice:\nstp w12,w13,[sp,#96]\nstr w16,[x19,#{}]\nstr xzr,[x19,#{}]",
       offsetof(State, pc), offsetof(State, reservation));
  cache(false);
  line("mov x0,x19\nret\nLresume:\nldp w12,w13,[sp,#96]");
  cache(true);
  line("ldrb w8,[x19,#{}]\nmov w16,w24\ncbz w8,Llookup\nb Lexit",
       offsetof(State, stop_reason));
}
void Emitter::lookup() {
  line("Llookup:\ncmp w16,w13\nb.eq Lreturned\ntst w16,#3\nb.ne Linvalid");
  for (auto r : p.ranges) {
    imm("w8", r.begin);
    line("sub w9,w16,w8");
    imm("w8", r.end - r.begin);
    // Each group of 32 guest words has a relative code base. The
    // individual entries are unsigned byte offsets within that group.
    line("cmp w9,w8\nb.hs 1f\nadrp x21,_guest_table{0}@PAGE\nadd "
         "x21,x21,_guest_table{0}@PAGEOFF\nlsr w8,w9,#7\n"
         "ldrsw x8,[x21,x8,lsl #2]\nadd x8,x21,x8\n"
         "adrp x21,_guest_offsets{0}@PAGE\nadd "
         "x21,x21,_guest_offsets{0}@PAGEOFF\n"
         "lsr w9,w9,#1\nldrh w9,[x21,x9]\nadd x9,x8,x9\nbr x9\n1:",
         r.begin);
  }
  line("Linvalid:\nstr w16,[x19,#{}]\nmov w8,#{}\nb Lexit\nLreturned:\nmov "
       "w8,#{}\nb Lexit\nLlimit:\nmov w8,#{}\nb Lexit",
       offsetof(State, fault_pc), int(StopReason::invalid_pc),
       int(StopReason::returned), int(StopReason::step_limit));
}
void Emitter::jump(U pc) {
  if (p.code.contains(pc))
    line("b Lpc{}", pc);
  else {
    imm("w16", pc);
    line("b Llookup");
  }
}
bool Emitter::branch(const Instruction &i) {
  auto d = i.d;
  auto slot = p.code.find(i.pc + 4);
  if (slot == p.code.end() ||
      slot->second.d.has_flag(instruction_delayed_branch))
    return false;
  bool indirect = d.has_flag(instruction_dynamic_target),
       conditional = !indirect && d.op != 2 && d.op != 3;
  if (indirect)
    line("mov w15,{}", read(d.rs));
  // Jump around the taken path before executing its slot. An ordinary
  // untaken branch falls into the slot's alternate entry. Likely skips it.
  std::string skip;
  if (conditional) {
    if (d.op == 17 || d.op == 18) {
      U cc = d.rt >> 2;
      line("ldr w14,[x19,#{}]", d.op == 18 ? offsetof(State, vfpu_ctrl) + 12
                                           : offsetof(State, fcr31));
      skip = std::format("{} w14,#{},", d.rt & 1 ? "tbz" : "tbnz",
                         d.op == 18 ? cc
                         : cc       ? 24 + cc
                                    : 23);
    } else {
      auto op = d.op & 15;
      auto inverse = op == 1   ? (d.rt & 1 ? "lt" : "ge")
                     : op == 4 ? "ne"
                     : op == 5 ? "eq"
                     : op == 6 ? "gt"
                               : "le";
      if ((op == 4 || op == 5) && !d.rt)
        skip = std::format("{} {},", op == 4 ? "cbnz" : "cbz", read(d.rs));
      else {
        line("cmp {},{}", read(d.rs),
             op == 4 || op == 5 ? read(d.rt, "w9") : "wzr");
        skip = std::format("b.{} ", inverse);
      }
    }
  }
  if (d.has_flag(instruction_call)) {
    imm("w17", i.pc + 8);
    write(indirect ? d.rd : 31, "w17");
  }
  if (conditional)
    line("{}Lskip{}", skip, i.pc);
  if (!operation(slot->second))
    return false;
  if (indirect)
    line("mov w16,w15\nb Llookup");
  else
    jump(i.target);
  if (conditional) {
    line("Lskip{}:", i.pc);
    if (d.has_flag(instruction_likely))
      jump(i.pc + 8);
  }
  return true;
}
namespace {
class MachOBackend final : public native::Backend {
public:
  native::Emission emit(const Program &p, std::ostream &o,
                        const std::filesystem::path &) const override;
  std::string label(U pc) const override { return std::format("Lpc{}", pc); }
};

native::Emission MachOBackend::emit(const Program &p, std::ostream &o,
                                     const std::filesystem::path &) const {
  Emitter e{p, o};
  e.boundary(true);
  e.lookup();
  e.boundary(false);
  e.services();
  e.regions();
  e.prefixes();
  native::Emission result;
  auto &errors = result.unsupported;
  for (auto &[pc, i] : p.code) {
    e.line("{}:", label(pc));
    if (i.block) {
      e.line("subs w12,w12,#1\nb.hs 1f");
      e.imm("w16", pc);
      e.line("b Llimit\n1:");
    }
    if (auto it = p.imports.find(pc); it != p.imports.end()) {
      e.imm("w16", pc);
      e.line("bl Lservice\nbl _refract_{}\nb Lresume", it->second);
    } else if (i.d.has_flag(instruction_delayed_branch)) {
      if (!e.branch(i))
        ++errors["branch or delay slot"];
    } else if (!e.operation(i))
      ++errors[std::string(i.d.name)];
    if (!p.code.contains(pc + 4))
      e.jump(pc + 4);
  }
  e.math_helpers();
  for (auto r : p.ranges) {
    const auto guest_words = (r.end - r.begin) / 4;
    result.table_payload_bytes +=
        2 * guest_words + 4 * ((guest_words + 31) / 32);
    e.line(".p2align 2\n_guest_table{}:", r.begin);
    for (U pc = r.begin; pc < r.end; pc += 128)
      e.line(".long Lpc{}-_guest_table{}", pc, r.begin);
    e.line("_guest_offsets{}:", r.begin);
    for (U pc = r.begin; pc < r.end; pc += 4)
      e.line(".short Lpc{}-Lpc{}", pc, pc - ((pc - r.begin) % 128));
  }
  e.line(".const\n.p2align 2\n.globl _psprism_image\n_psprism_image:\n.long "
         "{},{},{},{},{}",
         p.base, p.entry, p.gp, p.data_offset, p.ram.size());
  e.line(".text\n.p2align 2\n.globl _psprism_start\n_psprism_start:");
  if (p.imports.empty())
    e.line("mov w0,#-1\nret");
  else
    e.line("movz w2,#{}\nmovk w2,#{},lsl #16\nb _refract_start",
           p.image_size & 65535, p.image_size >> 16);
  return result;
}
} // namespace

const native::Backend &macho_backend() {
  static const MachOBackend backend;
  return backend;
}
} // namespace psprecomp::arm64
