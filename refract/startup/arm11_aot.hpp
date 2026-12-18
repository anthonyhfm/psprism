#pragma once

#include <psprecomp/runtime.hpp>

namespace psprecomp::arm11 {
bool prepare_store(State &cpu, std::uint32_t pc, std::uint32_t address,
                   unsigned bytes);
std::uint32_t load_linked(State &cpu, std::uint32_t address);
std::uint32_t store_conditional(State &cpu, std::uint32_t pc,
                                std::uint32_t address, std::uint32_t value);
} // namespace psprecomp::arm11
