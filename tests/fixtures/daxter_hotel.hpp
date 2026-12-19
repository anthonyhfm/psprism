#pragma once

#include "daxter_replay.hpp"

namespace refract::host::test_input {
inline void advance() { frame.fetch_add(1, std::memory_order_relaxed); }

inline std::optional<std::size_t> load_slot(const DialogModel& model) {
  return select_save(model, 2, "WESTSIDE HOTEL");
}

inline std::optional<ControllerState> controller() {
  const auto f = frame.load(std::memory_order_relaxed);
  if (f <= 367)
    return menu_input(f);
  if (f > 1140 || !loaded)
    return {};
  if (f >= 570 && f < 620)
    return ControllerState{0, 128, 0};
  if (f >= 630 && f < 645)
    return ControllerState{0, 225, 65};
  if (f >= 740 && f < 765)
    return ControllerState{0, 0, 128};
  if (f >= 777 && f < 813)
    return ControllerState{0, 128, 255};
  if (f >= 940 && f < 974)
    return ControllerState{0, 255, 128};
  return ControllerState{};
}
} // namespace refract::host::test_input
