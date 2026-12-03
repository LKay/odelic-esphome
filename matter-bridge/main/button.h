// Gestures on the BOOT button, measured while the firmware is running.
#pragma once
#include <cstdint>

namespace button {
enum class Gesture { NONE, HOTSPOT, FORGET_WIFI, ERASE_ALL };

constexpr uint32_t HOTSPOT_MIN_MS = 3000, HOTSPOT_MAX_MS = 8000;
constexpr uint32_t FORGET_MIN_MS = 10000, FORGET_MAX_MS = 15000;
constexpr uint32_t ERASE_MS = 20000;  // acts while still held

// The gaps between ranges do nothing, so a badly timed release cancels instead of escalating.
constexpr Gesture on_release(uint32_t held_ms) {
  if (held_ms >= HOTSPOT_MIN_MS && held_ms <= HOTSPOT_MAX_MS)
    return Gesture::HOTSPOT;
  if (held_ms >= FORGET_MIN_MS && held_ms <= FORGET_MAX_MS)
    return Gesture::FORGET_WIFI;
  return Gesture::NONE;
}
}  // namespace button
