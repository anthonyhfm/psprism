#include "lower_screen.hpp"
#include "screen_canvas.hpp"

#include <array>
#include <cstdio>

extern "C" const std::uint8_t psprism_3ds_logo[];
extern "C" const std::uint32_t psprism_3ds_logo_size;

namespace refract::host::n3ds {
namespace {
constexpr Color background = 0x080c12, panel = 0x151c25, border = 0x283340,
                white = 0xf8fafc, muted = 0xa2b2c7, blue = 0x0078d4,
                focus = 0x149fff, sky = 0x58c9ff, red = 0xde424e;

std::vector<std::uint8_t> backdrop;
struct Thumbnail {
  std::size_t slot = SIZE_MAX;
  Artwork cover, badge;
};
// Up to four slots can be visible during a slide. Never retain a decoded
// 480x272 image per save, or load PNGs while the game is playing.
std::array<Thumbnail, 4> thumbnails;
std::uint64_t last_dialog{};

Canvas begin() {
  return {gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, nullptr, nullptr)};
}

void present(Canvas c) {
  GSPGPU_FlushDataCache(c.buffer, Canvas::bytes);
  gfxScreenSwapBuffers(GFX_BOTTOM, false);
}

void wordmark(Canvas c, int center_y, int width) {
  const auto logo =
      Artwork::fit({psprism_3ds_logo, psprism_3ds_logo_size}, width, 100, true);
  c.image(logo, {(320 - logo.width) / 2, center_y - logo.height / 2, logo.width,
                 logo.height});
}

void chevron(Canvas c, int x, int y, int direction, Color tint) {
  for (int dy = -6; dy <= 6; ++dy)
    c.rect({x + (3 - std::abs(dy)) * direction, y + dy, 3, 1}, tint);
}

void heading(Canvas c, const DialogModel &m, std::string_view count = {}) {
  // A small device glyph distinguishes storage, keyboard and messages.
  if (m.kind == DialogKind::osk) {
    c.rect({12, 9, 20, 14}, sky, 3);
    c.rect({13, 10, 18, 12}, background, 2);
    for (int i = 0; i < 8; ++i)
      c.rect({15 + (i % 4) * 4, 12 + (i / 4) * 3, 2, 2}, sky);
    c.rect({18, 19, 8, 1}, sky);
  } else if (m.kind == DialogKind::message) {
    c.rect({12, 10, 18, 13}, sky, 4);
    c.rect({15, 20, 3, 6}, sky);
    for (int x : {16, 20, 24})
      c.rect({x, 16, 2, 2}, background);
  } else {
    c.rect({13, 8, 16, 17}, sky, 3);
    c.rect({16, 8, 9, 6}, background, 1);
    c.rect({22, 9, 2, 4}, sky);
    c.rect({16, 17, 10, 7}, background, 1);
    c.rect({18, 19, 6, 1}, sky);
    c.rect({18, 21, 4, 1}, sky);
  }
  c.text(m.title, {39, 0, count.empty() ? 267 : 205, 33}, 18, white,
         Canvas::left, true);
  if (!count.empty())
    c.text(count, {242, 0, 65, 33}, 15, sky, Canvas::right, true);
  if (m.kind != DialogKind::osk)
    c.rect({11, 32, 298, 1}, border);
}

void button(Canvas c, Rect r, std::string_view label, bool active,
            std::string_view key = {}, bool enabled = true,
            bool pressed = false, bool destructive = false) {
  const auto fill = active && enabled ? (destructive ? red : blue)
                    : pressed         ? border
                                      : panel;
  c.rect(r, active && enabled ? (destructive ? 0xff8590U : focus) : border, 7);
  c.rect({r.x + 1, r.y + 1, r.w - 2, r.h - 2},
         pressed && active && enabled ? (destructive ? 0xa82a35 : 0x005aab)
                                      : fill,
         6);
  const Color ink = !enabled ? 0x637185 : active ? white : 0xcad3e0;
  if (!key.empty()) {
    const auto text = characters(label);
    int size = 16;
    while (size > 13 && Canvas::font().width(text, size) > r.w - 37)
      --size;
    const auto len = Canvas::font().width(text, size);
    const int x = r.x + std::max(7, (r.w - len - 27) / 2);
    c.rect({x, r.y + 8, 19, 19}, ink, 10);
    c.text(key, {x, r.y + 7, 19, 20}, 15, fill, Canvas::center, true);
    c.text(text, {x + 25, r.y, r.x + r.w - x - 30, r.h}, size, ink,
           Canvas::left, true);
  } else {
    c.text(label, r, 16, ink, Canvas::center, true);
  }
}

void actions(Canvas c, const TouchDialog &ui) {
  const auto &m = ui.model();
  button(c, layout::back, m.cancel_label, false,
         m.confirm_with_cross ? "A" : "B", true, ui.pressing_back());
  button(c, layout::accept, m.accept_label, true,
         m.confirm_with_cross ? "B" : "A", ui.selectable(),
         ui.pressing_accept(), m.kind == DialogKind::savedata_delete);
}

std::string count_label(std::size_t current, std::size_t total) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%zu / %zu", current, total);
  return buffer;
}

