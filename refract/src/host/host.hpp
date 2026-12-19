#pragma once

#include "ge/ge_cache.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <atomic>
#ifdef __3DS__
#include <functional>
#endif
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace refract::host {

#ifdef __3DS__
namespace n3ds {
struct RawVertexBatch;
void set_azahar_hle_audio(bool enabled);
}
#endif

constexpr std::uint32_t audio_master_clock_sample_rate = 44100U;

constexpr float normalized_viewport_depth(float screen_depth) {
  return std::clamp(screen_depth / 65535.0F, 0.0F, 1.0F);
}

struct AudioTelemetry {
  std::uint64_t submitted_frames{};
  std::uint64_t consumed_frames{};
  std::uint64_t queued_frames{};
  std::uint64_t peak_queued_frames{};
  std::uint64_t callback_count{};
  std::uint64_t underrun_callbacks{};
  std::uint64_t underrun_frames{};
  std::uint64_t overrun_submissions{};
  std::uint64_t dropped_frames{};
  std::uint64_t rejected_submissions{};
  std::uint64_t callback_lock_contentions{};
  std::uint64_t device_resets{};
};

constexpr std::uint64_t audio_callback_timeout_microseconds(
    std::uint32_t frame_count, std::uint32_t sample_rate) {
  constexpr std::uint64_t minimum_timeout = 100000U;
  constexpr std::uint64_t maximum_timeout = 500000U;
  if (sample_rate == 0U) return minimum_timeout;
  const auto scaled = static_cast<std::uint64_t>(frame_count) * 4000000ULL /
                      sample_rate;
  if (scaled < minimum_timeout) return minimum_timeout;
  if (scaled > maximum_timeout) return maximum_timeout;
  return scaled;
}

std::uint64_t monotonic_microseconds();
std::uint64_t unix_seconds();
void sleep_microseconds(std::uint32_t duration);
bool submit_audio(const std::int16_t* interleaved_stereo,
                  std::uint32_t frame_count,
                  std::uint32_t channel,
                  bool blocking,
                  std::uint32_t sample_rate = 44100U);
// Stops the host device and releases any producer blocked on queued audio.
// The runtime calls this before joining guest threads during application exit.
void shutdown_audio();
using AudioQueuedFramesCallback = std::uint32_t (*)(std::uint32_t);
using AudioResetChannelCallback = void (*)(std::uint32_t);
using AudioTelemetryCallback = AudioTelemetry (*)();
using AudioClockFramesCallback = std::uint64_t (*)();

inline std::atomic<AudioQueuedFramesCallback> audio_queued_frames_callback{};
inline std::atomic<AudioResetChannelCallback> audio_reset_channel_callback{};
inline std::atomic<AudioTelemetryCallback> audio_telemetry_callback{};
inline std::atomic<AudioClockFramesCallback> audio_clock_frames_callback{};

inline void set_audio_queue_callbacks(AudioQueuedFramesCallback queued,
                                      AudioResetChannelCallback reset) {
  audio_queued_frames_callback.store(queued, std::memory_order_release);
  audio_reset_channel_callback.store(reset, std::memory_order_release);
}

inline void set_audio_telemetry_callback(AudioTelemetryCallback telemetry) {
  audio_telemetry_callback.store(telemetry, std::memory_order_release);
}

inline void set_audio_clock_frames_callback(AudioClockFramesCallback clock) {
  audio_clock_frames_callback.store(clock, std::memory_order_release);
}

inline std::uint32_t queued_audio_frames(std::uint32_t channel) {
  const auto callback =
      audio_queued_frames_callback.load(std::memory_order_acquire);
  return callback == nullptr ? 0U : callback(channel);
}

inline void reset_audio_channel(std::uint32_t channel) {
  const auto callback =
      audio_reset_channel_callback.load(std::memory_order_acquire);
  if (callback != nullptr) callback(channel);
}

inline AudioTelemetry audio_telemetry() {
  const auto callback =
      audio_telemetry_callback.load(std::memory_order_acquire);
  return callback == nullptr ? AudioTelemetry{} : callback();
}

inline std::uint64_t audio_clock_frames() {
  const auto callback =
      audio_clock_frames_callback.load(std::memory_order_acquire);
  return callback == nullptr ? audio_telemetry().consumed_frames : callback();
}

inline std::uint64_t audio_clock_microseconds() {
  return audio_clock_frames() * 1000000ULL /
         audio_master_clock_sample_rate;
}

struct ControllerState {
  std::uint32_t buttons{};
  std::uint8_t analog_x{128};
  std::uint8_t analog_y{128};
};

enum class DialogKind {
  message,
  savedata_load,
  savedata_save,
  savedata_delete,
  osk,
};

struct DialogItem {
  std::string title;
  std::string subtitle;
  std::string detail;
  std::string timestamp;
  std::string size;
  std::vector<std::uint8_t> icon_png;
  std::vector<std::uint8_t> preview_png;
  bool empty{};
#ifdef __3DS__
  // Keep the images for off-screen slots on the SD card.
  std::function<std::vector<std::uint8_t>(const char*)> load_image{};
#endif
};

struct OskField {
  std::string label;
  std::u16string text;
  std::uint32_t limit{};
  std::uint32_t input_type{};
};

struct DialogModel {
  std::uint64_t id{};
  DialogKind kind{DialogKind::message};
  std::string title;
  std::string message;
  std::string detail;
  std::string accept_label{"OK"};
  std::string cancel_label{"Back"};
  std::string yes_label{"Yes"};
  std::string no_label{"No"};
  std::vector<DialogItem> items;
  std::vector<OskField> fields;
  std::size_t selected_item{};
  bool confirm_with_cross{true};
  bool yes_no{};
  bool default_no{};
};

struct DialogResult {
  std::uint64_t id{};
  bool cancelled{};
  bool affirmative{true};
  std::size_t selected_item{};
  std::vector<std::u16string> field_text;
};

struct GeometryVertex {
  float position[4]{};
  float color[4]{1.0F, 1.0F, 1.0F, 1.0F};
  // STQ coordinates.  Q remains 1 for ordinary UV mapping and carries the
  // projective divisor for GE texture-matrix mapping.
  float texture[3]{0.0F, 0.0F, 1.0F};
};

static_assert(sizeof(GeometryVertex) == 11U * sizeof(float));

struct GeometryTransform {
  // Row-major matrix from the decoded vertex to PSP clip space.
  std::array<float, 16> rows{};
  bool clamp_depth{};
};

struct GeometryState {
  std::uint32_t render_target_address{};
  std::uint32_t render_target_stride{};
  std::uint32_t render_target_format{};
  std::uint32_t render_target_width{480};
  std::uint32_t render_target_height{272};
  std::uint32_t depth_target_address{};
  std::uint32_t depth_target_stride{};
  std::uint32_t scissor_left{};
  std::uint32_t scissor_top{};
  std::uint32_t scissor_right{480};
  std::uint32_t scissor_bottom{272};
  std::uint32_t texture_address{};
  std::uint32_t texture_format{};
  std::uint32_t texture_buffer_width{};
  std::uint32_t texture_mipmap_level{};
  std::uint32_t texture_max_mipmap_level{};
  std::int32_t texture_lod_bias{};
  std::uint64_t texture_generation{};
  std::uint64_t texture_content_hash{};
  bool through_coordinates{};
  bool cull_face{};
  bool front_face_clockwise{true};
  bool depth_test{};
  bool depth_write{};
  std::uint32_t depth_function{1};
  bool stencil_test{};
  std::uint32_t stencil_function{1};
  std::uint32_t stencil_reference{};
  std::uint32_t stencil_read_mask{0xffU};
  std::uint32_t stencil_write_mask{0xffU};
  std::uint32_t stencil_fail{};
  std::uint32_t stencil_depth_fail{};
  std::uint32_t stencil_depth_pass{};
  bool clear_stencil{};
  bool alpha_blend{};
  std::uint8_t color_write_mask{0x0fU};
  std::uint32_t blend_source{};
  std::uint32_t blend_destination{};
  std::uint32_t blend_equation{};
  std::uint32_t blend_fix_a{};
  std::uint32_t blend_fix_b{};
  bool color_test{};
  std::uint32_t color_function{1};
  std::uint32_t color_reference{};
  std::uint32_t color_mask{0x00ffffff};
  bool alpha_test{};
  std::uint32_t alpha_function{1};
  std::uint32_t alpha_reference{};
  std::uint32_t alpha_mask{0xff};
  bool texture_clamp_s{};
  bool texture_clamp_t{};
  bool texture_linear_filter{};
  bool texture_min_linear{};
  bool texture_mag_linear{};
  bool texture_mipmap_enabled{};
  bool texture_mipmap_linear{};
  std::uint32_t texture_function{};
  bool texture_alpha_used{true};
  bool texture_color_double{};
  std::uint32_t texture_environment_color{};
  std::optional<GeometryTransform> position_transform{};
#ifdef __3DS__
  std::shared_ptr<const n3ds::RawVertexBatch> raw_vertices;
#endif
};

constexpr std::uint8_t clear_color_write_mask(std::uint32_t clear_mode) {
  constexpr std::uint8_t red = 1U << 0U;
  constexpr std::uint8_t green = 1U << 1U;
  constexpr std::uint8_t blue = 1U << 2U;
  constexpr std::uint8_t alpha = 1U << 3U;
  return static_cast<std::uint8_t>(
      ((clear_mode & 0x100U) != 0U ? red | green | blue : 0U) |
      ((clear_mode & 0x200U) != 0U ? alpha : 0U));
}

// MASKRGB/MASKALPHA use one bits to preserve destination bits.  Metal only
// exposes channel-granular write masks; PSP software that fully masks a
// channel (the common depth/stencil prepass case) can still be represented
// exactly.  Partially masked channels remain enabled and are handled as the
// least destructive fallback until framebuffer-fetch masking is available.
constexpr std::uint8_t color_write_mask(std::uint32_t rgb_mask,
                                        std::uint32_t alpha_mask) {
  return static_cast<std::uint8_t>(
      ((rgb_mask & 0x0000ffU) != 0x0000ffU ? 0x01U : 0U) |
      ((rgb_mask & 0x00ff00U) != 0x00ff00U ? 0x02U : 0U) |
      ((rgb_mask & 0xff0000U) != 0xff0000U ? 0x04U : 0U) |
      ((alpha_mask & 0xffU) != 0xffU ? 0x08U : 0U));
}

constexpr bool texture_color_doubling_enabled(std::uint32_t texture_function) {
  return (texture_function & 0x00010000U) != 0U;
}

void initialize_frontend();
void set_verbose_logging(bool enabled);
void run_event_loop();
void request_frontend_exit();
void present_frame(const std::uint8_t* pixels, std::uint32_t stride,
                   std::uint32_t width, std::uint32_t height,
                   std::uint32_t format, std::uint32_t address);
void present_ge_frame();
void begin_ge_frame();
void end_ge_frame();
void submit_ge_primitive(std::uint32_t type,
                         std::vector<GeometryVertex> vertices,
                         std::shared_ptr<const std::vector<std::uint8_t>>
                             texture = {},
                         std::uint32_t texture_width = 0,
                         std::uint32_t texture_height = 0,
                         GeometryState graphics_state = {});
ControllerState controller_state();
void present_dialog(DialogModel model);
std::optional<DialogResult> poll_dialog_result(std::uint64_t id);
void dismiss_dialog(std::uint64_t id);
bool dialog_visible();
::refract::ge::CacheMetrics ge_cache_metrics();
void reset_ge_cache_metrics();

} // namespace refract::host
