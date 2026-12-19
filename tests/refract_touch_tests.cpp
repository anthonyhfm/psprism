#include "host/n3ds/artwork.hpp"
#include "host/n3ds/touch_dialog.hpp"

#include <cstdio>
#include <cstdlib>
#include <utility>

namespace {
using namespace refract::host;
using namespace refract::host::n3ds;

#define CHECK(expression)                                                      \
  do {                                                                         \
    if (!(expression)) {                                                       \
      std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expression);    \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

struct Input {
  TouchDialog ui;
  std::uint32_t ms{};

  bool scan(unsigned held = 0, std::optional<Point> touch = {},
            unsigned dt = 16) {
    ms += dt;
    return ui.update(held, touch, ms);
  }
  void press(unsigned button) {
    CHECK(scan(button));
    scan();
  }
  void drag(Point from, Point to) {
    CHECK(scan(0, from));
    CHECK(scan(0, to));
    CHECK(scan());
  }
  void tap(Point p) { drag(p, p); }
  void key(int i) {
    const auto r = layout::key(i);
    tap({r.x + r.w / 2, r.y + r.h / 2});
  }
  void open(DialogModel model) {
    model.id = 42;
    ui.present(std::move(model));
    CHECK(scan());
    CHECK(ui.repaint(ms));
    CHECK(!ui.repaint(ms));
  }
  DialogResult result() {
    CHECK(!ui.visible() && !ui.take(41));
    auto r = ui.take(42);
    CHECK(r && r->id == 42 && !ui.take(42));
    return *r;
  }
};

DialogModel slots(DialogKind kind) {
  DialogModel model;
  model.kind = kind;
  model.items.resize(4);
  model.items[1].empty = true;
  return model;
}

void carousel() {
  Input in;
  auto &ui = in.ui;
  CHECK(!in.scan() && !ui.repaint(in.ms));
  auto model = slots(DialogKind::savedata_load);
  model.selected_item = 99;
  model.id = 42;
  ui.present(model);
  CHECK(in.scan(pad::cross) && in.scan(pad::cross));
  CHECK(in.scan(0, Point{210, 216}));
  CHECK(in.scan() && ui.visible() && ui.model().selected_item == 0);
  in.press(pad::left);
  CHECK(ui.model().selected_item == 0);
  in.drag({180, 90}, {93, 93});
  CHECK(ui.model().selected_item == 1 && !ui.selectable());
  CHECK(ui.repaint(in.ms) && ui.slide() == layout::stride);
  CHECK(ui.repaint(in.ms + 90) && ui.slide() == layout::stride / 8);
  CHECK(ui.repaint(in.ms + 180) && !ui.slide() && !ui.repaint(in.ms + 200));
  in.press(pad::cross);
  in.tap({220, 216});
  CHECK(ui.visible() && !ui.take(42));
  in.tap({282, 89});
  CHECK(ui.model().selected_item == 2 && ui.selectable());
  in.drag({165, 88}, {180, 155});
  in.drag({171, 210}, {282, 210});
  CHECK(ui.visible() && ui.model().selected_item == 2);
  in.tap({158, 85});
  const auto loaded = in.result();
  CHECK(!loaded.cancelled && loaded.selected_item == 2);
  CHECK(ui.repaint(in.ms) && !ui.repaint(in.ms + 1));
  CHECK(!in.scan());

  in.open(model);
  CHECK(in.scan(pad::right) && ui.model().selected_item == 1);
  in.scan(pad::right, {}, 349);
  CHECK(ui.model().selected_item == 1);
  in.scan(pad::right, {}, 1);
  CHECK(ui.model().selected_item == 2);
  in.scan(pad::right, {}, 120);
  CHECK(ui.model().selected_item == 3);
  in.scan();
  in.press(pad::down);
  CHECK(ui.model().selected_item == 3);
  in.press(pad::up);
  in.drag({85, 96}, {166, 90});
  in.tap({20, 90});
  CHECK(ui.model().selected_item == 0);
  CHECK(in.scan(pad::cross) && !ui.visible());
  CHECK(in.scan(pad::cross)); // No bleed-through to the guest.
  CHECK(!in.scan() && !in.scan(pad::cross));
  CHECK(!in.result().cancelled);

  model.items.clear();
  in.open(model);
  in.press(pad::cross);
  CHECK(ui.visible() && !ui.selectable());
  ui.dismiss(41);
  CHECK(ui.visible());
  ui.dismiss(42);
  CHECK(!ui.visible() && !ui.take(42) && ui.repaint(in.ms));

  // A new utility may become visible while a previous tap is still held.
  model.items.resize(1);
  ui.present(model);
  CHECK(in.scan(0, Point{200, 217}));
  CHECK(in.scan() && ui.visible());
  in.tap({200, 217});
  ui.dismiss(42);
  CHECK(!ui.take(42));
}

void destructive_actions() {
  Input in;
  auto &ui = in.ui;
  for (const auto kind :
       {DialogKind::savedata_save, DialogKind::savedata_delete}) {
    auto model = slots(kind);
    model.selected_item = 2;
    in.open(model);
    for (int x : {layout::accept.x, layout::accept.x + layout::accept.w - 1}) {
      in.tap({x, 218});
      CHECK(ui.confirming() && !ui.affirmative());
      in.tap({x, 218});
      CHECK(ui.visible() && !ui.confirming() && !ui.take(42));
    }
    in.press(pad::cross);
    in.press(pad::right);
    CHECK(ui.confirming() && !ui.affirmative());
    in.press(pad::cross);
    CHECK(!ui.confirming() && ui.visible());
    in.tap({160, 82});
    in.press(pad::circle);
    CHECK(ui.visible() && !ui.confirming());
    in.press(pad::circle);
    CHECK(in.result().cancelled);
    in.open(model);
    in.press(pad::cross);
    in.press(pad::left);
    CHECK(ui.affirmative() && ui.model().selected_item == 2);
    in.press(pad::cross);
    auto r = in.result();
    CHECK(r.affirmative && !r.cancelled && r.selected_item == 2);
    in.open(model);
    in.tap({210, 215});
    in.tap({50, 215});
    CHECK(!in.result().cancelled);
  }
  in.open(slots(DialogKind::savedata_delete));
  in.press(pad::right);
  in.press(pad::cross);
  CHECK(!ui.selectable() && !ui.confirming());
  in.tap({40, 211});
  CHECK(in.result().cancelled);
  in.open(slots(DialogKind::savedata_save));
  in.press(pad::right);
  in.tap({200, 202});
  CHECK(in.result().selected_item == 1);
}

void messages() {
  DialogModel m;
  m.yes_no = m.default_no = true;
  m.confirm_with_cross = false;
  Input in;
  in.open(m);
  in.ui.set_pages(2);
  in.tap({280, 110});
  in.press(pad::down);
  CHECK(in.ui.page() == 1 && !in.ui.affirmative());
  in.press(pad::up);
  CHECK(in.ui.page() == 0);
  in.press(pad::circle);
  auto r = in.result();
  CHECK(!r.cancelled && !r.affirmative);
  in.open(m);
  in.tap({60, 211});
  CHECK(in.result().affirmative);
  in.open(m);
  in.press(pad::cross);
  CHECK(in.result().cancelled);
  m.yes_no = false;
  in.open(m);
  in.ui.set_pages(3);
  in.drag({272, 130}, {62, 128});
  in.press(pad::right);
  CHECK(in.ui.page() == 2);
  in.tap({210, 219});
  CHECK(!in.result().cancelled);
}

void keyboard() {
  Input in;
  auto &ui = in.ui;
  DialogModel model;
  model.kind = DialogKind::osk;
  model.fields = {
      {"Name", u"A\U0001F642", 4, 0}, {"PIN", u"", 2, 1}, {"Tag", u"", 5, 4}};
  in.open(model);
  in.press(pad::square);
  CHECK(ui.text() == u"A");
  in.press(pad::triangle);
  in.press(pad::cross);
  CHECK(ui.text() == u"Aq");
  in.key(39);
  CHECK(ui.symbols());
  in.key(10);
  in.key(38);
  in.key(0);
  CHECK(ui.text() == u"Aq! ");
  in.key(29);
  CHECK(ui.text() == u"Aq!");
  in.tap({295, 44});
  CHECK(ui.selected_field() == 1 && !ui.key_enabled(10) && ui.key_enabled(0));
  in.key(10);
  in.key(0);
  in.key(1);
  in.key(2);
  CHECK(ui.text() == u"12");
  in.press(pad::r);
  CHECK(ui.selected_field() == 2 && !ui.upper() && !ui.key_enabled(0));
  in.press(pad::triangle);
  in.key(20);
  in.press(pad::right);
  in.press(pad::cross);
  CHECK(ui.text() == u"as");
  in.press(pad::l);
  CHECK(ui.text() == u"12");
  in.press(pad::start);
  auto result = in.result();
  CHECK(!result.cancelled && result.field_text.size() == 3);
  CHECK(result.field_text[0] == u"Aq!" && result.field_text[1] == u"12" &&
        result.field_text[2] == u"as");
  in.open(model);
  in.key(29);
  in.tap({20, 210});
  result = in.result();
  CHECK(result.cancelled && result.field_text[0] == model.fields[0].text);

  model.fields = {{"Tag", u"", 1, 8}};
  model.confirm_with_cross = false;
  in.open(model);
  in.press(pad::circle);
  in.key(13);
  CHECK(ui.text() == u"Q");
  in.tap({210, 218});
  CHECK(in.result().field_text[0] == u"Q");
}

void artwork() {
  // A 2x1 RGBA PNG with opaque red next to transparent green.
  constexpr std::uint8_t png[] = {
      137, 80,  78,  71, 13, 10, 26, 10, 0,   0,  0,   13,  73,  72,  68,
      82,  0,   0,   0,  2,  0,  0,  0,  1,   8,  6,   0,   0,   0,   244,
      34,  127, 138, 0,  0,  0,  15, 73, 68,  65, 84,  120, 156, 99,  248,
      207, 192, 240, 31, 8,  25, 0,  15, 249, 2,  254, 45,  71,  129, 244,
      0,   0,   0,   0,  73, 69, 78, 68, 174, 66, 96,  130};
  const auto icon = Artwork::fit(png, 1, 1);
  CHECK(icon && icon.pixels[0] == 0x80ff0000U);
  const auto big = Artwork::fit(png, 320, 240);
  CHECK(big && big.width == 320 && big.height == 160);
  CHECK(big.pixels.front() == 0xffff0000U && !big.pixels.back());
  CHECK((big.pixels[160] & 0x00ffffffU) == 0x00ff0000U);
  CHECK(!Artwork::fit({}, 64, 64));
  CHECK(!Artwork::fit(png, 0, 64));
  CHECK(!Artwork::fit(png, 321, 240));
  CHECK(!Artwork::fit(std::span(png).first(15), 64, 64));
}
} // namespace

int main() {
  carousel();
  destructive_actions();
  messages();
  keyboard();
  artwork();
}
