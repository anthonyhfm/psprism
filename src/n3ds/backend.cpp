#include "backend.hpp"
#include "allegrex/ir.hpp"
#include "emitter/internal.hpp"
#include "native/backend.hpp"
#include "vfpu.hpp"

#include <array>
#include <format>
#include <fstream>
#include <map>
#include <ostream>
#include <set>
#include <sstream>
#include <string_view>
#include <vector>

namespace psprecomp::n3ds {
namespace {
using allegrex::U;

std::string pc_label(U pc) { return std::format(".Lpc{}", pc); }

// The entry bridge owns these registers for an entire native run.
std::string_view fixed_register(U guest) {
  switch (guest) {
  case 29:
    return "r4"; // sp
  case 31:
    return "r5"; // ra
  case 4:
    return "r6"; // a0
  default:
    return {};
  }
}

struct IntegerOperation {
  std::string_view mnemonic;
  U destination;
  U left, right;
  bool shift;
};

struct NextUses {
  U reads = 0;
  U writes = 0;

  bool read(U guest) const { return reads & (U{1} << guest); }
  bool overwritten(U guest) const { return writes & (U{1} << guest); }

  void before(const IntegerOperation &i) {
    if (!i.destination)
      return;
    const U dest = U{1} << i.destination;
    const U inputs = (U{1} << i.left) | (U{1} << i.right);
    reads = (reads & ~dest) | inputs;
    writes = (writes | dest) & ~inputs;
  }
};

std::optional<IntegerOperation> integer_operation(const DecodedInstruction &d) {
  if (!d.valid())
    return {};
  std::string_view op;
  U dest = d.rd;
  if (d.op == 0) {
    switch (d.function) {
    case 0x00:
      op = "lsl";
      break;
    case 0x02:
      op = d.rs ? "ror" : "lsr";
      break;
    case 0x03:
      op = "asr";
      break;
    case 0x04:
      op = "lsl";
      break;
    case 0x06:
      op = d.shift ? "ror" : "lsr";
      break;
    case 0x07:
      op = "asr";
      break;
    case 0x20:
    case 0x21:
      op = "add";
      break;
    case 0x22:
    case 0x23:
      op = "sub";
      break;
    case 0x24:
      op = "and";
      break;
    case 0x25:
      op = "orr";
      break;
    case 0x26:
      op = "eor";
      break;
    case 0x27:
      op = "nor";
      break;
    case 0x2a:
      op = "slt";
      break;
    case 0x2b:
      op = "sltu";
      break;
    default:
      return {};
    }
  } else {
    dest = d.rt;
    switch (d.op) {
    case 8:
    case 9:
      op = "add";
      break;
    case 10:
      op = "slt";
      break;
    case 11:
      op = "sltu";
      break;
    case 12:
      op = "and";
      break;
    case 13:
      op = "orr";
      break;
    case 14:
      op = "eor";
      break;
    case 15:
      op = "lui";
      break;
    default:
      return {};
    }
  }
  const bool shift = d.op == 0 && d.function <= 3;
  return IntegerOperation{op, dest, shift || op == "lui" ? 0U : d.rs,
                          d.op == 0 ? d.rt : 0U, shift};
}

struct LocalRegisters {
  // Only transient values can use these registers between direct edges.
  static constexpr std::array<std::string_view, 3> names{"r7", "r8", "r10"};
  std::array<U, names.size()> slots{};

  std::string_view find(U guest) const {
    for (std::size_t n = 0; guest && n < slots.size(); ++n)
      if (slots[n] == guest)
        return names[n];
    return {};
  }

  std::string_view assign(U guest, bool reuse) {
    for (std::size_t n = 0; n < slots.size(); ++n)
      if (slots[n] == guest) {
        if (!reuse)
          slots[n] = 0;
        return reuse ? names[n] : std::string_view{};
      }
    if (reuse)
      for (std::size_t n = 0; n < slots.size(); ++n)
        if (!slots[n]) {
          slots[n] = guest;
          return names[n];
        }
    return {};
  }

  void release(const NextUses &uses, std::ostream &out) {
    for (std::size_t n = 0; n < slots.size(); ++n) {
      const auto guest = slots[n];
      if (!guest || uses.read(guest))
        continue;
      if (!uses.overwritten(guest))
        out << "str " << names[n] << ",[r0,#" << guest * 4 << "]\n";
      slots[n] = 0;
    }
  }

