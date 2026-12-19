#include "geometry.hpp"
#include "host/host.hpp"
#include "lower_screen.hpp"
#include "touch_dialog.hpp"

#include <3ds.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>

#ifdef PSPRISM_3DS_INPUT_SCRIPT
#include PSPRISM_3DS_INPUT_SCRIPT
#endif

namespace refract::host {
namespace n3ds {
void report_guest_imports();
}

namespace {
std::atomic<bool> exiting{};
std::mutex display_mutex;
std::vector<std::uint8_t> frame;
bool frame_pending{};
std::unordered_map<std::uint32_t, std::vector<std::uint8_t>> cpu_snapshots;
std::atomic<std::uint32_t> buttons{};
std::atomic<std::uint32_t> analog{0x8080};

void draw_frame() {
  const bool rendered = n3ds::draw_geometry();
  std::lock_guard lock(display_mutex);
  if (!rendered && frame_pending) {
    auto *top = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, nullptr, nullptr);
    std::memcpy(top, frame.data(), frame.size());
    GSPGPU_FlushDataCache(top, frame.size());
    gfxScreenSwapBuffers(GFX_TOP, false);
  }
  frame_pending = false;
}

struct DisplayWorker {
  LightEvent ready;
  std::atomic<bool> stop{};

  static void run(void *arg) {
    auto &worker = *static_cast<DisplayWorker *>(arg);
    for (;;) {
      LightEvent_Wait(&worker.ready);
      if (worker.stop.load())
        break;
      draw_frame();
    }
  }
};

std::mutex dialog_mutex;
n3ds::TouchDialog dialog;
#ifdef PSPRISM_3DS_INPUT_SCRIPT
std::optional<DialogResult> scripted_result;
#endif

bool update_dialog(unsigned held, std::optional<n3ds::Point> touch) {
  std::lock_guard lock(dialog_mutex);
  const auto now =
      dialog.visible() ? static_cast<std::uint32_t>(osGetTime()) : 0U;
  const bool consumed = dialog.update(held, touch, now);
  if (dialog.repaint(now))
    n3ds::draw_lower_screen(dialog);
  return consumed;
}

std::uint32_t color(const std::uint8_t *pixel, std::uint32_t format) {
  if (format == 3)
    return unsigned(pixel[0]) | (unsigned(pixel[1]) << 8) |
           (unsigned(pixel[2]) << 16);
  const unsigned value = pixel[0] | (unsigned(pixel[1]) << 8);
  const auto expand = [](unsigned n, unsigned bits) {
    return n * 255 / ((1 << bits) - 1);
  };
  if (format == 0)
    return expand(value & 31, 5) | (expand((value >> 5) & 63, 6) << 8) |
           (expand((value >> 11) & 31, 5) << 16);
  if (format == 1)
    return expand(value & 31, 5) | (expand((value >> 5) & 31, 5) << 8) |
           (expand((value >> 10) & 31, 5) << 16);
  return expand(value & 15, 4) | (expand((value >> 4) & 15, 4) << 8) |
         (expand((value >> 8) & 15, 4) << 16);
}

void scan_input() {
  hidScanInput();
  const auto held = hidKeysHeld();
  constexpr std::pair<unsigned, unsigned> mapping[] = {
      {KEY_SELECT, 0x000001}, {KEY_START, 0x000008}, {KEY_DUP, 0x000010},
      {KEY_DRIGHT, 0x000020}, {KEY_DDOWN, 0x000040}, {KEY_DLEFT, 0x000080},
      {KEY_L, 0x000100},      {KEY_R, 0x000200},     {KEY_X, 0x001000},
      {KEY_A, 0x002000},      {KEY_B, 0x004000},     {KEY_Y, 0x008000},
  };
  std::uint32_t result = 0;
  for (auto [key, psp] : mapping)
    if (held & key)
      result |= psp;
  std::optional<n3ds::Point> touch;
  if (held & KEY_TOUCH) {
    touchPosition position{};
    hidTouchRead(&position);
    touch = n3ds::Point{position.px, position.py};
  }
  if (update_dialog(result, touch)) {
    buttons.store(0);
    analog.store(0x8080);
    return;
  }
  buttons.store(result);
  circlePosition stick{};
  hidCircleRead(&stick);
  analog.store(std::clamp(128 + stick.dx * 128 / 156, 0, 255) |
               (std::clamp(128 - stick.dy * 128 / 156, 0, 255) << 8));
}
} // namespace

void initialize_frontend() {
  if (!n3ds::initialize_geometry())
    std::fprintf(stderr, "PICA200 initialization failed\n");
}
void set_verbose_logging(bool) {}
void request_frontend_exit() { exiting.store(true); }

