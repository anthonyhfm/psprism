#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <psprecomp/interpreter.hpp>
#include <vector>
using namespace psprecomp;
namespace psprecomp::generated {
void run(State &, uint32_t, uint64_t);
}
static void compare(const State &a, const State &b, const char *entry) {
  assert(!memcmp(a.gpr, b.gpr, sizeof a.gpr));
  assert(a.hi == b.hi && a.lo == b.lo && a.pc == b.pc);
  assert(!memcmp(a.fpr, b.fpr, sizeof a.fpr) && a.fcr31 == b.fcr31);
  for (int lane = 0; lane < 128; lane++) {
    if (a.vfpu[lane] != b.vfpu[lane]) {
      fprintf(stderr, "%s VFPU lane %d expected %08x got %08x\n", entry, lane,
              a.vfpu[lane], b.vfpu[lane]);
      abort();
    }
  }
  assert(!memcmp(a.vfpu_ctrl, b.vfpu_ctrl, sizeof a.vfpu_ctrl));
}
extern "C" void psprism_guest_run(State *, uint32_t, uint32_t);
extern "C" const uint32_t psprism_image[5];
int main(int argc, char **argv) {
  assert(argc >= 3);
  auto [base, entry, gp, offset, size] = psprism_image;
  std::vector<uint8_t> image(offset + size + 1024);
  FILE *f = fopen(argv[1], "rb");
  assert(f && fread(image.data() + offset, 1, size, f) == size);
  fclose(f);
  constexpr uint32_t sentinel = 0xfffffffc;
  for (int k = 3; k < argc; ++k)
    for (unsigned divisor : {0u, 2u, 0xfffffffdu, 0xffffffffu, 0x80000000u}) {
      auto reference = image, native = image;
      State a;
      a.memory_base = base;
      a.memory_size = image.size();
      a.memory = reference.data();
      a.gpr[5] = divisor;
      a.gpr[28] = gp;
      a.gpr[29] = (base + offset + size + 128) & ~15U;
      a.gpr[31] = sentinel;
      a.pc = strtoul(argv[k], nullptr, 16);
      for (int j = 0; j < 128; j++)
        a.vfpu[j] = std::bit_cast<uint32_t>(float(j + 1));
      auto cpp = image;
      State c = a;
      c.memory = cpp.data();
      generated::run(c, sentinel, 1000);
      if (c.stop_reason != StopReason::returned)
        fprintf(stderr, "cpp at %x stopped %u pc=%x\n", a.pc,
                unsigned(c.stop_reason), c.pc);
      assert(c.stop_reason == StopReason::returned);
      State b = a;
      b.memory = native.data();
      for (int n = 0; a.pc != sentinel; n++) {
        assert(n < 1000 && interpret_allegrex(a, a.pc) &&
               a.stop_reason == StopReason::running);
      }
      for (int n = 0;; n++) {
        assert(n < 1000);
        b.stop_reason = StopReason::running;
        psprism_guest_run(&b, sentinel, 1);
        if (b.stop_reason != StopReason::step_limit)
          break;
      }
      assert(b.stop_reason == StopReason::returned);
      compare(a, b, argv[k]);
      compare(c, b, argv[k]);
      assert(reference == native && cpp == native);
    }
  State atomic;
  atomic.memory = image.data();
  atomic.memory_size = image.size();
  atomic.memory_base = base;
  atomic.pc = strtoul(argv[2], nullptr, 16);
  atomic.gpr[29] = (base + offset + size + 128) & ~15U;
  atomic.gpr[31] = sentinel;
  psprism_guest_run(&atomic, sentinel, 100);
  assert(atomic.stop_reason == StopReason::returned);
  assert(atomic.gpr[4] == 0 && atomic.gpr[8] == 1 && atomic.gpr[9] == 0 &&
         atomic.gpr[2] == 42);
  State s;
  s.pc = entry;
  psprism_guest_run(&s, sentinel, 0);
  assert(s.stop_reason == StopReason::step_limit && s.pc == entry);
  s.pc = entry + 1;
  psprism_guest_run(&s, sentinel, 1);
  assert(s.stop_reason == StopReason::invalid_pc && s.fault_pc == entry + 1);
  s.pc = entry;
  s.gpr[29] = entry + 16;
  psprism_guest_run(&s, sentinel, 100);
  assert(s.stop_reason == StopReason::code_write && s.fault_address == entry);
  s.pc = entry;
  s.gpr[29] = 17;
  psprism_guest_run(&s, sentinel, 100);
  assert(s.stop_reason == StopReason::memory_fault && s.fault_address == 1);
  s.pc = entry;
  s.gpr[29] = 16;
  psprism_guest_run(&s, sentinel, 100);
  assert(s.stop_reason == StopReason::memory_fault && s.fault_address == 0 &&
         s.fault_pc == entry + 20);
}
