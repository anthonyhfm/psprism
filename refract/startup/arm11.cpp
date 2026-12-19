#include "arm11_aot.hpp"
#include <algorithm>
#include <psprecomp/native_abi.hpp>

using namespace psprecomp;

namespace {
using Step = void (*)(State &, std::uint32_t);
// The native memory path counts aligned words backwards from the PSP RAM
// ceiling. A zero bound sends every access through the checked C++ path.
struct FastRam {
  std::uintptr_t bias;
  std::uint32_t read_words, write_words;
};
static_assert(offsetof(FastRam, read_words) == 4 &&
              offsetof(FastRam, write_words) == 8);
static_assert(offsetof(State, fpr) == 136 && offsetof(State, fcr31) == 264 &&
              offsetof(State, vfpu) == 268 &&
              offsetof(State, vfpu_ctrl) == 780 && offsetof(State, pc) == 844 &&
              offsetof(State, scratchpad) == 860 &&
              offsetof(State, scratchpad_size) == 864);

struct Range {
  std::uint32_t begin, end;
  const std::int32_t *offsets;
  const Step *pages;
};
struct Import {
  std::uint32_t pc;
  void (*call)(State *);
};
extern "C" const Range psprism_arm11_ranges[];
extern "C" const Import psprism_arm11_imports[];
extern "C" const std::uint32_t psprism_arm11_import_count;
extern "C" std::uint32_t psprism_arm11_enter(std::uint32_t *gpr,
                                             const void *fragment,
                                             const FastRam *ram,
                                             std::uint32_t *budget);

const Range *find_range(std::uint32_t pc) {
  for (const Range *r = psprism_arm11_ranges; r->end; ++r)
    if (pc >= r->begin && pc < r->end)
      return r;
  return nullptr;
}

void run_import(State &state, const Import &entry) {
  state.reservation = nullptr;
  entry.call(&state);
  state.pc = state.gpr[31];
}
} // namespace

namespace psprecomp::arm11 {
namespace {
bool writable(State &cpu, std::uint32_t pc, std::uint32_t address,
              unsigned bytes) {
  const auto first = address & 0x1fffffffU;
  for (const Range *range = psprism_arm11_ranges; range->end; ++range) {
    if (first < range->end && first + bytes > range->begin) {
      cpu.stop_reason = StopReason::code_write;
      cpu.fault_address = address;
      cpu.fault_pc = pc;
      cpu.pc = pc;
      return false;
    }
  }
  return true;
}
} // namespace

bool prepare_store(State &cpu, std::uint32_t pc, std::uint32_t address,
                   unsigned bytes) {
  if (!writable(cpu, pc, address, bytes))
    return false;
  if (cpu.reservation) {
    const auto *memory = mapped_address(cpu, address, bytes);
    const auto first = reinterpret_cast<std::uintptr_t>(memory);
    const auto linked = reinterpret_cast<std::uintptr_t>(cpu.reservation);
    if (memory && first < linked + 4 && first + bytes > linked)
      cpu.reservation = nullptr;
  }
  return true;
}

std::uint32_t load_linked(State &cpu, std::uint32_t address) {
  const auto value = load32(cpu, address);
  cpu.reservation = cpu.stop_reason == StopReason::running
                        ? mapped_address(cpu, address, 4)
                        : nullptr;
  return value;
}

std::uint32_t store_conditional(State &cpu, std::uint32_t pc,
                                std::uint32_t address, std::uint32_t value) {
  auto *linked = cpu.reservation;
  cpu.reservation = nullptr;
  if (!writable(cpu, pc, address, 4))
    return 0;
  auto *memory = mapped_address(cpu, address, 4);
  if (!memory || (address & 3)) {
    note_memory_fault(cpu, address);
    return 0;
  }
  if (memory != linked)
    return 0;
  store32(cpu, address, value);
  return cpu.stop_reason == StopReason::running;
}
} // namespace psprecomp::arm11

extern "C" void psprism_guest_run(State *state, std::uint32_t return_pc,
                                  std::uint32_t budget) {
  auto &cpu = *state;
  cpu.stop_reason = StopReason::running;
  constexpr std::uint32_t ram_end = 0x0a000000;
  const bool full_ram = cpu.memory && cpu.memory_base < ram_end &&
                        cpu.memory_size == ram_end - cpu.memory_base;
  std::uint32_t writable_base = cpu.memory_base;
  for (auto *r = psprism_arm11_ranges; r->end; ++r)
    writable_base = std::max(writable_base, r->end);
  const auto writable_words =
      full_ram && writable_base < ram_end ? (ram_end - writable_base) / 4 : 0;
  FastRam ram{reinterpret_cast<std::uintptr_t>(cpu.memory) - cpu.memory_base,
              full_ram ? cpu.memory_size / 4 : 0, 0};
  while (budget) {
    if (cpu.pc == return_pc && !cpu.branch_pending) {
      cpu.stop_reason = StopReason::returned;
      return;
    }
    const auto *range = find_range(cpu.pc);
    if (!range || (cpu.pc & 3)) {
      cpu.fault_address = cpu.fault_pc = cpu.pc;
      cpu.stop_reason = StopReason::invalid_pc;
      return;
    }

    if (cpu.branch_pending) {
      --budget;
    } else {
      const auto *slot = range->offsets + (cpu.pc - range->begin) / 4;
      const auto fragment = reinterpret_cast<const void *>(
          reinterpret_cast<std::uintptr_t>(slot) + *slot);
      ram.write_words = cpu.reservation ? 0 : writable_words;
      const auto next = psprism_arm11_enter(cpu.gpr, fragment, &ram, &budget);
      // Linked branches already consume budget. Charge dispatch afterwards
      // so even a one-unit slice can make progress at a branch.
      if (budget)
        --budget;
      if (next == 0x60000000U)
        continue; // An indirect jump outside the fast table wrote the full PC.
      cpu.pc = next & 0x1fffffffU;
      if (next & 0x40000000U)
        break;
      if (next & 0x20000000U)
        continue;
      if (next & 0x80000000U) {
        const auto *end = psprism_arm11_imports + psprism_arm11_import_count;
        const auto *entry =
            std::lower_bound(psprism_arm11_imports, end, cpu.pc,
                             [](const Import &import, std::uint32_t pc) {
                               return import.pc < pc;
                             });
        if (entry != end && entry->pc == cpu.pc) {
          run_import(cpu, *entry);
          if (cpu.stop_reason != StopReason::running)
            return;
          continue;
        }
      }
      if (cpu.pc < range->begin || cpu.pc >= range->end)
        range = find_range(cpu.pc);
      if (!range) {
        cpu.fault_address = cpu.fault_pc = cpu.pc;
        cpu.stop_reason = StopReason::invalid_pc;
        return;
      }
    }
    const auto step = range->pages[(cpu.pc - range->begin) / 1024];
    if (!step) {
      cpu.fault_address = cpu.fault_pc = cpu.pc;
      cpu.stop_reason = StopReason::invalid_pc;
      return;
    }
    const auto current_pc = cpu.pc;
    const bool delay_slot = cpu.branch_pending;
    const auto target = cpu.branch_target;
    cpu.branch_pending = false;
    cpu.pc = current_pc + 4;
    step(cpu, current_pc);
    cpu.gpr[0] = 0;
    if (cpu.stop_reason == StopReason::memory_fault)
      cpu.pc = cpu.fault_pc = current_pc;
    if (delay_slot && cpu.stop_reason == StopReason::running)
      cpu.pc = target;
    if (cpu.stop_reason != StopReason::running)
      return;
  }
  cpu.stop_reason = StopReason::step_limit;
}
