#pragma once

#include <cstdint>

namespace psprecomp {
struct State;
}

// Symbols supplied by each native backend. Emit them using the target object
// format and C ABI. A run returns through State::pc and State::stop_reason.
extern "C" {
void psprism_guest_run(psprecomp::State *state, std::uint32_t return_pc,
                       std::uint32_t block_budget);

// Base, entry PC, initial GP, initialized image offset and byte count.
extern const std::uint32_t psprism_image[5];

// Called at boot. An import-free program returns -1 to request direct
// execution. Otherwise the generated entry point starts Refract.
int psprism_start(psprecomp::State *state, const char *guest_image_path,
                  std::uint32_t reserved, const char *app_name);
}
