#pragma once

#include <3ds.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>

namespace refract::ge {

enum class VertexPhase { decode, skinning, lighting, uv, position, count };

class VertexProfile {
  static constexpr unsigned interval = 30;
  static constexpr unsigned sample_mask = 31;
  static constexpr double us_per_tick = 1'000'000.0 / SYSCLOCK_ARM11;
  std::array<std::uint64_t, static_cast<unsigned>(VertexPhase::count)> phase_{};
  std::uint64_t vertices_{}, samples_{}, timing_overhead_{}, batch_ticks_{};
  std::uint64_t frame_start_{}, raw_vertices_{}, raw_ticks_{};
  unsigned frames_{};
  std::uint32_t random_{0xa341316cU};

public:
  bool enabled{};

  void start() {
    enabled = true;
    timing_overhead_ = UINT64_MAX;
    for (unsigned i = 0; i < 64; ++i) {
      const auto begin = svcGetSystemTick();
      timing_overhead_ = std::min(timing_overhead_, svcGetSystemTick() - begin);
    }
  }

  bool sample() {
    random_ ^= random_ << 13;
    random_ ^= random_ >> 17;
    random_ ^= random_ << 5;
    if ((random_ & sample_mask) != 0)
      return false;
    ++samples_;
    return true;
  }

  void record(VertexPhase phase, std::uint64_t ticks) {
    phase_[static_cast<unsigned>(phase)] +=
        ticks > timing_overhead_ ? ticks - timing_overhead_ : 0;
  }

  struct Vertex {
    VertexProfile* profile{};
    std::uint64_t start{};

    explicit Vertex(VertexProfile& owner) {
      if (owner.enabled && owner.sample()) {
        profile = &owner;
        start = svcGetSystemTick();
      }
    }

    void mark(VertexPhase phase) {
      if (profile) {
        const auto now = svcGetSystemTick();
        profile->record(phase, now - start);
        start = now;
      }
    }
  };

  struct Batch {
    VertexProfile& profile;
    std::uint64_t start{};

    Batch(VertexProfile& owner, std::uint32_t vertices) : profile(owner) {
      if (profile.enabled) {
        if (!profile.frame_start_)
          profile.frame_start_ = svcGetSystemTick();
        profile.vertices_ += vertices;
        start = svcGetSystemTick();
      }
    }

    ~Batch() {
      if (profile.enabled)
        profile.batch_ticks_ += svcGetSystemTick() - start;
    }
  };

  void raw(std::uint32_t vertices, std::uint64_t ticks) {
    if (!frame_start_)
      frame_start_ = svcGetSystemTick();
    raw_vertices_ += vertices;
    raw_ticks_ += ticks;
  }

  void frame(std::uint32_t number) {
    if (!enabled || (!vertices_ && !raw_vertices_) || ++frames_ < interval)
      return;
    const auto now = svcGetSystemTick();
    const auto factor =
        samples_ ? us_per_tick * vertices_ / samples_ / frames_ : 0.0;
    const auto average = [&](VertexPhase phase) {
      return phase_[static_cast<unsigned>(phase)] * factor;
    };
    std::fprintf(stderr,
                 "[psprism:vertex-profile] frame=%lu frames=%u vertices=%llu "
                 "samples=%llu "
                 "decode_us=%.1f skinning_us=%.1f lighting_us=%.1f uv_us=%.1f "
                 "position_us=%.1f loop_us=%.1f span_ms=%.1f raw_vertices=%llu "
                 "raw_pack_us=%.1f\n",
                 static_cast<unsigned long>(number), frames_,
                 static_cast<unsigned long long>(vertices_),
                 static_cast<unsigned long long>(samples_),
                 average(VertexPhase::decode), average(VertexPhase::skinning),
                 average(VertexPhase::lighting), average(VertexPhase::uv),
                 average(VertexPhase::position),
                 batch_ticks_ * us_per_tick / frames_,
                 (now - frame_start_) * us_per_tick / 1000.0,
                 static_cast<unsigned long long>(raw_vertices_),
                 raw_ticks_ * us_per_tick / frames_);
    phase_ = {};
    frames_ = 0;
    vertices_ = samples_ = batch_ticks_ = raw_vertices_ = raw_ticks_ = 0;
    frame_start_ = now;
  }
};

} // namespace refract::ge
