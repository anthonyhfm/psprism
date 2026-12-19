#include "touch_dialog.hpp"

#include <cstdlib>
#include <utility>

namespace refract::host::n3ds {
namespace {
constexpr int erase_key = 29, shift_key = 30, space_key = 38, symbol_key = 39;
constexpr unsigned directions = pad::up | pad::down | pad::left | pad::right;
constexpr unsigned digit = 1, symbol = 2, lower_case = 4, upper_case = 8;
constexpr std::string_view keyboard =
    "1234567890QWERTYUIOPASDFGHJKL  ZXCVBNM  ";
constexpr std::string_view punctuation =
    "1234567890!@#$%&*()-+=:;?/.,_  []{}<>~  ";
static_assert(keyboard.size() == 40 && punctuation.size() == 40);
} // namespace

void TouchDialog::present(DialogModel model) {
  *this = {};
  if (model.selected_item >= model.items.size())
    model.selected_item = 0;
  affirmative_ = !model.default_no;
  model_ = std::move(model);
  for (const auto &field : model_->fields)
    edits_.push_back(field.text);
  change_field(0);
  dirty_ = true;
}

void TouchDialog::dismiss(std::uint64_t id) {
  if (model_ && model_->id == id) {
    model_.reset();
    dirty_ = wait_release_ = true;
  }
  if (result_ && result_->id == id)
    result_.reset();
}

std::optional<DialogResult> TouchDialog::take(std::uint64_t id) {
  if (!result_ || result_->id != id)
    return {};
  return std::exchange(result_, {});
}

void TouchDialog::finish(bool cancelled) {
  if (cancelled)
    for (std::size_t i = 0; i < edits_.size(); ++i)
      edits_[i] = std::move(model_->fields[i].text);
  result_ = DialogResult{model_->id, cancelled, affirmative_,
                         model_->selected_item, std::move(edits_)};
  model_.reset();
  dirty_ = wait_release_ = true;
}

bool TouchDialog::selectable() const {
  if (!model_)
    return false;
  if (model_->kind == DialogKind::message)
    return true;
  if (model_->kind == DialogKind::osk)
    return !edits_.empty();
  return !model_->items.empty() &&
         (!model_->items[model_->selected_item].empty ||
          model_->kind == DialogKind::savedata_save);
}

void TouchDialog::cancel() {
  if (confirming_) {
    confirming_ = false;
    affirmative_ = dirty_ = true;
  } else {
    finish(true);
  }
}

void TouchDialog::confirm() {
  if (!selectable())
    return;
  if (confirming_ && !affirmative_)
    return cancel();
  if (!confirming_ && (model_->kind == DialogKind::savedata_delete ||
                       (model_->kind == DialogKind::savedata_save &&
                        !model_->items[model_->selected_item].empty))) {
    // The guest acts on the returned slot immediately. Require a second,
    // deliberate action before replacing or deleting existing data.
    confirming_ = dirty_ = true;
    affirmative_ = false;
    start_offset_ = slide_ = 0;
    return;
  }
  finish(false);
}

void TouchDialog::navigate(int direction, std::uint32_t ms) {
  if (model_->yes_no || confirming_) {
    affirmative_ = direction < 0;
  } else if (model_->kind == DialogKind::message) {
    page_ = std::clamp(page_ + direction, 0, pages_ - 1);
  } else {
    auto &index = model_->selected_item;
    if (model_->items.empty() || (direction < 0 && !index) ||
        (direction > 0 && index + 1 == model_->items.size()))
      return;
    index = direction < 0 ? index - 1 : index + 1;
    started_ = ms;
    start_offset_ = direction * layout::stride;
  }
  dirty_ = true;
}

void TouchDialog::change_field(int direction) {
  if (edits_.empty())
    return;
  const auto count = edits_.size();
  field_ = (field_ + (direction < 0 ? count - 1 : direction)) % count;
  const auto mask = model_->fields[field_].input_type & 15U;
  upper_ = !mask || (mask & upper_case);
  symbols_ = (mask & symbol) && !(mask & (lower_case | upper_case));
  key_ = key_enabled(10) ? 10 : key_enabled(0) ? 0 : erase_key;
  dirty_ = true;
}

char TouchDialog::character(int key) const {
  auto ch = (symbols_ ? punctuation : keyboard)[key];
  if (!upper_ && ch >= 'A' && ch <= 'Z')
    ch += 'a' - 'A';
  return ch;
}

bool TouchDialog::key_enabled(int key) const {
  if (edits_.empty())
    return false;
  const auto type = model_->fields[field_].input_type;
  const auto mask = type & 15U;
  if (!type || key == erase_key)
    return true;
  if (!mask)
    return (type & 0x80000U) != 0; // URL
  if (key == shift_key)
    return !symbols_ && (mask & upper_case) && (mask & lower_case);
  if (key == symbol_key)
    return (mask & symbol) && (mask & (upper_case | lower_case));
  if (key == space_key)
    return mask & symbol;
  if (key < 10)
    return mask & digit;
  return mask & (symbols_ ? symbol : upper_ ? upper_case : lower_case);
}

void TouchDialog::type(int key) {
  if (!key_enabled(key))
    return;
  auto &value = edits_[field_];
  const auto limit = model_->fields[field_].limit;
  if (key == shift_key) {
    upper_ = !upper_;
  } else if (key == symbol_key) {
    symbols_ = !symbols_;
  } else if (key == erase_key) {
    if (!value.empty()) {
      const auto last = value.back();
      value.pop_back();
      if (last >= 0xdc00 && last <= 0xdfff && !value.empty() &&
          value.back() >= 0xd800 && value.back() <= 0xdbff)
        value.pop_back();
    }
  } else if (value.size() < (limit ? limit : 4096U)) {
    value.push_back(character(key));
  }
  dirty_ = true;
}

TouchDialog::Action TouchDialog::hit(Point point) const {
  if (model_->yes_no || confirming_) {
    if (layout::yes.contains(point))
      return yes;
    if (layout::no.contains(point))
      return no;
  } else {
    if (layout::back.contains(point))
      return back;
    if (layout::accept.contains(point))
      return accept;
  }
  if (model_->kind == DialogKind::osk) {
    if (layout::field.contains(point))
      return next_field;
    for (int i = 0; i < 40; ++i)
      if (layout::key(i).contains(point))
        return static_cast<Action>(first_key + i);
  } else if (model_->kind == DialogKind::message) {
    if (pages_ > 1 && point.y >= 32 && point.y < 190)
      return point.x < 160 ? previous : next;
  } else if (!confirming_ && point.y >= 35 && point.y < 142) {
    if (point.x < layout::card.x)
      return previous;
    if (point.x >= layout::card.x + layout::card.w)
      return next;
    if (layout::card.contains(point))
      return accept;
  }
  return none;
}

void TouchDialog::activate(Action action, std::uint32_t ms) {
  if (action >= first_key) {
    key_ = action - first_key;
    type(key_);
  } else if (action == next_field) {
    change_field(1);
  } else if (action == back) {
    cancel();
  } else if (action == accept) {
    confirm();
  } else if (action == yes || action == no) {
    affirmative_ = action == yes;
    confirm();
  } else if (action == previous || action == next) {
    const int direction = action == previous ? -1 : 1;
    if (model_->kind == DialogKind::message) {
      page_ = std::clamp(page_ + direction, 0, pages_ - 1);
      dirty_ = true;
    } else {
      navigate(direction, ms);
    }
  }
}

bool TouchDialog::pressing_back() const { return pressed_ == back; }
bool TouchDialog::pressing_accept() const { return pressed_ == accept; }

bool TouchDialog::update(unsigned held, std::optional<Point> touch,
                         std::uint32_t ms) {
  if (!model_) {
    if (!held && !touch)
      wait_release_ = false;
    return wait_release_;
  }
  if (!armed_) {
    armed_ = !held && !touch;
    return true;
  }
  auto down = held & ~last_buttons_;
  last_buttons_ = held;
  if (touch) {
    if (!origin_) {
      origin_ = touch;
      pressed_ = hit(*touch);
      if (pressed_ >= first_key)
        key_ = pressed_ - first_key;
      dirty_ = true;
    }
    last_touch_ = *touch;
    return true;
  }
  if (origin_) {
    auto action = std::exchange(pressed_, none);
    const int dx = last_touch_.x - origin_->x;
    const int dy = last_touch_.y - origin_->y;
    if (model_->kind != DialogKind::osk && !confirming_ && origin_->y >= 32 &&
        origin_->y < 190 && std::abs(dx) >= 30 && std::abs(dx) > std::abs(dy)) {
      action = dx < 0 ? next : previous;
    } else if (action != hit(last_touch_) || std::abs(dy) > 24 ||
               std::abs(dx) > 24) {
      action = none;
    }
    origin_.reset();
    dirty_ = true;
    activate(action, ms);
    return true;
  }

  const unsigned confirm_button =
      model_->confirm_with_cross ? pad::cross : pad::circle;
  const unsigned cancel_button =
      model_->confirm_with_cross ? pad::circle : pad::cross;
  if (down & cancel_button) {
    cancel();
    return true;
  }
  if (down & directions)
    repeated_ = ms + 350;
  else if ((held & directions) && std::int32_t(ms - repeated_) >= 0 &&
           !model_->yes_no && !confirming_) {
    down |= held & directions;
    repeated_ = ms + 120;
  }
  if (model_->kind == DialogKind::osk) {
    const auto old = key_;
    if ((down & pad::left) && key_ % 10 != 0)
      --key_;
    if ((down & pad::right) && key_ % 10 != 9)
      ++key_;
    if ((down & pad::up) && key_ >= 10)
      key_ -= 10;
    if ((down & pad::down) && key_ < 30)
      key_ += 10;
    dirty_ |= old != key_;
    if (down & pad::l)
      change_field(-1);
    if (down & pad::r)
      change_field(1);
    if (down & pad::triangle)
      type(shift_key);
    if (down & pad::square)
      type(erase_key);
    if (down & confirm_button)
      type(key_);
    if (down & pad::start)
      confirm();
  } else if (down & (pad::up | pad::down) &&
             model_->kind == DialogKind::message) {
    activate((down & pad::up) ? previous : next, ms);
  } else if (down & directions) {
    navigate((down & (pad::left | pad::up)) ? -1 : 1, ms);
  } else if (down & confirm_button) {
    confirm();
  }
  return true;
}

bool TouchDialog::repaint(std::uint32_t ms) {
  if (model_ && start_offset_) {
    // Match the desktop carousel's short cubic slide, independent of FPS.
    const int t = 180 - std::min<std::uint32_t>(ms - started_, 180);
    const int offset = (start_offset_ * t * t * t) / (180 * 180 * 180);
    dirty_ |= slide_ != offset;
    slide_ = offset;
    if (!offset)
      start_offset_ = 0;
  }
  return std::exchange(dirty_, false);
}
} // namespace refract::host::n3ds