  void reload(std::ostream &out) const {
    for (std::size_t n = 0; n < slots.size(); ++n)
      if (slots[n])
        out << "ldr " << names[n] << ",[r0,#" << slots[n] * 4 << "]\n";
  }

  bool active() const { return slots[0] || slots[1] || slots[2]; }
};

std::string_view read(std::ostream &out, std::string_view scratch, U guest,
                      const LocalRegisters &locals = {}) {
  if (const auto fixed = fixed_register(guest); !fixed.empty())
    return fixed;
  if (const auto local = locals.find(guest); !local.empty())
    return local;
  if (guest)
    out << "ldr " << scratch << ",[r0,#" << guest * 4 << "]\n";
  else
    out << "mov " << scratch << ",#0\n";
  return scratch;
}

void write(std::ostream &out, U guest, std::string_view input) {
  if (!guest)
    return;
  if (const auto fixed = fixed_register(guest); !fixed.empty()) {
    if (input != fixed)
      out << "mov " << fixed << ',' << input << "\n";
  } else {
    out << "str " << input << ",[r0,#" << guest * 4 << "]\n";
  }
}

void lower_integer(const DecodedInstruction &d, const IntegerOperation &i,
                   LocalRegisters &locals, const NextUses &uses,
                   std::ostream &out) {
  const auto fixed = fixed_register(i.destination);
  if (!i.destination || (fixed.empty() && uses.overwritten(i.destination)))
    return;
  const bool copy = !d.op && !i.shift &&
                    (i.mnemonic == "orr" || i.mnemonic == "add") &&
                    (!i.left || !i.right);
  const auto left = i.mnemonic == "lui" || copy
                        ? std::string_view{}
                        : read(out, "r1", i.shift ? i.right : i.left, locals);
  const auto right =
      !d.op && !i.shift
          ? read(out, "ip", copy && i.left ? i.left : i.right, locals)
          : std::string_view{"ip"};
  const auto local =
      fixed.empty() ? locals.assign(i.destination, uses.read(i.destination))
                    : std::string_view{};
  auto destination = fixed;
  if (destination.empty())
    destination = local.empty() ? std::string_view{"r1"} : local;
  auto op = i.mnemonic;
  if (copy) {
    if (destination != right)
      out << "mov " << destination << ',' << right << "\n";
  } else if (i.shift) {
    if (d.shift)
      out << op << ' ' << destination << ',' << left << ",#" << d.shift << "\n";
    else if (destination != left)
      out << "mov " << destination << ',' << left << "\n";
  } else if (!d.op && d.function <= 7) {
    // ARM register shifts use eight bits of the shift count, Allegrex five.
    out << "and r1," << left << ",#31\n"
        << op << ' ' << destination << ',' << right << ",r1\n";
  } else if (op == "lui") {
    const auto value = d.word & 0xffff;
    out << "mov " << destination << ",#" << (value & 255) * 65536 << "\n";
    if (value >> 8)
      out << "orr " << destination << ',' << destination << ",#"
          << (value >> 8) * 16777216U << "\n";
  } else {
    std::string operand{right};
    if (d.op) {
      auto value = d.word & 0xffff;
      if ((d.op == 8 || d.op == 9) && value >= 0x8000) {
        value = 0x10000 - value;
        op = "sub";
      }
      // SLTIU sign-extends the immediate before the unsigned comparison.
      if ((d.op == 10 || d.op == 11) && value >= 0x8000) {
        value ^= 0xffff;
        out << "mvn ip,#" << (value & 255) << "\n";
        if (value >> 8)
          out << "bic ip,ip,#" << (value & 0xff00) << "\n";
      } else if (value < 256 || !(value & 255)) {
        operand = std::format("#{}", value);
      } else {
        out << "mov ip,#" << (value & 255) << "\norr ip,ip,#"
            << (value & 0xff00) << "\n";
      }
    }
    if (op == "slt" || op == "sltu")
      out << "cmp " << left << ',' << operand << "\nmov " << destination
          << ",#0\nmov" << (op == "slt" ? "lt" : "lo") << ' ' << destination
          << ",#1\n";
    else if (op == "nor")
      out << "orr " << destination << ',' << left << ',' << right << "\nmvn "
          << destination << ',' << destination << "\n";
    else
      out << op << ' ' << destination << ',' << left << ',' << operand << "\n";
  }
  if (local.empty())
    write(out, i.destination, destination);
}

bool lower_integer(const DecodedInstruction &d, std::ostream &out) {
  if (const auto operation = integer_operation(d)) {
    LocalRegisters locals;
    lower_integer(d, *operation, locals, {}, out);
    return true;
  }
  return false;
}

// These operations end a register-allocation run. r7 may still hold the
// target of a JR/JALR while executing its delay slot.
bool lower_special(const DecodedInstruction &d, std::ostream &out) {
  if (!d.valid())
    return false;
  if (d.op == 0x1f && d.function == 0) {
    const auto source = read(out, "r1", d.rs);
    const auto width = std::min(32U - d.shift, d.rd + 1U);
    out << "lsl r1," << source << ",#" << (32 - width - d.shift) << "\n";
    if (width < 32)
      out << "lsr r1,r1,#" << 32 - width << "\n";
    write(out, d.rt, "r1");
    return true;
  }
  if (d.op)
    return false;
  switch (d.function) {
  case 0x0a:
  case 0x0b: {
    const auto value = read(out, "r1", d.rs);
    const auto test = read(out, "ip", d.rt);
    const auto condition = d.function == 0x0a ? "eq" : "ne";
    out << "cmp " << test << ",#0\n";
    if (const auto fixed = fixed_register(d.rd); !fixed.empty())
      out << "mov" << condition << ' ' << fixed << ',' << value << "\n";
    else if (d.rd)
      out << "str" << condition << ' ' << value << ",[r0,#" << d.rd * 4
          << "]\n";
    return true;
  }
  case 0x10:
  case 0x12:
    out << "ldr r1,[r0,#" << (d.function == 0x10 ? 128 : 132) << "]\n";
    write(out, d.rd, "r1");
    return true;
  case 0x11:
  case 0x13: {
    const auto value = read(out, "r1", d.rs);
    out << "str " << value << ",[r0,#" << (d.function == 0x11 ? 128 : 132)
        << "]\n";
    return true;
  }
  case 0x18:
  case 0x19:
  case 0x1c:
  case 0x1d: {
    const auto lhs = read(out, "r1", d.rs);
    const auto rhs = read(out, "ip", d.rt);
    const bool accumulate = d.function >= 0x1c;
    if (accumulate)
      out << "ldr r8,[r0,#132]\nldr r10,[r0,#128]\n";
    out << (d.function & 1 ? 'u' : 's') << (accumulate ? "mlal" : "mull")
        << " r8,r10," << lhs << ',' << rhs
        << "\n"
           "str r8,[r0,#132]\nstr r10,[r0,#128]\n";
    return true;
  }
  default:
    return false;
  }
}

void return_pc(std::ostream &out, U pc) {
  // r0 always points at State. The entry bridge moves the result to r0.
  out << "ldr r1,[pc]\nb .Lexit\n.word " << pc << "\n";
}

U fpu_mask(U cc) { return U{1} << (cc ? 24 + cc : 23); }

bool lower_float(const DecodedInstruction &d, std::ostream &out) {
  if (!d.valid())
    return false;
  if (d.op == 0x12 && (d.rs == 3 || d.rs == 7)) {
    const auto index = d.word & 255;
    const auto location =
        index >= 128 ? 780 + 4 * (index & 15) : 268 + 4 * vfpu_index(index, 1);
    if (d.rs == 7) {
      const auto source = read(out, "r1", d.rt);
      out << "str " << source << ",[r0,#" << location << "]\n";
    } else if (d.rt) {
      out << "ldr r1,[r0,#" << location << "]\n";
      write(out, d.rt, "r1");
    }
    return true;
  }
  if (d.op != 0x11)
    return false;
  const auto fs = 136 + d.rd * 4;
  const auto ft = 136 + d.rt * 4;
  const auto fd = 136 + d.shift * 4;
  switch (d.rs) {
  case 0:
    if (d.rt) {
      out << "ldr r1,[r0,#" << fs << "]\n";
      write(out, d.rt, "r1");
    }
    return true;
  case 4: {
    const auto source = read(out, "r1", d.rt);
    out << "str " << source << ",[r0,#" << fs << "]\n";
    return true;
  }
  case 0x14:
    out << "vldr s0,[r0,#" << fs << "]\nvcvt.f32.s32 s0,s0\n";
    break;
  case 0x10:
    if (d.function <= 3) {
      static constexpr const char *names[] = {"vadd", "vsub", "vmul", "vdiv"};
      out << "vldr s0,[r0,#" << fs << "]\nvldr s1,[r0,#" << ft << "]\n"
          << names[d.function] << ".f32 s0,s0,s1\n";
    } else if (d.function <= 7) {
      static constexpr const char *names[] = {"vsqrt", "vabs", "vmov", "vneg"};
      out << "vldr s0,[r0,#" << fs << "]\n"
          << names[d.function - 4] << ".f32 s0,s0\n";
    } else if (d.function == 0x0d) {
      // TRUNC.W.S returns the indefinite integer for overflow and NaN.
      // The exponent test includes -2^31, whose result is the same word.
      out << "ldr r1,[r0,#" << fs
          << "]\nvmov s0,r1\n"
             "mov ip,r1,lsl #1\ncmp ip,#0x9e000000\n"
             "vcvtlo.s32.f32 s0,s0\nvmovlo r1,s0\nmovhs r1,#0x80000000\n"
             "str r1,[r0,#"
          << fd << "]\n";
      return true;
    } else if (d.function >= 0x30) {
      // VCMP sets C on unordered. MI and LS are ordered LT and LE,
      // whereas LT and LE also include the unordered case.
      static constexpr const char *conditions[] = {"",   "vs", "eq", "eq",
                                                   "mi", "lt", "ls", "le"};
      const auto mask = fpu_mask((d.word >> 8) & 7);
      const auto condition = d.function & 7;
      out << "vldr s0,[r0,#" << fs << "]\nvldr s1,[r0,#" << ft
          << "]\nvcmp.f32 s0,s1\nvmrs APSR_nzcv,fpscr\n"
             "ldr ip,[r0,#264]\nbic ip,ip,#"
          << mask << "\n";
      if (condition)
        out << "orr" << conditions[condition] << " ip,ip,#" << mask << "\n";
      if (condition == 3)
        out << "orrvs ip,ip,#" << mask << "\n";
      out << "str ip,[r0,#264]\n";
      return true;
    } else {
      return false;
    }
    break;
  default:
    return false;
  }
  out << "vstr s0,[r0,#" << fd << "]\n";
  return true;
}

bool lower_memory(const allegrex::Instruction &i, U fault_pc, std::ostream &out,
                  std::map<U, bool> &scratch) {
  const auto &d = i.d;
  std::string_view mnemonic;
  unsigned width;
  switch (d.op) {
  case 0x20:
    mnemonic = "ldrsb";
    width = 1;
    break;
  case 0x21:
    mnemonic = "ldrsh";
    width = 2;
    break;
  case 0x23:
  case 0x31:
  case 0x32:
  case 0x36:
    mnemonic = "ldr";
    width = 4;
    break;
  case 0x24:
    mnemonic = "ldrb";
    width = 1;
    break;
  case 0x25:
    mnemonic = "ldrh";
    width = 2;
    break;
  case 0x28:
    mnemonic = "strb";
    width = 1;
    break;
  case 0x29:
    mnemonic = "strh";
    width = 2;
    break;
  case 0x2b:
  case 0x39:
  case 0x3a:
  case 0x3e:
    mnemonic = "str";
    width = 4;
    break;
  default:
    return false;
  }
  const bool store = mnemonic.front() == 's';
  const bool quad = d.op == 0x36 || d.op == 0x3e;
  const bool vector = quad || d.op == 0x32 || d.op == 0x3a;
  const int offset = static_cast<std::int16_t>(vector ? d.word & ~3U : d.word);
  const unsigned displacement = offset < 0 ? -offset : offset;
  const auto operation = offset < 0 ? "sub" : "add";
  auto address = read(out, "r1", d.rs);
  for (unsigned part : {displacement & 255, displacement & 0xff00}) {
    if (part) {
      out << operation << " r1," << address << ",#" << part << "\n";
      address = "r1";
    }
  }

  // PSP cached and uncached mirrors refer to the same physical word. Fold
  // their high bits after the wrapping displacement calculation. The C++
  // path still sees the original address if validation fails.
  if (store && d.rs != 29) {
    out << "bic r1," << address << ",#0xe0000000\n";
    address = "r1";
  }
  // (RAM_END - address - width) / 4 must be below the permitted word
  // count. A rotate folds the alignment check into the range test for
  // words. Code writes and active reservations take the slow path.
  out << "rsb ip," << address << ",#0x0a000000\nsub ip,ip,#" << width << "\n";
  if (width == 2)
    out << "tst ip,#1\nbne .Lslow" << fault_pc << "\n";
  out << "cmp " << (store ? "r11" : "r2") << ",ip,"
      << (width == 4 ? "ror" : "lsr") << " #2\nbls .Lslow" << fault_pc << "\n";
  if (width == 4 && !quad && address == "r1" && d.rs != 29) {
    // On a scratchpad hit the out-of-line path resumes with r1 adjusted to
    // the same bias as RAM. This also preserves a pending JR target in r7.
    scratch.emplace(fault_pc, store);
    out << ".Laccess" << fault_pc << ":\n";
  }
  if (vector) {
    // Validate the entire transfer before changing any register or memory.
    // ip is the number of bytes from the end of the first word to RAM_END.
    if (quad)
      out << "cmp ip,#12\nblo .Lslow" << fault_pc << "\n";
    const auto reg = d.rt | ((d.word & (quad ? 1U : 3U)) << 5);
    const int size = quad ? 4 : 1;
    out << "add r1,r9," << address << "\n";
    for (int lane = 0; lane < size; ++lane) {
      const auto slot = 268 + 4 * vfpu_index(reg, size, lane);
      if (store)
        out << "ldr ip,[r0,#" << slot << "]\nstr ip,[r1,#" << lane * 4 << "]\n";
      else
        out << "ldr ip,[r1,#" << lane * 4 << "]\nstr ip,[r0,#" << slot << "]\n";
    }
    return true;
  }
  if (store) {
    std::string_view value = "ip";
    if (d.op == 0x39)
      out << "ldr ip,[r0,#" << 136 + 4 * d.rt << "]\n";
    else
      value = read(out, "ip", d.rt);
    out << mnemonic << " " << value << ",[r9," << address << "]\n";
  } else if (d.op == 0x31 || d.rt) {
    out << mnemonic << " r1,[r9," << address << "]\n";
    if (d.op == 0x31)
      out << "str r1,[r0,#" << 136 + 4 * d.rt << "]\n";
    else
      write(out, d.rt, "r1");
  }
  return true;
}

bool lower_branch(const allegrex::Program &program,
                  const allegrex::Instruction &branch, std::ostream &out,
                  std::set<U> &slow, std::map<U, bool> &scratch) {
  const auto &d = branch.d;
  const auto pc = branch.pc;
  const auto slot = program.code.find(pc + 4);
  const bool indirect = d.op == 0 && (d.function == 8 || d.function == 9);
  if (!d.has_flag(instruction_delayed_branch) || slot == program.code.end() ||
      program.imports.contains(pc + 4) ||
      (!indirect && !program.code.contains(branch.target)))
    return false;
  const bool unconditional = indirect || d.op == 2 || d.op == 3;
  const auto base_op = d.op & 15;
  const bool likely = d.has_flag(instruction_likely);
  const auto untaken = pc + (likely ? 8 : 4);
  std::string_view inverse;
  if (!unconditional) {
    if (!program.code.contains(untaken))
      return false;
    switch (d.op) {
    case 1:
      if (d.has_flag(instruction_call))
        return false;
      inverse = d.rt & 1 ? "lt" : "ge";
      break;
    case 4:
    case 20:
      inverse = "ne";
      break;
    case 5:
    case 21:
      inverse = "eq";
      break;
    case 6:
    case 22:
      inverse = "gt";
      break;
    case 7:
    case 23:
      inverse = "le";
      break;
    case 0x11:
    case 0x12:
      if (d.rs != 8)
        return false;
      inverse = d.rt & 1 ? "eq" : "ne";
      break;
    default:
      return false;
    }
  }

  const auto link = d.op == 3 ? 31U : indirect && d.function == 9 ? d.rd : 0U;
  std::ostringstream delay;
  if (!lower_integer(slot->second.d, delay) &&
      !lower_special(slot->second.d, delay) &&
      !lower_float(slot->second.d, delay)) {
    // When the slot faults, retry the branch through its generated step.
    // Avoid changing a JALR source before that retry.
    if ((link && indirect && d.rs == link) ||
        !lower_memory(slot->second, pc, delay, scratch))
      return false;
    slow.insert(pc);
  }
  out << "subs r3,r3,#1\nblo 8f\n";
  if (indirect) {
    const auto target = read(out, "r7", d.rs);
    if (target != "r7")
      out << "mov r7," << target << "\n";
  } else if (!unconditional) {
    if (d.op == 0x11) {
      out << "ldr ip,[r0,#264]\ntst ip,#" << fpu_mask((d.rt >> 2) & 7) << "\n";
    } else if (d.op == 0x12) {
      out << "ldr ip,[r0,#792]\ntst ip,#" << (1U << ((d.rt >> 2) & 7)) << "\n";
    } else {
      const auto lhs = read(out, "r1", d.rs);
      if ((base_op == 4 || base_op == 5) && d.rt) {
        const auto rhs = read(out, "ip", d.rt);
        out << "cmp " << lhs << ',' << rhs << "\n";
      } else {
        out << "cmp " << lhs << ",#0\n";
      }
    }
    out << "b" << inverse << ' ' << pc_label(untaken) << "\n";
  }
  if (link) {
    out << "ldr r1,9f\n";
    write(out, link, "r1");
  }
  out << delay.str() << "b "
      << (indirect ? ".Lindirect" : pc_label(branch.target))
      << "\n8:\nmov r3,#0\n";
  return_pc(out, pc | 0x40000000U);
  if (link)
    out << "9: .word " << pc + 8 << "\n";
  return true;
}

std::string step_name(U pc) { return std::format("psprism_arm11_step_{}", pc); }

unsigned store_size(U op) {
  switch (op) {
  case 0x28:
    return 1;
  case 0x29:
    return 2;
  case 0x2a:
  case 0x2b:
  case 0x2e:
  case 0x39:
  case 0x3a:
    return 4;
  case 0x3d:
  case 0x3e:
    return 16;
  default:
    return 0;
  }
}

void emit_step(std::ostream &out, const allegrex::Instruction &i, U base) {
  out << "case " << i.pc << "U: { ";
  const auto &d = i.d;
  const auto source =
      detail::emit_instruction(i.pc - base, d.word, false, base, true);
  if (!d.valid() ||
      source.find("StopReason::invalid_pc") != std::string::npos) {
    out << "state.stop_reason = StopReason::unsupported_instruction; "
           "state.fault_pc = state.fault_address = "
        << i.pc << "U; state.fault_instruction = " << d.word << "U;";
  } else if (d.op == 0x30 || d.op == 0x38) {
    const auto offset = static_cast<std::int16_t>(d.word);
    out << "const auto address = state.gpr[" << d.rs << "] + "
        << static_cast<U>(offset) << "U; ";
    if (d.rt)
      out << "const auto value = ";
    if (d.op == 0x30)
      out << "arm11::load_linked(state, address); ";
    else
      out << "arm11::store_conditional(state, current_pc, address, state.gpr["
          << d.rt << "]); ";
    if (d.rt)
      out << "if (state.stop_reason == StopReason::running) state.gpr[" << d.rt
          << "] = value;";
  } else if (const auto bytes = store_size(d.op)) {
    const auto offset =
        static_cast<std::int16_t>(d.op >= 0x3a ? d.word & ~3U : d.word);
    out << "auto address = state.gpr[" << d.rs << "] + "
        << static_cast<U>(offset) << "U; ";
    if (d.op == 0x2a || d.op == 0x2e)
      out << "address &= ~3U; ";
    if (d.op == 0x3d)
      out << "const auto aligned = address & ~15U; ";
    out << "if (!arm11::prepare_store(state, current_pc, ";
    if (d.op == 0x3d && !(d.word & 2U))
      out << "aligned, address - aligned + 4";
    else if (d.op == 0x3d)
      out << "address, aligned + 16 - address";
    else
      out << "address, " << bytes;
    out << ")) break; " << source;
  } else {
    out << source;
  }
  out << " break; }\n";
}

// Group the cases into page-sized functions. Several pages share a source file
// to bound compiler memory while keeping the number of SDK invocations small.
void emit_steps(const allegrex::Program &p, const std::set<U> &steps,
                std::ostream &assembly,
                const std::filesystem::path &directory) {
  std::filesystem::create_directories(directory);
  std::ofstream source;
  std::size_t count = 0;
  for (auto r : p.ranges) {
    assembly << ".Lsteps" << r.begin << ":\n";
    for (U page = r.begin; page < r.end; page += 1024) {
      auto entry = steps.lower_bound(page);
      const auto end = steps.lower_bound(std::min(page + 1024, r.end));
      if (entry == end) {
        assembly << ".word 0\n";
        continue;
      }
      const auto name = step_name(page);
      assembly << ".word " << name << "\n";
      if (count++ % 16 == 0) {
        if (source.is_open())
          source.close();
        source.exceptions(std::ios::badbit | std::ios::failbit);
        source.open(directory / std::format("steps_{}.cpp", page));
        source << "#include \"arm11_aot.hpp\"\n"
                  "#include <psprecomp/vfpu.hpp>\n"
                  "using namespace psprecomp;\n";
      }
      source << "extern \"C\" void " << name
             << "(State &state, std::uint32_t current_pc) {\n"
             << "switch (current_pc) {\n";
      for (; entry != end; ++entry)
        emit_step(source, p.code.at(*entry), p.base);
      source << "default: state.stop_reason = StopReason::invalid_pc; "
                "state.fault_pc = state.fault_address = current_pc; break;\n"
                "}\n}\n";
    }
  }
  if (source.is_open())
    source.close();
}

class Arm11Backend final : public native::Backend {
public:
  std::string label(U pc) const override { return pc_label(pc); }

