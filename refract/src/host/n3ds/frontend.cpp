#include "geometry.hpp"
#include "host/host.hpp"

#include <3ds.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>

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
std::optional<DialogModel> dialog;
std::optional<DialogResult> dialog_result;
bool dialog_drawn{};

bool update_dialog(std::uint32_t keys) {
  std::lock_guard lock(dialog_mutex);
  if (!dialog) {
    if (dialog_drawn) {
      consoleClear();
      dialog_drawn = false;
    }
    return false;
  }
  auto &model = *dialog;
  bool redraw = !dialog_drawn;
  if (!model.items.empty()) {
    if ((keys & KEY_DUP) && model.selected_item > 0) {
      --model.selected_item;
      redraw = true;
    }
    if ((keys & KEY_DDOWN) && model.selected_item + 1 < model.items.size()) {
      ++model.selected_item;
      redraw = true;
    }
  }
  if (model.yes_no && (keys & (KEY_DLEFT | KEY_DRIGHT))) {
    model.default_no = !model.default_no;
    redraw = true;
  }
  const auto confirm = model.confirm_with_cross ? KEY_B : KEY_A;
  const auto cancel = model.confirm_with_cross ? KEY_A : KEY_B;
  if (keys & (confirm | cancel)) {
    dialog_result =
        DialogResult{.id = model.id,
                     .cancelled = bool(keys & cancel),
                     .affirmative = !model.yes_no || !model.default_no,
                     .selected_item = model.selected_item,
                     .field_text = {}};
    dialog.reset();
    consoleClear();
    dialog_drawn = false;
    return true;
  }
  if (redraw) {
    consoleClear();
    std::printf("%s\n\n%s\n%s\n", model.title.c_str(), model.message.c_str(),
                model.detail.c_str());
    if (!model.items.empty()) {
      const auto first = model.selected_item > 2 ? model.selected_item - 2 : 0;
      const auto last = std::min(first + 5, model.items.size());
      for (auto index = first; index < last; ++index)
        std::printf("%c %.33s\n", index == model.selected_item ? '>' : ' ',
                    model.items[index].title.c_str());
    }
    if (model.yes_no)
      std::printf("  %c %s    %c %s\n", model.default_no ? ' ' : '>',
                  model.yes_label.c_str(), model.default_no ? '>' : ' ',
                  model.no_label.c_str());
    std::printf("\n%c Confirm  %c Back\n", confirm == KEY_A ? 'A' : 'B',
                cancel == KEY_A ? 'A' : 'B');
    dialog_drawn = true;
  }
  return true;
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
  if (update_dialog(hidKeysDown())) {
    buttons.store(0);
    analog.store(0x8080);
    return;
  }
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
  const auto value = analog.load();
  return {buttons.load(), std::uint8_t(value), std::uint8_t(value >> 8)};
}

void present_dialog(DialogModel model) {
  std::lock_guard lock(dialog_mutex);
  dialog_result.reset();
  if (model.kind == DialogKind::osk) {
    dialog_result = DialogResult{.id = model.id, .cancelled = true};
    return;
  }
  dialog_drawn = false;
  dialog = std::move(model);
}
std::optional<DialogResult> poll_dialog_result(std::uint64_t id) {
  std::lock_guard lock(dialog_mutex);
  if (!dialog_result || dialog_result->id != id)
    return {};
  return std::exchange(dialog_result, {});
}
void dismiss_dialog(std::uint64_t id) {
  std::lock_guard lock(dialog_mutex);
  if (dialog && dialog->id == id)
    dialog.reset();
  if (dialog_result && dialog_result->id == id)
    dialog_result.reset();
}
bool dialog_visible() {
  std::lock_guard lock(dialog_mutex);
  return dialog.has_value();
}
} // namespace refract::host
