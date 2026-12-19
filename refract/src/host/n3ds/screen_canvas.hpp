#pragma once

#include "artwork.hpp"
#include "screen_font.hpp"
#include "touch_dialog.hpp"

namespace refract::host::n3ds {
using Color = std::uint32_t;

struct Canvas {
  static constexpr int width = 320, height = 240;
  static constexpr int bytes = width * height * 3;
  std::uint8_t *buffer;

  static ScreenFont &font() {
    static ScreenFont face;
    return face;
  }

  void pixel(int x, int y, Color color, unsigned opacity = 255) {
    if (static_cast<unsigned>(x) >= width || static_cast<unsigned>(y) >= height)
      return;
    // The 3DS framebuffer is rotated, with BGR pixels in vertical columns.
    auto *p = buffer + 3 * (x * height + height - 1 - y);
    if (opacity == 255) {
      p[0] = color;
      p[1] = color >> 8;
      p[2] = color >> 16;
    } else {
      for (int c = 0; c < 3; ++c) {
        const auto channel = (color >> (8 * c)) & 255;
        p[c] = (channel * opacity + p[c] * (255 - opacity) + 127) / 255;
      }
    }
  }

  static unsigned coverage(int x, int y, int w, int h, int r) {
    const int dx = r - std::min(x, w - 1 - x);
    const int dy = r - std::min(y, h - 1 - y);
    if (dx <= 0 || dy <= 0)
      return 255;
    const int d = (2 * dx - 1) * (2 * dx - 1) + (2 * dy - 1) * (2 * dy - 1);
    return std::clamp(128 + (4 * r * r - d) * 32 / r, 0, 255);
  }

  void rect(Rect box, Color color, int radius = 0, unsigned opacity = 255) {
    for (int x = 0; x < box.w; ++x)
      for (int y = 0; y < box.h; ++y)
        pixel(box.x + x, box.y + y, color,
              radius ? coverage(x, y, box.w, box.h, radius) * opacity / 255
                     : opacity);
  }

  void image(const Artwork &art, Rect box, int radius = 0,
             unsigned opacity = 255) {
    if (!art || !box.w || !box.h)
      return;
    for (int x = std::max(0, -box.x); x < std::min(box.w, width - box.x); ++x) {
      const int src_x = x * art.width / box.w;
      for (int y = 0; y < box.h; ++y) {
        const int src_y = y * art.height / box.h;
        auto pixel_value = art.pixels[src_y * art.width + src_x];
        unsigned a = (pixel_value >> 24) * opacity / 255;
        if (radius)
          a = a * coverage(x, y, box.w, box.h, radius) / 255;
        pixel(box.x + x, box.y + y, pixel_value, a);
      }
    }
  }

  enum Align { center, left, right };
  void text(std::u32string_view value, Rect box, int size, Color color,
            Align align = center, bool bold = false) {
    auto &face = font();
    int w = face.width(value, size);
    const bool ellipsis = w > box.w;
    if (ellipsis) {
      w += face.glyph(U'…', size).advance;
      while (!value.empty() && w > box.w) {
        w -= face.glyph(value.back(), size).advance;
        value.remove_suffix(1);
      }
    }
    int x0 = box.x + (align == center  ? (box.w - w) / 2
                      : align == right ? box.w - w
                                       : 0);
    const int y0 = box.y + (box.h - size) / 2;
    const auto draw = [&](char32_t code) {
      const auto &g = face.glyph(code, size);
      for (int y = 0; y < size; ++y) {
        unsigned previous = 0;
        for (int x = 0; x < g.width + int(bold); ++x) {
          const unsigned a = x < g.width ? g.alpha[y * g.width + x] : 0;
          const unsigned coverage = bold ? std::max(a, previous * 5 / 8) : a;
          if (coverage)
            pixel(x0 + x + g.left, y0 + y, color, coverage);
          previous = a;
        }
      }
      x0 += g.advance;
    };
    for (auto code : value)
      draw(code);
    if (ellipsis)
      draw(U'…');
  }

  void text(std::string_view value, Rect box, int size, Color color,
            Align align = center, bool bold = false) {
    text(characters(value), box, size, color, align, bold);
  }

  static std::vector<std::u32string> wrap(std::string_view value, int w,
                                          int size) {
    auto raw = characters(value);
    std::u32string_view text(raw);
    std::vector<std::u32string> lines;
    while (!text.empty()) {
      std::size_t n = 0, space = 0;
      int x = 0;
      while (n < text.size() && text[n] != '\n') {
        x += font().glyph(text[n], size).advance;
        if (x > w && n) {
          if (space)
            n = space;
          break;
        }
        if (text[n] == ' ')
          space = n;
        ++n;
      }
      lines.emplace_back(text.substr(0, n));
      text.remove_prefix(n);
      while (!text.empty() && text.front() == ' ')
        text.remove_prefix(1);
      if (!text.empty() && text.front() == '\n')
        text.remove_prefix(1);
    }
    return lines;
  }
};
} // namespace refract::host::n3ds
