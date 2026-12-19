#pragma once

#include <cstdint>

namespace refract::host::n3ds {
bool initialize_geometry();
bool draw_geometry();
bool consume_display_target(std::uint32_t address, std::uint32_t stride,
                            std::uint32_t format);
void shutdown_geometry();
} // namespace refract::host::n3ds
