#pragma once

// US Daxter with the PSMF decoder. Count PSP flips so playback speed
// doesn't change the input sequence. Only accept the expected save.
namespace refract::host::test_input {
inline std::atomic<unsigned> frame{};
inline std::atomic<bool> loaded{};

inline std::optional<std::size_t> select_save(const DialogModel& model,
                                              std::size_t slot,
                                              const char* checkpoint) {
  if (loaded || frame != 366 || slot >= model.items.size())
    return {};
  const auto& item = model.items[slot];
  if (item.empty || (item.subtitle.find(checkpoint) == std::string::npos &&
                     item.detail.find(checkpoint) == std::string::npos))
    return {};
  std::fprintf(stderr, "[psprism:replay] %s slot=%zu frame=366\n",
               checkpoint, slot + 1);
  loaded = true;
  return slot;
}

inline ControllerState menu_input(unsigned f) {
  if (f == 328 || f == 329)
    return ControllerState{0x8};
  if (f == 354 || f == 355)
    return ControllerState{0x40};
  if (f == 366 || f == 367)
    return ControllerState{0x4000};
  return {};
}
} // namespace refract::host::test_input
