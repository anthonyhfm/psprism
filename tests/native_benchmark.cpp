#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <psprecomp/runtime.hpp>
using namespace psprecomp;
extern "C" void psprism_guest_run(State *, uint32_t, uint32_t);
namespace psprecomp::generated {
void run(State &, uint32_t, uint64_t);
}
int main(int argc, char **argv) {
  if (argc != 3)
    return 1;
  const auto entry = uint32_t(strtoul(argv[1], nullptr, 16));
  const bool native = strcmp(argv[2], "arm64") == 0;
  State s;
  s.memory_base = 0x08000000;
  s.gpr[31] = 0xfffffffc;
  for (unsigned i = 0; i < 500000; i++) {
    s.pc = entry;
    s.stop_reason = StopReason::running;
    s.gpr[5] = s.gpr[2] + i;
    if (native)
      psprism_guest_run(&s, 0xfffffffc, 4096);
    else
      generated::run(s, 0xfffffffc, 4096);
    if (s.stop_reason != StopReason::returned)
      return 1;
  }
  printf("%08x\n", s.gpr[2]);
}
