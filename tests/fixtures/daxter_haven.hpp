#pragma once

#include "daxter_replay.hpp"
#include <malloc.h>

// Exercise streaming audio and the GE scheduler across multiple music loops.
// Only this test build samples the application heap.
namespace refract::host::test_input {
inline constexpr unsigned last_frame = 31500;

inline void advance() {
  const auto f = 1U + frame.fetch_add(1, std::memory_order_relaxed);
  if (!loaded || f > last_frame || f % 450 != 0)
    return;
  const auto heap = mallinfo();
  std::fprintf(stderr, "[psprism:heap] frame=%u allocated=%lu used=%lu\n", f,
               static_cast<unsigned long>(heap.arena),
               static_cast<unsigned long>(heap.uordblks));
}

inline std::optional<std::size_t> load_slot(const DialogModel& model) {
  return select_save(model, 0, "HAVEN CITY STREETS");
}

inline std::optional<ControllerState> controller() {
  const auto f = frame.load(std::memory_order_relaxed);
  if (f <= 367)
    return menu_input(f);
  if (f > last_frame || !loaded)
    return {};
  if (f > 460 && f % 240 < 2)
    return ControllerState{0x4000};
  return ControllerState{};
}
} // namespace refract::host::test_input
