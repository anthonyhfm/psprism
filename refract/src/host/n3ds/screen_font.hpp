#pragma once

#include <3ds.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace refract::host::n3ds {
inline std::u32string characters(std::string_view text) {
  std::u32string result;
  while (!text.empty()) {
    // libctru's decoder expects up to four readable bytes.
    std::uint8_t input[4]{};
    std::memcpy(input, text.data(), std::min(text.size(), sizeof(input)));
    std::uint32_t code{};
    auto n = decode_utf8(&code, input);
    if (n <= 0 || static_cast<std::size_t>(n) > text.size()) {
      n = 1;
      code = 0xfffd;
    }
    if (code != '\r')
      result.push_back(code);
    text.remove_prefix(n);
  }
  return result;
}

inline std::u32string characters(const std::u16string &text) {
  std::u32string result;
  for (std::size_t i = 0; i < text.size();) {
    const std::uint16_t pair[]{text[i], text[i + 1]};
    std::uint32_t code{};
    const auto n = decode_utf16(&code, pair);
    result.push_back(n > 0 ? code : 0xfffd);
    i += n > 0 ? n : 1;
  }
  return result;
}

class ScreenFont {
public:
  struct Glyph {
    int width{}, left{}, advance{};
    std::vector<std::uint8_t> alpha;
  };

  const Glyph &glyph(char32_t code, int size) {
    const auto key = (size << 21) | static_cast<unsigned>(code);
    auto found = glyphs_.find(key);
    if (found != glyphs_.end())
      return found->second;
    if (glyphs_.size() >= 384)
      glyphs_.clear();
    return glyphs_.emplace(key, rasterize(code, size)).first->second;
  }

  int width(std::u32string_view text, int size) {
    int sum = 0;
    for (auto code : text)
      sum += glyph(code, size).advance;
    return sum;
  }

private:
  // Unpack one 8x8 PICA texture tile in Morton order. Shared fonts use
  // alpha-only sheets. Reading these on demand avoids a second GPU context.
  static unsigned alpha(const TGLP_s &sheet, const u8 *data, int x, int y) {
    constexpr unsigned spread[]{0, 1, 4, 5, 16, 17, 20, 21};
    const auto i = (y & ~7) * sheet.sheetWidth + (x & ~7) * 8 + spread[x & 7] +
                   2 * spread[y & 7];
    if (sheet.sheetFmt == GPU_A8)
      return data[i];
    return ((data[i / 2] >> (4 * (i & 1))) & 15) * 17;
  }

  Glyph rasterize(char32_t code, int size) {
    const int index = font_ ? fontGlyphIndexFromCodePoint(font_, code) : -1;
    auto *sheet = font_ ? fontGetGlyphInfo(font_) : nullptr;
    if (index < 0 || !sheet || !sheet->nRows || !sheet->nLines ||
        !sheet->cellHeight ||
        (sheet->sheetFmt != GPU_A4 && sheet->sheetFmt != GPU_A8))
      return fallback(code, size);

    const auto *metrics = fontGetCharWidthInfo(font_, index);
    const int chars = sheet->nRows * sheet->nLines;
    if (!metrics || index / chars >= sheet->nSheets)
      return fallback(code, size);
    const auto *data =
        static_cast<const u8 *>(fontGetGlyphSheetTex(font_, index / chars));
    const int x0 = (index % sheet->nRows) * (sheet->cellWidth + 1) + 1;
    const int y0 = (index % chars / sheet->nRows) * (sheet->cellHeight + 1) + 1;
    const int h = sheet->cellHeight;
    const int w = metrics->glyphWidth;
    if (!data || x0 + w > sheet->sheetWidth || y0 + h > sheet->sheetHeight)
      return fallback(code, size);
    const auto scale = [=](int n) { return (n * size + h / 2) / h; };
    Glyph g{std::max(1, scale(w)),
            scale(metrics->left),
            std::max(1, scale(metrics->charWidth)),
            {}};
    g.alpha.resize(size * g.width);
    if (!w)
      return g;
    // The fallback shared font in Azahar has extra padding on the right
    // and below the baseline. Trim only blank texels, keeping a common
    // baseline for all Latin letters, including descenders and accents.
    int first = h, bottom = 0, right = 0;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        if (!alpha(*sheet, data, x0 + x, y0 + y))
          continue;
        first = std::min(first, y);
        bottom = y + 1;
        right = std::max(right, x + 1);
      }
    }
    if (!right)
      return g;
    const int top = std::min(first, h / 12);
    const int ink_h = std::max(bottom, h * 4 / 5) - top;
    g.advance = std::min(g.advance, g.left + scale(right) + 1);
    for (int y = 0; y < size; ++y) {
      for (int x = 0; x < g.width; ++x) {
        unsigned coverage = 0;
        for (int dy : {1, 3})
          for (int dx : {1, 3})
            coverage +=
                alpha(*sheet, data, x0 + (4 * x + dx) * w / (4 * g.width),
                      y0 + top + (4 * y + dy) * ink_h / (4 * size));
        g.alpha[y * g.width + x] = (coverage + 2) / 4;
      }
    }
    return g;
  }

  // Some homebrew environments have no shared font. Use libctru's small
  // built-in bitmap alphabet without attaching stdout to either screen.
  static Glyph fallback(char32_t code, int size) {
    const auto &font = consoleGetDefault()->font;
    if (code < font.asciiOffset || code >= font.asciiOffset + font.numChars)
      code = '?';
    const auto *bits = font.gfx + (code - font.asciiOffset) * 8;
    const int side = size >= 20 ? 16 : 8;
    Glyph g{side, 0, side, {}};
    g.alpha.resize(size * side);
    for (int y = 0; y < side; ++y)
      for (int x = 0; x < side; ++x)
        if (bits[y * 8 / side] & (0x80 >> (x * 8 / side)))
          g.alpha[(y + (size - side) / 2) * side + x] = 255;
    return g;
  }

  CFNT_s *font_ = fontGetSystemFont();
  std::unordered_map<unsigned, Glyph> glyphs_;
};
} // namespace refract::host::n3ds
