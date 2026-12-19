#include "artwork.hpp"

#include <algorithm>
#include <cstdlib>
#include <memory>

// This backend only needs in-memory PNG decoding. Bound the scratch space
// for the inflater as well as the decoded dimensions on the 3DS heap.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS 768
#define STBI_MALLOC(n) ((n) <= 2U * 1024 * 1024 ? std::malloc(n) : nullptr)
#define STBI_REALLOC(p, n)                                                     \
  ((n) <= 2U * 1024 * 1024 ? std::realloc(p, n) : nullptr)
#define STBI_FREE(p) std::free(p)
#include "../../../third_party/stb/stb_image.h"

namespace refract::host::n3ds {
namespace {
// Integrate each output pixel over its source area. When enlarging a
// thumbnail use one source pixel centered on the sample (linear filtering).
// The weights along each axis sum to 256, keeping RGBA sums in 32 bits.
struct Filter {
  struct Tap {
    int index;
    unsigned weight;
  };
  std::vector<Tap> taps;
  std::vector<std::size_t> offsets;

  Filter(int src, int dst) {
    taps.reserve(src + 2 * dst);
    offsets.reserve(dst + 1);
    const int step = 2 * dst, radius = std::max(src, dst);
    for (int i = 0; i < dst; ++i) {
      offsets.push_back(taps.size());
      const int center = (2 * i + 1) * src;
      const int begin = std::max(0, center - radius);
      const int end = std::min(src * step, center + radius);
      unsigned used = 0;
      for (int j = begin / step; j * step < end; ++j) {
        const int right = std::min(end, (j + 1) * step);
        const unsigned total =
            ((right - begin) * 256 + (end - begin) / 2) / (end - begin);
        if (total > used)
          taps.push_back({j, total - used});
        used = total;
      }
    }
    offsets.push_back(taps.size());
  }

  std::span<const Tap> operator[](int i) const {
    return {taps.data() + offsets[i], offsets[i + 1] - offsets[i]};
  }
};
} // namespace

Artwork Artwork::fit(std::span<const std::uint8_t> png, int width, int height,
                     bool wordmark) {
  if (png.empty() || png.size() > 1024U * 1024 || width <= 0 || height <= 0 ||
      width > 320 || height > 240)
    return {};
  int w{}, h{};
  std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> source(
      stbi_load_from_memory(png.data(), static_cast<int>(png.size()), &w, &h,
                            nullptr, STBI_rgb_alpha),
      stbi_image_free);
  if (!source || w <= 0 || h <= 0)
    return {};
  if (width * h > height * w)
    width = std::max(1, (height * w + h / 2) / h);
  else
    height = std::max(1, (width * h + w / 2) / w);
  Artwork result{width, height, {}};
  result.pixels.resize(width * height);
  const Filter rows(h, height), columns(w, width);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      unsigned r = 0, g = 0, b = 0, a = 0;
      for (const auto row : rows[y]) {
        for (const auto col : columns[x]) {
          const auto *s = source.get() + 4 * (row.index * w + col.index);
          const unsigned alpha = s[3] * row.weight * col.weight;
          a += alpha;
          if (wordmark && std::max({s[0], s[1], s[2]}) < 48) {
            // Light lettering on the dark footer, preserving the prism.
            r += 232 * alpha;
            g += 237 * alpha;
            b += 245 * alpha;
          } else {
            r += s[0] * alpha;
            g += s[1] * alpha;
            b += s[2] * alpha;
          }
        }
      }
      if (a)
        result.pixels[y * width + x] =
            (((a + 32768) >> 16) << 24) | (((r + a / 2) / a) << 16) |
            (((g + a / 2) / a) << 8) | ((b + a / 2) / a);
    }
  }
  return result;
}
} // namespace refract::host::n3ds
