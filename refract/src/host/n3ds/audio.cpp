#include "host/audio_engine.hpp"
#include "host/host.hpp"

#include <3ds.h>
#include <array>
#include <atomic>
#include <cstdio>

namespace refract::host {
namespace {
constexpr unsigned buffer_frames = 512;
constexpr unsigned buffer_samples = buffer_frames * 2;

struct Output {
  AudioEngine engine;
  std::mutex mutex;
  std::atomic<bool> ready{};
  bool attempted{};
  bool azahar_hle{};
  std::int16_t *samples{};
  std::array<ndspWaveBuf, 3> buffers{};
};
Output output;

void refill(void *) {
  if (!output.ready.load(std::memory_order_acquire))
    return;
  for (auto &buffer : output.buffers) {
    if (buffer.status == NDSP_WBUF_DONE || buffer.status == NDSP_WBUF_FREE) {
      output.engine.consume(buffer.data_pcm16, buffer_frames);
      DSP_FlushDataCache(buffer.data_pcm16,
                         buffer_samples * sizeof(std::int16_t));
      ndspChnWaveBufAdd(0, &buffer);
    }
  }
}

bool initialize() {
  std::lock_guard lock(output.mutex);
  if (output.attempted)
    return output.ready.load();
  output.attempted = true;
  auto status = ndspInit();
  // Azahar's high-level mixer implements the DSP in software. libctru
  // still needs a component buffer. Only opt in on Azahar, and only if
  // the normal DSP component was missing.
  constexpr auto missing =
      MAKERESULT(RL_PERMANENT, RS_NOTFOUND, RM_DSP, RD_NOT_FOUND);
  constexpr u32 emulator_info = 0x20000;
  constexpr s64 azahar_id = 2;
  s64 emulator = 0;
  if (output.azahar_hle && status == missing &&
      R_SUCCEEDED(svcGetSystemInfo(&emulator, emulator_info, 0)) &&
      emulator == azahar_id) {
    static constexpr u32 empty_component = 0;
    ndspUseComponent(&empty_component, sizeof(empty_component), 0xff, 0xff);
    status = ndspInit();
    if (R_SUCCEEDED(status))
      std::fprintf(stderr, "[psprism:audio] Azahar HLE mixer active\n");
  }
  if (R_FAILED(status)) {
    std::fprintf(stderr, "NDSP initialization unavailable (%08lx)\n",
                 static_cast<unsigned long>(status));
    return false;
  }
  output.samples = static_cast<std::int16_t *>(linearAlloc(
      output.buffers.size() * buffer_samples * sizeof(std::int16_t)));
  if (!output.samples) {
    ndspExit();
    return false;
  }
  for (std::size_t n = 0; n < output.buffers.size(); ++n) {
    output.buffers[n].data_pcm16 = output.samples + n * buffer_samples;
    output.buffers[n].nsamples = buffer_frames;
  }
  ndspSetOutputMode(NDSP_OUTPUT_STEREO);
  ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
  ndspChnSetRate(0, audio_master_clock_sample_rate);
  ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
  set_audio_queue_callbacks(
      [](std::uint32_t channel) {
        return output.engine.queued_frames(channel);
      },
      [](std::uint32_t channel) { output.engine.reset_channel(channel); });
  set_audio_telemetry_callback([] { return output.engine.telemetry(); });
  set_audio_clock_frames_callback([] { return output.engine.clock_frames(); });
  output.ready.store(true, std::memory_order_release);
  ndspSetCallback(refill, nullptr);
  return true;
}
} // namespace

void n3ds::set_azahar_hle_audio(bool enabled) {
  std::lock_guard lock(output.mutex);
  output.azahar_hle = enabled;
}

bool submit_audio(const std::int16_t *samples, std::uint32_t frames,
                  std::uint32_t channel, bool blocking, std::uint32_t rate) {
  if (!samples || !frames || !rate)
    return false;
  if (!initialize() || rate != audio_master_clock_sample_rate) {
    if (blocking)
      sleep_microseconds(static_cast<std::uint64_t>(frames) * 1000000 / rate);
    return true;
  }
  const auto timeout = std::chrono::microseconds(
      audio_callback_timeout_microseconds(frames, rate));
  return output.engine.submit(samples, frames, channel, blocking, timeout) ==
         AudioEngine::SubmitResult::submitted;
}

void shutdown_audio() {
  std::lock_guard lock(output.mutex);
  // A second shutdown can come from the runtime destructor.
  output.attempted = true;
  if (!output.ready.exchange(false))
    return;
  output.engine.reset();
  ndspSetCallback(nullptr, nullptr);
  ndspExit();
  linearFree(output.samples);
}
} // namespace refract::host
