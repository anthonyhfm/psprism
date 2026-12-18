#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits.h>
#include <mach-o/dyld.h>
#include <psprecomp/runtime.hpp>
using namespace psprecomp;
extern "C" void psprism_guest_run(State *, uint32_t, uint32_t);
extern "C" const uint32_t psprism_image[5];
extern "C" int psprism_start(State *, const char *, uint32_t, const char *);
int main(int, char **argv) {
  char path[PATH_MAX];
  uint32_t len = sizeof path;
  if (_NSGetExecutablePath(path, &len))
    return 1;
  auto end = strrchr(path, '/');
  if (!end ||
      size_t(end - path) + sizeof("/../Resources/guest.bin") > sizeof path)
    return 1;
  strcpy(end, "/../Resources/guest.bin");
  State s;
  auto [base, entry, gp, offset, bytes] = psprism_image;
  s.memory_base = base;
  s.memory_size = 0x0a000000 - base;
  s.scratchpad_size = 16384;
  s.video_memory_size = 2 << 20;
  s.volatile_memory_size = 4 << 20;
  auto alloc = [](size_t n) { return static_cast<uint8_t *>(calloc(1, n)); };
  s.memory = alloc(s.memory_size);
  FILE *f = fopen(path, "rb");
  if (!f || !s.memory || offset > s.memory_size ||
      bytes > s.memory_size - offset ||
      fread(s.memory + offset, 1, bytes, f) != bytes)
    return 1;
  fclose(f);
  s.pc = entry;
  s.gpr[28] = gp;
  s.gpr[29] = 0x09fffff0;
  s.gpr[31] = 0xfffffffc;
  const char *name = strrchr(argv[0], '/');
  int result = psprism_start(&s, path, 0, name ? name + 1 : argv[0]);
  if (result != -1)
    return result;
  s.scratchpad = alloc(s.scratchpad_size);
  s.video_memory = alloc(s.video_memory_size);
  s.volatile_memory = alloc(s.volatile_memory_size);
  if (!s.scratchpad || !s.video_memory || !s.volatile_memory)
    return 1;
  do {
    s.stop_reason = StopReason::running;
    psprism_guest_run(&s, 0xfffffffc, 4096);
  } while (s.stop_reason == StopReason::step_limit);
  if (s.stop_reason == StopReason::code_write)
    fprintf(stderr, "self-modifying guest code is unsupported\n");
  if (s.stop_reason != StopReason::returned) {
    fprintf(stderr, "guest stopped reason=%u pc=%08x address=%08x\n",
            unsigned(s.stop_reason), s.pc, s.fault_address);
    return 1;
  }
  printf("v0=%u\n", s.gpr[2]);
  return 0;
}
