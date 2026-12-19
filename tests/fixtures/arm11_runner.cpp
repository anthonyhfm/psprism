#include <psprecomp/native_abi.hpp>
#include <psprecomp/runtime.hpp>

using namespace psprecomp;

extern "C" bool psprism_arm11_equal(const void *, const void *, std::size_t);

namespace {
alignas(16) std::uint8_t ram[0x02000000];
alignas(16) std::uint8_t scratch[0x4000];
constexpr std::uint32_t sentinel = 0xfffffffc;

State run(std::uint32_t argument, std::uint32_t budget) {
  State cpu{};
  cpu.pc = psprism_image[1];
  cpu.memory_base = psprism_image[0];
  cpu.memory_size = 0x0a000000 - cpu.memory_base;
  cpu.memory = ram;
  cpu.scratchpad = scratch;
  cpu.scratchpad_size = sizeof(scratch);
  cpu.gpr[4] = argument;
  cpu.gpr[29] = 0x09fffff0;
  cpu.gpr[31] = sentinel;
  for (int slice = 0; slice < 20000; ++slice) {
    psprism_guest_run(&cpu, sentinel, budget);
    if (cpu.stop_reason != StopReason::step_limit)
      break;
  }
  return cpu;
}
} // namespace

extern "C" int arm11_test() {
  for (unsigned offset = 0; offset < 2; ++offset) {
    auto *a = scratch + offset;
    auto *b = scratch + 128;
    for (unsigned n = 0; n <= 65; ++n) {
      if (!psprism_arm11_equal(a, b, n))
        return 6;
      for (unsigned i = 0; i < n; ++i) {
        b[i] = 1;
        if (psprism_arm11_equal(a, b, n))
          return 7;
        b[i] = 0;
      }
    }
  }
  const auto ordinary = run(0, 4096);
  if (ordinary.stop_reason != StopReason::returned || ordinary.gpr[2] != 42)
    return 1;
  const auto tiny = run(0, 1);
  if (tiny.stop_reason != StopReason::returned || tiny.gpr[2] != 42)
    return 2;
  const auto code = psprism_image[1] | 0x40000000U;
  const auto write = run(code, 4096);
  if (write.stop_reason != StopReason::code_write ||
      write.fault_address != code || write.fault_pc != write.gpr[16])
    return 3;
  const auto fault = run(4, 4096);
  if (fault.stop_reason != StopReason::memory_fault ||
      fault.fault_address != 4 || fault.fault_pc != fault.gpr[16] ||
      fault.gpr[7] != 73)
    return 4;
  const auto outside = run(0x14000, 4096);
  if (outside.stop_reason != StopReason::memory_fault ||
      outside.fault_address != 0x14000 || outside.fault_pc != outside.gpr[16])
    return 5;
  return 0;
}