void run_event_loop() {
  // Only the display worker uses Citro3D while it is running. Homebrew
  // loaders without access to the extra New 3DS core use the inline path.
  DisplayWorker worker;
  LightEvent_Init(&worker.ready, RESET_ONESHOT);
  auto display =
      threadCreate(DisplayWorker::run, &worker, 192 * 1024, 0x30, 2, false);
  std::fprintf(stderr, "[psprism:display] renderer=%s\n",
               display ? "core2" : "inline");
  while (!exiting.load() && aptMainLoop()) {
    scan_input();
    n3ds::report_guest_imports();
    if ((hidKeysHeld() & (KEY_START | KEY_SELECT)) == (KEY_START | KEY_SELECT))
      break;
    if (display)
      LightEvent_Signal(&worker.ready);
    else
      draw_frame();
    gspWaitForVBlank();
  }
  if (display) {
    worker.stop.store(true);
    LightEvent_Signal(&worker.ready);
    threadJoin(display, UINT64_MAX);
    threadFree(display);
  }
  n3ds::shutdown_geometry();
}

void present_frame(const std::uint8_t *pixels, std::uint32_t stride,
                   std::uint32_t width, std::uint32_t height,
                   std::uint32_t format, std::uint32_t address) {
  if (!pixels || format > 3 || !width || !height || stride < width)
    return;
#ifdef PSPRISM_3DS_INPUT_SCRIPT
  test_input::advance();
#endif
  // A completed GE frame already owns this flip. Only consume one matching
  // flip, so video and subsequent CPU-only frames still use their pixels.
  if (n3ds::consume_display_target(address, stride, format)) {
    std::lock_guard lock(display_mutex);
    cpu_snapshots.erase(address & 0x1fffffffU);
    frame_pending = false;
    return;
  }
  constexpr unsigned screen_width = 400, screen_height = 240;
  constexpr unsigned image_height = 226, margin = 7;
  const unsigned pixel_size = format == 3 ? 4 : 2;
  std::lock_guard lock(display_mutex);
  const auto size = (std::size_t(height - 1) * stride + width) * pixel_size;
  auto &previous = cpu_snapshots[address & 0x1fffffff];
  if (previous.size() == size &&
      std::memcmp(previous.data(), pixels, size) == 0)
    return;
  previous.assign(pixels, pixels + size);
  frame.resize(screen_width * screen_height * 3);
  frame_pending = true;
  for (unsigned x = 0; x < screen_width; ++x) {
    for (unsigned y = 0; y < image_height; ++y) {
      const auto input =
          (y * height / image_height * stride + x * width / screen_width);
      const auto c = color(pixels + input * pixel_size, format);
      auto *out = frame.data() +
                  (x * screen_height + screen_height - 1 - y - margin) * 3;
      out[0] = c >> 16;
      out[1] = c >> 8;
      out[2] = c;
    }
  }
}

ControllerState controller_state() {
#ifdef PSPRISM_3DS_INPUT_SCRIPT
  if (const auto scripted = test_input::controller())
    return *scripted;
#endif
  const auto value = analog.load();
  return {buttons.load(), std::uint8_t(value), std::uint8_t(value >> 8)};
}

void present_dialog(DialogModel model) {
  std::lock_guard lock(dialog_mutex);
  buttons.store(0);
  analog.store(0x8080);
#ifdef PSPRISM_3DS_INPUT_SCRIPT
  scripted_result.reset();
  if (model.kind == DialogKind::savedata_load) {
    if (const auto slot = test_input::load_slot(model)) {
      scripted_result = DialogResult{.id = model.id, .selected_item = *slot};
      return;
    }
  }
#endif
  dialog.present(std::move(model));
}
std::optional<DialogResult> poll_dialog_result(std::uint64_t id) {
  std::lock_guard lock(dialog_mutex);
#ifdef PSPRISM_3DS_INPUT_SCRIPT
  if (scripted_result && scripted_result->id == id)
    return std::exchange(scripted_result, {});
#endif
  return dialog.take(id);
}
void dismiss_dialog(std::uint64_t id) {
  std::lock_guard lock(dialog_mutex);
#ifdef PSPRISM_3DS_INPUT_SCRIPT
  if (scripted_result && scripted_result->id == id)
    scripted_result.reset();
#endif
  dialog.dismiss(id);
}
bool dialog_visible() {
  std::lock_guard lock(dialog_mutex);
  return dialog.visible();
}
} // namespace refract::host
