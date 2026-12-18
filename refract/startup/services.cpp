#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <refract/psp_sdk_stubs.hpp>
#include <refract/refract.hpp>

using psprecomp::State;
extern "C" void psprism_guest_run(State *, uint32_t, uint32_t);
#define PSPSDK_STUB(name)                                                      \
  extern "C" void refract_##name(State *s) { refract::pspsdk::name(*s); }
#include <refract/psp_sdk_stubs.inc>
#undef PSPSDK_STUB
extern "C" void refract_unknown(State *s) {
  fprintf(stderr, "unbound import at %08x\n", s->pc);
  s->gpr[2] = 0x8002013a;
}
extern "C" int refract_start(State *s, const char *guest, uint32_t image_size,
                             const char *name) {
  namespace fs = std::filesystem;
  auto resources = fs::path(guest).parent_path();
  auto disc = resources / "disc.iso";
  if (fs::is_regular_file(disc))
    setenv("REFRACT_DISC_IMAGE", disc.c_str(), 1);
  auto home = getenv("HOME");
  if (!home || image_size + 4096 > s->memory_size)
    return 1;
  refract::Configuration config;
  config.image_size = image_size + 4096;
  config.disc_root = resources / "disc";
  config.writable_root =
      fs::path(home) / "Library/Application Support/PSPRISM" / name / "ms0";
  config.guest_executor = [](State &cpu) {
    psprism_guest_run(&cpu, 0xfffffff0, 4096);
    if (cpu.stop_reason == psprecomp::StopReason::code_write)
      fprintf(stderr, "self-modifying guest code is unsupported\n");
    if (cpu.stop_reason != psprecomp::StopReason::returned &&
        cpu.stop_reason != psprecomp::StopReason::step_limit)
      fprintf(stderr, "guest stopped reason=%u pc=%08x address=%08x\n",
              unsigned(cpu.stop_reason), cpu.pc, cpu.fault_address);
  };
  auto &runtime = refract::Runtime::instance();
  runtime.set_verbose(getenv("REFRACT_VERBOSE") != nullptr);
  runtime.configure(s->memory, s->memory_size, s->memory_base,
                    std::move(config));
  runtime.prepare_state(*s);
  auto offset = (image_size + 15) & ~15u;
  constexpr char arg[] = "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN";
  memcpy(s->memory + offset, arg, sizeof arg);
  s->gpr[4] = sizeof arg;
  s->gpr[5] = s->memory_base + offset;
  s->gpr[31] = 0xfffffff0;
  runtime.execute_guest(*s);
  if (s->stop_reason != psprecomp::StopReason::returned)
    return 1;
  runtime.run_host_loop();
  return 0;
}
