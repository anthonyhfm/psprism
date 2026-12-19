#pragma once

#include "host/host.hpp"
#include <string_view>

namespace refract::host::n3ds {

// PSP button masks. The 3DS frontend maps physical keys once for both the
// utility dialogs and the game.
namespace pad {
constexpr unsigned start = 0x8, up = 0x10, right = 0x20, down = 0x40,
                   left = 0x80;
constexpr unsigned l = 0x100, r = 0x200, triangle = 0x1000, circle = 0x2000,
                   cross = 0x4000, square = 0x8000;
} // namespace pad

struct Point {
  int x{}, y{};
};
struct Rect {
  int x, y, w, h;
  bool contains(Point p) const {
    return p.x >= x && p.x < x + w && p.y >= y && p.y < y + h;
  }
};

// The painter and the stylus hit tests always use the same coordinates.
namespace layout {
// A double tap on a save action must never also confirm an overwrite.
constexpr Rect back{10, 198, 138, 35}, accept{156, 198, 154, 35};
constexpr Rect yes = back, no = accept;
constexpr Rect card{74, 40, 172, 96}, field{9, 31, 302, 32};
constexpr int stride = 188;
constexpr Rect key(int i) {
  return {6 + (i % 10) * 31, 69 + (i / 10) * 31, 29, 28};
}
} // namespace layout

// One dialog at a time, with an explicit release between the guest's button
// press that opens a utility and the first action inside it.
class TouchDialog {
public:
  void present(DialogModel model);
  void dismiss(std::uint64_t id);
  std::optional<DialogResult> take(std::uint64_t id);
  bool visible() const { return model_.has_value(); }
  const DialogModel &model() const { return *model_; }
  bool update(unsigned held, std::optional<Point> touch, std::uint32_t ms);
  bool repaint(std::uint32_t ms);
  bool confirming() const { return confirming_; }
  bool affirmative() const { return affirmative_; }
  bool selectable() const;
  int slide() const { return slide_; }
  int page() const { return page_; }
  void set_pages(int count) { pages_ = std::max(1, count); }
  int selected_key() const { return key_; }
  std::size_t selected_field() const { return field_; }
  const std::u16string &text() const { return edits_[field_]; }
  char character(int key) const;
  bool key_enabled(int key) const;
  bool upper() const { return upper_; }
  bool symbols() const { return symbols_; }
  bool pressing_back() const;
  bool pressing_accept() const;

private:
  enum Action : int {
    none,
    back,
    accept,
    yes,
    no,
    previous,
    next,
    next_field,
    first_key
  };
  Action hit(Point p) const;
  void activate(Action action, std::uint32_t ms);
  void navigate(int direction, std::uint32_t ms);
  void change_field(int direction);
  void type(int key);
  void finish(bool cancelled);
  void cancel();
  void confirm();
  std::optional<DialogModel> model_;
  std::optional<DialogResult> result_;
  bool armed_{}, wait_release_{}, dirty_{}, confirming_{}, affirmative_{};
  unsigned last_buttons_{};
  std::optional<Point> origin_;
  Point last_touch_{};
  Action pressed_{none};
  int slide_{}, start_offset_{}, page_{}, pages_{1};
  std::uint32_t started_{}, repeated_{};
  std::vector<std::u16string> edits_;
  std::size_t field_{};
  int key_{};
  bool upper_{}, symbols_{};
};

} // namespace refract::host::n3ds
