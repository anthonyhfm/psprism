#include "backend.hpp"
#include "allegrex/ir.hpp"
#include "emitter/internal.hpp"
#include "native/backend.hpp"

#include <array>
#include <format>
#include <fstream>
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
    case 0x21:
      op = "add";
      break;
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
    case 9:
      op = "add";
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
  // r11 holds the guest-state pointer across the bridge call.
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
  const auto left = i.mnemonic == "lui"
                        ? std::string_view{}
                        : read(out, "r1", i.shift ? i.right : i.left, locals);
  const auto right = !d.op && !i.shift ? read(out, "ip", i.right, locals)
                                       : std::string_view{"ip"};
  const auto local =
      fixed.empty() ? locals.assign(i.destination, uses.read(i.destination))
                    : std::string_view{};
  auto destination = fixed;
  if (destination.empty())
    destination = local.empty() ? std::string_view{"r1"} : local;
  auto op = i.mnemonic;
  if (i.shift) {
    if (d.shift)
      out << op << ' ' << destination << ',' << left << ",#" << d.shift << "\n";
    else if (destination != left)
      out << "mov " << destination << ',' << left << "\n";
  } else if (op == "lui") {
    const auto value = d.word & 0xffff;
    out << "mov " << destination << ",#" << (value & 255) * 65536 << "\n";
    if (value >> 8)
      out << "orr " << destination << ',' << destination << ",#"
          << (value >> 8) * 16777216U << "\n";
  } else {
    if (d.op) {
      auto value = d.word & 0xffff;
      if (d.op == 9 && value >= 0x8000) {
        value = 0x10000 - value;
        op = "sub";
      }
      out << "mov ip,#" << (value & 255) << "\n";
      if (value >> 8)
        out << "orr ip,ip,#" << (value & 0xff00) << "\n";
    }
    if (op == "slt" || op == "sltu")
      out << "cmp " << left << ',' << right << "\nmov " << destination
          << ",#0\nmov" << (op == "slt" ? "lt" : "lo") << ' ' << destination
          << ",#1\n";
    else if (op == "nor")
      out << "orr " << destination << ',' << left << ',' << right << "\nmvn "
          << destination << ',' << destination << "\n";
    else
      out << op << ' ' << destination << ',' << left << ',' << right << "\n";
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

void return_pc(std::ostream &out, U pc) {
  // The literal is at ARM PC (address of the LDR + 8).
  out << "ldr r0,[pc]\nbx lr\n.word " << pc << "\n";
}

bool lower_ram_load(const allegrex::Instruction &i, std::ostream &out) {
  std::string_view mnemonic;
  unsigned width;
  switch (i.d.op) {
  case 0x20:
    mnemonic = "ldrsb";
    width = 1;
    break;
  case 0x21:
    mnemonic = "ldrsh";
    width = 2;
    break;
  case 0x23:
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
  default:
    return false;
  }
  if (const auto reg = read(out, "r1", i.d.rs); reg != "r1")
    out << "mov r1," << reg << "\n";
  const int offset = static_cast<std::int16_t>(i.d.word);
  const unsigned displacement = offset < 0 ? -offset : offset;
  const auto operation = offset < 0 ? "sub" : "add";
  if (displacement & 255)
    out << operation << " r1,r1,#" << (displacement & 255) << "\n";
  if (displacement & 0xff00)
    out << operation << " r1,r1,#" << (displacement & 0xff00) << "\n";
  if (width > 1)
    out << "tst r1,#" << width - 1 << "\nbne 7f\n";
  out << "bic r1,r1,#0xe0000000\nldr ip,[r2,#4]\nsub r1,r1,ip\n"
         "ldr ip,[r2,#8]\ncmp r1,ip\nbhs 7f\n";
  if (i.d.rt)
    out << "ldr ip,[r2]\n" << mnemonic << " r1,[ip,r1]\n";
  write(out, i.d.rt, "r1");
  out << "b 6f\n7:\n";
  return_pc(out, i.pc);
  out << "6:\n";
  return true;
}

bool lower_branch(const allegrex::Program &program,
                  const allegrex::Instruction &branch, std::ostream &out) {
  const auto &d = branch.d;
  const auto pc = branch.pc;
  const auto slot = program.code.find(pc + 4);
  if (!d.has_flag(instruction_delayed_branch) || slot == program.code.end() ||
      program.imports.contains(pc + 4) || !program.code.contains(branch.target))
    return false;

  std::ostringstream delay;
  if (!lower_integer(slot->second.d, delay))
    return false;

  const bool unconditional = d.op == 2 || d.op == 3;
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
    default:
      return false;
    }
  }

  // r3 points at this call's dispatch budget. Checking it on every linked
  // edge lets a loop yield to Refract even if it stays entirely in ARM code.
  out << "ldr ip,[r3]\nsubs ip,ip,#1\nstrcs ip,[r3]\nblo 8f\n";
  if (!unconditional) {
    const auto lhs = read(out, "r1", d.rs);
    if (base_op == 4 || base_op == 5) {
      const auto rhs = read(out, "ip", d.rt);
      out << "cmp " << lhs << ',' << rhs << "\n";
    } else {
      out << "cmp " << lhs << ",#0\n";
    }
    out << "b" << inverse << ' ' << pc_label(untaken) << "\n";
  }
  if (d.op == 3)
    out << "ldr " << fixed_register(31) << ",9f\n";
  out << delay.str() << "b " << pc_label(branch.target) << "\n8:\n";
  return_pc(out, pc | 0x40000000U);
  if (d.op == 3)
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
    out << ".syntax unified\n.arch armv6k\n.arm\n.text\n.p2align 2\n";
    // Keep host callee-saved registers and preserve the GPR pointer when the
    // fragment returns its resume PC in r0. All fragment exits pass here.
    out << ".global psprism_arm11_enter\n.type psprism_arm11_enter,%function\n"
           "psprism_arm11_enter:\npush {r4-r8,r10,r11,lr}\nmov r11,r0\n"
           "ldr r4,[r0,#116]\nldr r5,[r0,#124]\nldr r6,[r0,#16]\nblx r1\n"
           "str r4,[r11,#116]\nstr r5,[r11,#124]\nstr r6,[r11,#16]\n"
           "pop {r4-r8,r10,r11,pc}\n.size "
           "psprism_arm11_enter,.-psprism_arm11_enter\n";
    for (auto entry = p.code.begin(); entry != p.code.end(); ++entry) {
      const auto &[pc, i] = *entry;
      // Return before the next page, including on long runs of simple ops.
      if ((pc & 1023) == 0 && p.code.contains(pc - 4))
        return_pc(out, pc | 0x20000000U);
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
      } else if (!lower_branch(p, i, out)) {
        steps.insert(pc);
        if (!lower_ram_load(i, out)) {
          return_pc(out, pc);
          continue;
        }
      }
      if (!p.code.contains(pc + 4))
        return_pc(out, pc + 4);
    }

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