const Thumbnail &thumbnail(const DialogModel &m, std::size_t slot) {
  const auto &item = m.items[slot];
  auto &thumb = thumbnails[slot % thumbnails.size()];
  if (thumb.slot == slot)
    return thumb;
  thumb = {};
  thumb.slot = slot;
  if (item.empty)
    return thumb;
  const auto r = layout::card;
  const auto image = [&](const char *name, const auto &bytes, int w, int h) {
    return item.load_image ? Artwork::fit(item.load_image(name), w, h)
                           : Artwork::fit(bytes, w, h);
  };
  thumb.cover = image("PIC1.PNG", item.preview_png, r.w - 6, r.h - 6);
  if (thumb.cover)
    thumb.badge = image("ICON0.PNG", item.icon_png, 41, 23);
  else
    thumb.cover = image("ICON0.PNG", item.icon_png, r.w - 6, r.h - 6);
  return thumb;
}

void card(Canvas c, const DialogModel &m, std::size_t index, int offset) {
  const auto &item = m.items[index];
  const auto &thumb = thumbnail(m, index);
  const auto distance = std::min(layout::stride, std::abs(offset));
  const auto scale = [=](int n) {
    return n - n * distance / (layout::stride * 8);
  };
  const int w = scale(layout::card.w), h = scale(layout::card.h);
  const int x = 160 + offset - w / 2, y = 88 - h / 2;
  const bool selected = distance < layout::stride / 2;
  if (selected)
    c.rect({x - 3, y - 3, w + 6, h + 6}, 0x073663, 11);
  c.rect({x, y, w, h}, selected ? focus : border, 8);
  c.rect({x + 2, y + 2, w - 4, h - 4}, panel, 6);
  if (thumb.cover) {
    const int iw = scale(thumb.cover.width), ih = scale(thumb.cover.height);
    c.image(thumb.cover, {x + (w - iw) / 2, y + (h - ih) / 2, iw, ih}, 5);
    if (thumb.badge) {
      const auto bw = scale(thumb.badge.width), bh = scale(thumb.badge.height);
      c.rect({x + 6, y + h - bh - 10, bw + 4, bh + 4}, background, 3, 210);
      c.image(thumb.badge, {x + 8, y + h - bh - 8, bw, bh}, 2);
    }
  } else {
    const int cx = x + w / 2;
    if (item.empty) {
      c.rect({cx - 10, y + h / 2 - 1, 21, 3}, selected ? sky : muted, 1);
      c.rect({cx - 1, y + h / 2 - 10, 3, 21}, selected ? sky : muted, 1);
    } else {
      c.text(item.title, {x + 8, y, w - 16, h}, 16, white, Canvas::center,
             true);
    }
  }
  if (distance)
    c.rect({x, y, w, h}, background, 8, distance * 162 / layout::stride);
}

std::string_view checkpoint(const DialogItem &item) {
  return item.subtitle.empty() ? item.title : item.subtitle;
}

