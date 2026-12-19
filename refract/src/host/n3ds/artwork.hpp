#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace refract::host::n3ds {

// Only the scaled artwork survives decoding. Pixels are 0xAARRGGBB.
struct Artwork {
  int width{}, height{};
  std::vector<std::uint32_t> pixels;
  explicit operator bool() const { return !pixels.empty(); }
  static Artwork fit(std::span<const std::uint8_t> png, int width, int height,
                     bool wordmark = false);
};
} // namespace refract::host::n3ds
