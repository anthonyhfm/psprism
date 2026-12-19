#include "host/n3ds/lower_screen.hpp"
#include <3ds.h>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <psprecomp/native_abi.hpp>
#include <psprecomp/runtime.hpp>

using namespace psprecomp;
extern "C" {
const extern char psprism_3ds_name[];
// Keep enough of the application budget for PSP RAM and decoded assets.
u32 __ctru_linear_heap_size = 16U << 20;
}

int main() {
  gfxInitDefault();
  const char *failure = "See psprism.log for details.";
  bool new_system = false;
  APT_CheckNew3DS(&new_system);
  if (new_system)
    osSetSpeedupEnable(true);

  constexpr char image[] = "romfs:/guest.bin";
  const auto [base, entry, gp, offset, bytes] = psprism_image;
  int result = 1;
  State cpu;
  cpu.memory_base = base;
  cpu.memory_size = 0x0a000000 - base;
  const std::unique_ptr<std::uint8_t, decltype(&free)> memory(
      static_cast<std::uint8_t *>(calloc(1, cpu.memory_size)), free);
  cpu.memory = memory.get();
  char log[280];
  snprintf(log, sizeof(log), "sdmc:/3ds/%s/psprism.log", psprism_3ds_name);
  if (auto *probe = fopen(log, "a")) {
    fclose(probe);
    if (auto *file = freopen(log, "w", stderr))
      setvbuf(file, nullptr, _IOLBF, 0);
  }
  fprintf(stderr, "PSPRISM / ARM11\n%s\n", psprism_3ds_name);
  fprintf(stderr,
          "New 3DS: %s, application heap=%lu bytes, linear heap=%lu bytes\n",
          new_system ? "yes" : "no",
          static_cast<unsigned long>(envGetHeapSize()),
          static_cast<unsigned long>(envGetLinearHeapSize()));
  if (new_system && cpu.memory && R_SUCCEEDED(romfsInit())) {
    std::unique_ptr<FILE, decltype(&fclose)> f(fopen(image, "rb"), fclose);
    const bool loaded = f && offset <= cpu.memory_size &&
                        bytes <= cpu.memory_size - offset &&
                        fread(cpu.memory + offset, 1, bytes, f.get()) == bytes;
    f.reset();
    romfsExit();
    if (loaded) {
      cpu.pc = entry;
      cpu.gpr[28] = gp;
      cpu.gpr[29] = 0x09fffff0;
      cpu.gpr[31] = 0xfffffffc;
      result = psprism_start(&cpu, image, 0, psprism_3ds_name);
      if (result == -1) {
        using Ram = std::unique_ptr<std::uint8_t, decltype(&free)>;
        const auto allocate = [](std::size_t size) {
          return Ram(static_cast<std::uint8_t *>(calloc(1, size)), free);
        };
        cpu.scratchpad_size = 16U << 10;
        cpu.video_memory_size = 2U << 20;
        cpu.volatile_memory_size = 4U << 20;
        const auto scratchpad = allocate(cpu.scratchpad_size);
        const auto video = allocate(cpu.video_memory_size);
        const auto volatile_ram = allocate(cpu.volatile_memory_size);
        if (scratchpad && video && volatile_ram) {
          cpu.scratchpad = scratchpad.get();
          cpu.video_memory = video.get();
          cpu.volatile_memory = volatile_ram.get();
          do {
            psprism_guest_run(&cpu, 0xfffffffc, 4096);
          } while (cpu.stop_reason == StopReason::step_limit && aptMainLoop());
        }
        fprintf(stderr, "v0=%lu reason=%u pc=%08lx\n", cpu.gpr[2],
                unsigned(cpu.stop_reason), cpu.pc);
        result = cpu.stop_reason != StopReason::returned;
      }
    } else {
      failure = "Could not read the guest image.";
    }
  } else {
    failure = new_system ? "Could not initialize RAM or RomFS."
                         : "A New Nintendo 3DS is required.";
  }
  fprintf(stderr, "Result %d. %s\n", result, result ? failure : "Finished.");
  refract::host::n3ds::show_status(result ? "Could not run game" : "Game closed",
                                   result ? failure : psprism_3ds_name, result != 0);
  while (aptMainLoop()) {
    hidScanInput();
    if (hidKeysDown() & KEY_START)
      break;
    gspWaitForVBlank();
  }
  gfxExit();
  return result;
}