void saves(Canvas c, const TouchDialog &ui) {
  const auto &m = ui.model();
  const auto index = m.selected_item, count = m.items.size();
  heading(c, m, count_label(count ? index + 1 : 0, count));
  if (count) {
    for (int i = -2; i <= 2; ++i) {
      const int slot = static_cast<int>(index) + i;
      const int offset = i * layout::stride + ui.slide();
      if (slot >= 0 && static_cast<std::size_t>(slot) < count &&
          std::abs(offset) < 246)
        card(c, m, slot, offset);
    }
    if (index > 0)
      chevron(c, 27, 88, -1, white);
    if (index + 1 < count)
      chevron(c, 290, 88, 1, white);

    const auto &item = m.items[index];
    c.text(checkpoint(item), {8, 140, 304, 21}, 18, white, Canvas::center,
           true);
    std::string metadata = item.timestamp;
    if (!metadata.empty() && !item.size.empty())
      metadata += "   ·   ";
    metadata += item.size;
    auto detail = item.detail.substr(0, item.detail.find_first_of("\r\n"));
    // Some games put the percent sign before a label and the number at
    // the end. Move the number next to the sign for the compact caption.
    const auto colon = detail.find_last_of(':');
    if (detail.starts_with("% ") && colon != std::string::npos) {
      const auto number = detail.find_first_not_of(' ', colon + 1);
      if (number != std::string::npos &&
          detail.find_first_not_of("0123456789", number) == std::string::npos)
        detail = detail.substr(number) +
                 detail.substr(0, detail.find_last_not_of(' ', colon - 1) + 1);
    }
    if (!item.empty && !detail.empty())
      c.text(detail, {10, 161, 300, 16}, 15, sky);
    if (!metadata.empty())
      c.text(metadata, {8, detail.empty() ? 165 : 178, 304, 15}, 14, muted);
  } else {
    c.text(m.message, {10, 80, 300, 40}, 20, muted);
  }
  actions(c, ui);
}

void message(Canvas c, TouchDialog &ui) {
  const auto &m = ui.model();
  if (ui.confirming()) {
    heading(c, m, count_label(m.selected_item + 1, m.items.size()));
    const auto &item = m.items[m.selected_item];
    const auto &art = thumbnail(m, m.selected_item).cover;
    const auto &action =
        m.kind == DialogKind::savedata_delete ? m.title : m.yes_label;
    c.text(action + "?", {12, art ? 36 : 57, 296, 30}, 21, 0xff9fa7,
           Canvas::center, true);
    if (art) {
      const auto h = std::clamp(art.height * 140 / art.width, 1, 60);
      const auto w = std::clamp(art.width * h / art.height, 1, 140);
      c.image(art, {160 - w / 2, 100 - h / 2, w, h}, 5);
    }
    c.text(checkpoint(item), {12, art ? 137 : 100, 296, 22}, 18, white,
           Canvas::center, true);
    c.text(item.timestamp.empty() ? item.size : item.timestamp,
           {12, art ? 161 : 127, 296, 20}, 15, muted);
  } else {
    constexpr int per_page = 6;
    auto lines = Canvas::wrap(
        m.message + (m.detail.empty() ? "" : "\n" + m.detail), 270, 17);
    const int pages =
        std::max(1, (static_cast<int>(lines.size()) + per_page - 1) / per_page);
    ui.set_pages(pages);
    heading(c, m, pages > 1 ? count_label(ui.page() + 1, pages) : "");
    const int start = per_page * ui.page();
    const int count =
        std::min(per_page, static_cast<int>(lines.size()) - start);
    const bool error =
        m.message.starts_with("Error") || m.message.starts_with("0x8");
    c.rect({10, 43, 300, 144}, error ? 0x301722 : 0x10161f, 9);
    for (int i = 0; i < count; ++i)
      c.text(lines[start + i], {25, 115 - count * 11 + i * 22, 270, 22}, 17,
             error ? 0xffbdbd : white);
    if (ui.page())
      chevron(c, 15, 115, -1, sky);
    if (ui.page() + 1 < pages)
      chevron(c, 302, 115, 1, sky);
  }

  if (!m.yes_no && !ui.confirming()) {
    actions(c, ui);
    return;
  }
  const auto confirm = m.confirm_with_cross ? "B" : "A";
  button(c, layout::yes, m.yes_label, ui.affirmative(),
         ui.affirmative() ? confirm : "", true, false, ui.confirming());
  button(c, layout::no, ui.confirming() ? m.cancel_label : m.no_label,
         !ui.affirmative(), ui.affirmative() ? "" : confirm);
}

