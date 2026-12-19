#pragma once

#include <cstdint>
#include <span>

namespace refract::host::n3ds {
class TouchDialog;

// Only the main thread presents the bottom screen. The geometry worker
// owns the top screen, including all Citro3D command buffers.
void show_backdrop(std::span<const std::uint8_t> picture,
                   std::span<const std::uint8_t> icon);
void draw_lower_screen(TouchDialog &dialog);
void show_status(const char *title, const char *description, bool error);
} // namespace refract::host::n3ds