  native::Emission emit(const allegrex::Program &p, std::ostream &out,
                        const std::filesystem::path &support) const override {
    std::set<U> steps;
    std::map<U, LocalRegisters> indirect_entries;
    LocalRegisters locals;
    std::vector<NextUses> run;
    U run_start = 0;
    // Keep the RAM bias, checked bounds and branch budget live across all
    // directly linked code. The stub saves r9 as well as the other AAPCS
    // callee-saved registers, and stores the budget back on every exit.
    out << ".syntax unified\n.arch armv6k\n.fpu vfpv2\n.arm\n.text\n.p2align "
           "2\n"
           ".global psprism_arm11_enter\n.type psprism_arm11_enter,%function\n"
           "psprism_arm11_enter:\npush {r3-r11,lr}\n"
           "ldm r2,{r9-r11}\nmov r2,r10\nldr r3,[r3]\n"
           "ldr r4,[r0,#116]\nldr r5,[r0,#124]\nldr r6,[r0,#16]\nbx "
           "r1\n.Lexit:\n"
           "str r4,[r0,#116]\nstr r5,[r0,#124]\nstr r6,[r0,#16]\n"
           "ldr ip,[sp]\nstr r3,[ip]\nmov r0,r1\npop {r3-r11,pc}\n.size "
           "psprism_arm11_enter,.-psprism_arm11_enter\n";
    // A return or indirect call into the first executable range can use the
    // normal per-PC entry table without spilling the fixed registers.
    const auto primary = p.ranges.front();
    out << ".Lindirect:\nldr ip,1f\nsub r1,r7,ip\nldr ip,2f\n"
           "cmp ip,r1,ror #2\nbls 4f\nldr ip,3f\nadd ip,ip,r1\n"
           "ldr r1,[ip]\nadd pc,ip,r1\n"
           "4:\nstr r7,[r0,#844]\nmov r1,#0x60000000\nb .Lexit\n"
           "1: .word "
        << primary.begin << "\n2: .word " << (primary.end - primary.begin) / 4
        << "\n3: .word .Ltable" << primary.begin << "\n";
    // A cold stub contains BL, the fault PC, then a branch back to the
    // checked transfer. LR points to the literal. Keep the stub the same
    // size as a normal slow exit and leave the hot RAM path unchanged.
    out << ".Lscratch_store:\ncmp r11,#0\nbeq .Lscratch_fault\n"
           ".Lscratch_read:\nbic ip,r1,#0xe0000000\nsub ip,ip,#0x10000\n"
           "ldr r1,[r0,#864]\nlsr r1,r1,#2\ncmp r1,ip,ror #2\n"
           "bls .Lscratch_fault\nldr r1,[r0,#860]\ncmp r1,#0\n"
           "beq .Lscratch_fault\nadd r1,r1,ip\nsub r1,r1,r9\nadd pc,lr,#4\n"
           ".Lscratch_fault:\nldr r1,[lr]\nb .Lexit\n";
    std::set<U> slow;
    std::map<U, bool> scratch;
    auto flush_slow = [&] {
      for (U fault_pc : slow) {
        out << ".Lslow" << fault_pc << ":\n";
        const auto access = scratch.find(fault_pc);
        if (access != scratch.end() && primary.begin >= 0x14000) {
          out << "bl .Lscratch_" << (access->second ? "store" : "read")
              << "\n.word " << fault_pc << "\nb .Laccess" << fault_pc << "\n";
        } else {
          return_pc(out, fault_pc);
        }
        steps.insert(fault_pc);
      }
      slow.clear();
      scratch.clear();
    };
    for (auto entry = p.code.begin(); entry != p.code.end(); ++entry) {
      const auto &[pc, i] = *entry;
      // Return before the next page, including on long runs of simple ops.
      if ((pc & 1023) == 0 && p.code.contains(pc - 4))
        return_pc(out, pc | 0x20000000U);
      if ((pc & 1023) == 0 || !p.code.contains(pc - 4))
        flush_slow();
      out << label(pc) << ":\n";
      if (i.d.has_flag(instruction_delayed_branch) && p.code.contains(pc + 4))
        steps.insert(pc + 4);
      if (p.imports.contains(pc)) {
        return_pc(out, pc | 0x80000000U);
        continue;
      }
      if (const auto operation = integer_operation(i.d)) {
        if (pc >= run_start + run.size() * 4) {
          // A run has no calls or faults, and direct edges cannot enter
          // after its first instruction. Compute the next use in reverse.
          auto end = std::next(entry);
          U next_pc = pc + 4;
          while (end != p.code.end() && end->first == next_pc &&
                 (next_pc & 1023) != 0 && !end->second.block &&
                 !p.imports.contains(next_pc) &&
                 integer_operation(end->second.d)) {
            ++end;
            next_pc += 4;
          }
          run_start = pc;
          run.resize((next_pc - pc) / 4);
          NextUses uses;
          for (auto current = end; current != entry;) {
            --current;
            run[(current->first - pc) / 4] = uses;
            uses.before(*integer_operation(current->second.d));
          }
        }
        if (locals.active())
          indirect_entries.emplace(pc, locals);
        const auto &uses = run[(pc - run_start) / 4];
        lower_integer(i.d, *operation, locals, uses, out);
        locals.release(uses, out);
      } else if (!lower_special(i.d, out) && !lower_float(i.d, out) &&
                 !lower_branch(p, i, out, slow, scratch) &&
                 !lower_vector(i.d, pc,
                               entry == p.code.begin()
                                   ? 0
                                   : std::prev(entry)->second.d.word,
                               out, slow)) {
        if (lower_memory(i, pc, out, scratch)) {
          slow.insert(pc);
        } else {
          steps.insert(pc);
          return_pc(out, pc);
          continue;
        }
      }
      if (!p.code.contains(pc + 4))
        return_pc(out, pc + 4);
    }

    flush_slow();
    native::Emission result;
    for (const auto &[pc, live] : indirect_entries) {
      out << ".Lentry" << pc << ":\n";
      live.reload(out);
      out << "b " << label(pc) << "\n";
    }
    out << ".p2align 2\n";
    for (auto r : p.ranges) {
      out << ".Ltable" << r.begin << ":\n";
      for (U pc = r.begin; pc < r.end; pc += 4) {
        if (indirect_entries.contains(pc))
          out << ".word .Lentry" << pc << "-.\n";
        else
          out << ".word " << label(pc) << "-.\n";
      }
      result.table_payload_bytes += r.end - r.begin;
    }
    out << ".section .rodata\n";
    emit_steps(p, steps, out, support);
    out << ".global psprism_arm11_ranges\npsprism_arm11_ranges:\n";
    for (auto r : p.ranges)
      out << ".word " << r.begin << ',' << r.end << ",.Ltable" << r.begin
          << ",.Lsteps" << r.begin << "\n";
    out << ".word 0,0,0,0\n.global "
           "psprism_arm11_imports\npsprism_arm11_imports:\n";
    for (const auto &[pc, name] : p.imports)
      out << ".word " << pc << ",refract_" << name << "\n";
    out << ".global psprism_arm11_import_count\npsprism_arm11_import_count:\n"
        << ".word " << p.imports.size() << "\n.global psprism_image\n"
        << "psprism_image:\n.word " << p.base << ',' << p.entry << ',' << p.gp
        << ',' << p.data_offset << ',' << p.ram.size() << "\n"
        << ".text\n.global psprism_start\n.type psprism_start,%function\n"
        << "psprism_start:\n";
    if (p.imports.empty())
      out << "mvn r0,#0\nbx lr\n";
    else
      out << "ldr r2,[pc]\nb refract_start\n.word " << p.image_size << "\n";
    return result;
  }
};
} // namespace

const native::Backend &arm11_backend() {
  static const Arm11Backend backend;
  return backend;
}
} // namespace psprecomp::n3ds
