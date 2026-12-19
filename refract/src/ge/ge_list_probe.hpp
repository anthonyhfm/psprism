#pragma once

#include <3ds.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <unordered_map>

#include "ge_trace.hpp"

namespace refract::ge::probe {

enum Phase {
  prim,
  commands,
  setup,
  draw,
  staging,
  begin_pass,
  end_pass,
  count
};

inline std::atomic<bool> enabled{};
inline std::filesystem::path directory;
inline std::uint64_t totals[count]{}, fetch{}, fetch_samples{}, fetches{},
    words{}, frames{};
inline std::atomic<std::uint64_t> pica[count]{};
inline std::atomic<std::uint32_t> presented{};
inline std::uint32_t rng{0x49e0201};
inline std::uint64_t overhead{};
inline unsigned trace_frames{};
inline bool captured{};
inline unsigned until_marker_check{};

struct Format {
  std::uint32_t draws{}, vertices{};
};
inline std::unordered_map<std::uint32_t, Format> formats;

inline void start(const std::filesystem::path& path) {
  directory = path;
  overhead = UINT64_MAX;
  for (unsigned index = 0; index < 64; ++index) {
    const auto start = svcGetSystemTick();
    const auto end = svcGetSystemTick();
    if (end - start < overhead)
      overhead = end - start;
  }
  enabled.store(true, std::memory_order_release);
}

inline bool active() { return enabled.load(std::memory_order_acquire); }

struct Scope {
  Phase phase;
  std::uint64_t start;

  explicit Scope(Phase phase, bool measure = active())
      : phase(phase), start(measure ? svcGetSystemTick() : 0) {}

  ~Scope() {
    if (!start)
      return;
    const auto delta = svcGetSystemTick() - start;
    if (phase == prim || phase == commands)
      totals[phase] += delta;
    else
      pica[phase].fetch_add(delta, std::memory_order_relaxed);
  }
};

inline std::uint64_t sample_fetch() {
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  ++words;
  ++fetches;
  return (rng & 63U) == 0 ? svcGetSystemTick() : 0;
}

inline void finish_fetch(std::uint64_t start) {
  if (!start)
    return;
  const auto duration = svcGetSystemTick() - start;
  fetch += duration > overhead ? duration - overhead : 0;
  ++fetch_samples;
}

inline void format(std::uint32_t type, std::uint32_t flags,
                   std::uint32_t vertices) {
  if (!trace_frames)
    return;
  auto& value = formats[(type & 0x00ffffffU) | (flags << 24U)];
  ++value.draws;
  value.vertices += vertices;
}

inline void frame(std::uint32_t number, Trace& trace) {
  if (!active())
    return;
  if (trace_frames && --trace_frames == 0) {
    trace.set_enabled(false);
    const auto records = trace.records();
    // 3DS and PGTR v1 are little endian, with three u32s per record.
    static_assert(sizeof(TraceRecord) == 12);
    if (auto* output =
            std::fopen((directory / "ge-checkpoint.pgtr").c_str(), "wb")) {
      const std::uint32_t header[]{trace_magic, 12U << 16U | trace_version,
                                   static_cast<std::uint32_t>(records.size())};
      std::fwrite(header, sizeof(header), 1, output);
      std::fwrite(records.data(), sizeof(TraceRecord), records.size(), output);
      std::fclose(output);
    }
    for (const auto& [key, value] : formats)
      std::fprintf(
          stderr,
          "[psprism:ge-format] type=%06lx flags=%02lx draws=%lu vertices=%lu\n",
          static_cast<unsigned long>(key & 0xffffffU),
          static_cast<unsigned long>(key >> 24U),
          static_cast<unsigned long>(value.draws),
          static_cast<unsigned long>(value.vertices));
    trace.clear();
    formats.clear();
    std::fprintf(stderr, "[psprism:ge-capture] end=%lu commands=%lu\n",
                 static_cast<unsigned long>(number),
                 static_cast<unsigned long>(records.size()));
    // Trace capture includes writes and allocation overhead. Drop its window.
    frames = words = fetch = fetch_samples = fetches = 0;
    for (unsigned phase = 0; phase < count; ++phase) {
      totals[phase] = 0;
      pica[phase].exchange(0);
    }
    presented.exchange(0);
    return;
  }
  if (trace_frames)
    return;
  if (!captured && (++until_marker_check % 8U) == 0U &&
      std::filesystem::is_regular_file(directory / "trace-ge")) {
    trace.clear();
    trace.set_enabled(true);
    trace_frames = 2;
    captured = true;
    std::fprintf(stderr, "[psprism:ge-capture] start=%lu\n",
                 static_cast<unsigned long>(number));
    return;
  }
  if (++frames != 8)
    return;
  constexpr double us = 1'000'000.0 / SYSCLOCK_ARM11;
  const auto emitted = presented.exchange(0);
  const auto api = pica[setup].exchange(0) + pica[draw].exchange(0);
  std::fprintf(
      stderr,
      "[psprism:ge-profile] frame=%lu frames=8 rendered=%lu "
      "words=%llu sampled=%llu fetch_decode_us=%.1f nonprim_us=%.1f "
      "prim_us=%.1f pica_cmd_us=%.1f staging_us=%.1f begin_us=%.1f "
      "end_us=%.1f\n",
      static_cast<unsigned long>(number), static_cast<unsigned long>(emitted),
      static_cast<unsigned long long>(words),
      static_cast<unsigned long long>(fetch_samples),
      fetch_samples ? (fetch * us * fetches / fetch_samples / frames) : 0,
      (totals[commands] - totals[prim]) * us / frames,
      totals[prim] * us / frames, emitted ? api * us / emitted : 0,
      pica[staging].exchange(0) * us / (emitted ? emitted : 1),
      pica[begin_pass].exchange(0) * us / (emitted ? emitted : 1),
      pica[end_pass].exchange(0) * us / (emitted ? emitted : 1));
  frames = words = fetch = fetch_samples = fetches = 0;
  totals[commands] = totals[prim] = 0;
}

} // namespace refract::ge::probe