void keyboard(Canvas c, const TouchDialog &ui) {
  const auto &m = ui.model();
  const auto index = ui.selected_field();
  const bool multiple = m.fields.size() > 1;
  heading(c, m, multiple ? count_label(index + 1, m.fields.size()) : "");
  if (m.fields.empty()) {
    actions(c, ui);
    return;
  }
  const auto &field = m.fields[index];
  const auto r = layout::field;
  c.rect(r, border, 6);
  c.rect({r.x + 1, r.y + 1, r.w - 2, r.h - 2}, panel, 5);
  auto value = characters(ui.text());
  std::u32string_view visible(value);
  int w = Canvas::font().width(visible, 17);
  while (w > (multiple ? 255 : 275) && !visible.empty()) {
    w -= Canvas::font().glyph(visible.front(), 17).advance;
    visible.remove_prefix(1);
  }
  if (visible.empty())
    c.text(field.label, {22, 31, 254, 32}, 16, muted, Canvas::left);
  else
    c.text(visible, {18, 31, 278, 32}, 17, white, Canvas::left);
  c.rect({19 + w, 39, 2, 16}, sky);
  if (multiple)
    chevron(c, 293, 47, 1, sky);

  for (int i = 0; i < 40; ++i) {
    const auto box = layout::key(i);
    const bool selected = i == ui.selected_key();
    const bool enabled = ui.key_enabled(i);
    const auto color = enabled ? white : 0x5d6e80;
    c.rect(box, selected ? focus : border, 5);
    c.rect({box.x + 1, box.y + 1, box.w - 2, box.h - 2},
           selected ? blue : panel, 4);
    if (i == 38) {
      c.rect({box.x + 6, box.y + 16, 17, 2}, color);
      for (int x : {6, 21})
        c.rect({box.x + x, box.y + 12, 2, 5}, color);
    } else if (i == 29) {
      chevron(c, box.x + 10, box.y + 14, -1, color);
      c.rect({box.x + 8, box.y + 13, 14, 2}, color);
    } else if (i == 30) {
      c.text("↑", box, 20, ui.upper() && !selected && enabled ? sky : color,
             Canvas::center, true);
    } else if (i == 39) {
      c.text(ui.symbols() ? "Ab" : "#?", box, 15, color);
    } else {
      const char label = ui.character(i);
      c.text(std::string_view(&label, 1), box, 17, color, Canvas::center, true);
    }
  }
  button(c, layout::back, m.cancel_label, false,
         m.confirm_with_cross ? "A" : "B", true, ui.pressing_back());
  button(c, layout::accept, "START   ·   " + m.accept_label, true, {}, true,
         ui.pressing_accept());
}

} // namespace

void show_backdrop(std::span<const std::uint8_t> picture,
                   std::span<const std::uint8_t> icon) {
  backdrop.resize(Canvas::bytes);
  Canvas c{backdrop.data()};
  c.rect({0, 0, 320, 240}, background);
  auto art = Artwork::fit(picture, 320, 186);
  const bool full = bool(art);
  if (!full)
    art = Artwork::fit(icon, 208, 118);
  if (art) {
    // Fit the complete PSP artwork without stretching it to the 4:3 LCD.
    const Rect box{(320 - art.width) / 2, full ? 0 : (186 - art.height) / 2,
                   art.width, art.height};
    c.image(art, box, full ? 0 : 10);
    if (full) {
      for (int i = 0; i < std::min(16, box.h); ++i)
        c.rect({box.x, box.y + box.h - 1 - i, box.w, 1}, background, 0,
               (16 - i) * (16 - i) * 255 / 256);
    }
  }
  wordmark(c, art ? 211 : 120, art ? 104 : 212);
  auto screen = begin();
  std::memcpy(screen.buffer, c.buffer, Canvas::bytes);
  present(screen);
}

void draw_lower_screen(TouchDialog &ui) {
  auto c = begin();
  if (!ui.visible()) {
    thumbnails = {};
    if (backdrop.empty())
      return;
    std::memcpy(c.buffer, backdrop.data(), Canvas::bytes);
  } else {
    if (last_dialog != ui.model().id) {
      thumbnails = {};
      last_dialog = ui.model().id;
    }
    c.rect({0, 0, 320, 240}, background);
    if (ui.model().kind == DialogKind::osk)
      keyboard(c, ui);
    else if (ui.model().kind == DialogKind::message || ui.confirming())
      message(c, ui);
    else
      saves(c, ui);
  }
  present(c);
}

void show_status(const char *title, const char *description, bool error) {
  auto c = begin();
  c.rect({0, 0, 320, 240}, background);
  wordmark(c, 67, 151);
  c.text(title, {10, 116, 300, 24}, 20, error ? 0xff9098 : white,
         Canvas::center, true);
  c.text(description, {10, 146, 300, 20}, 16, muted);
  c.text("START   ·   Exit", {10, 197, 300, 22}, 16, sky);
  present(c);
}

} // namespace refract::host::n3ds
