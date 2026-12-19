#pragma once

#include <3ds.h>
#include <atomic>
#include <cstdint>
#include <cstdio>

namespace refract::host::n3ds {

// Count completed lists separately from intermediate command-buffer flushes.
// The display thread publishes its counts, the guest display call reads them.
struct FrameProfile {
  bool enabled{};
  std::atomic<unsigned> renders{}, passes{};
  std::uint64_t last{}, start{}, longest{};
  unsigned count{}, last_renders{}, last_passes{};

  void frame(std::uint32_t number) {
    if (!enabled)
      return;
    const auto now = svcGetSystemTick();
    if (!start) {
      start = last = now;
      last_renders = renders.load();
      last_passes = passes.load();
      return;
    }
    if (now - last > longest)
      longest = now - last;
    last = now;
    if (++count < 30)
      return;
    const auto completed = renders.load();
    const auto submitted = passes.load();
    const auto seconds = static_cast<double>(now - start) / SYSCLOCK_ARM11;
    std::fprintf(stderr,
                 "[psprism:frames] frame=%lu frames=%u renders=%u passes=%u "
                 "span_ms=%.2f max_ms=%.2f guest_fps=%.2f render_fps=%.2f\n",
                 static_cast<unsigned long>(number), count,
                 completed - last_renders, submitted - last_passes,
                 seconds * 1000, longest * 1000.0 / SYSCLOCK_ARM11,
                 count / seconds, (completed - last_renders) / seconds);
    start = now;
    count = 0;
    longest = 0;
    last_renders = completed;
    last_passes = submitted;
  }
};

inline FrameProfile frame_profile;

} // namespace refract::host::n3ds
