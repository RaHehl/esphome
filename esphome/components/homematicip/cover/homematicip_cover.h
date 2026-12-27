#pragma once

#include <cmath>

#include "esphome/components/cover/cover.h"
#include "esphome/components/homematicip/homematicip.h"

namespace esphome::homematicip {

// The first bits of a running time are its unit. The device measures times in steps of 10 ms.
static constexpr uint16_t TIME_UNIT_MASK = 0xC000;
static constexpr uint16_t TIME_UNIT_100_MS = 0x4000;
static constexpr uint16_t TIME_UNIT_10_MS = 0;
inline uint16_t encode_time(float time) { return TIME_UNIT_100_MS | (lroundf(time * 10) & ~TIME_UNIT_MASK); }
/// In seconds
inline float decode_time(uint16_t value) {
  const uint16_t unit = value & TIME_UNIT_MASK;
  return unit == TIME_UNIT_100_MS ? (value & ~TIME_UNIT_MASK) / 10.0f : unit == TIME_UNIT_10_MS ? value / 100.0f : NAN;
}

// How long the motor needs to start, in steps of 0.1 s, and a bit
static constexpr uint8_t REACTION_MASK = 0x7F;
static constexpr uint8_t REACTION_AUTOMATIC = 0x7F;
static constexpr uint8_t REACTION_MANUAL = 7;
static constexpr uint8_t DETECTS_END_POSITION = 0x80;
static constexpr uint8_t DEFAULT_REACTION = DETECTS_END_POSITION | REACTION_AUTOMATIC;
inline float decode_reaction_delay(uint8_t value) {
  const uint8_t delay = value & REACTION_MASK;
  return delay == REACTION_AUTOMATIC ? NAN : delay / 10.0f;
}

/// A shutter. The device works out its position from the time that it moves.
class HomematicIPCover final : public cover::Cover {
 public:
  explicit HomematicIPCover(Device *device) : device_(device) {}

  cover::CoverTraits get_traits() override;
  /// Moves to both ends to measure how long it takes.
  void calibrate();
  bool on_status(const Status &status);

 protected:
  void control(const cover::CoverCall &call) override;

  Device *const device_;
};

}  // namespace esphome::homematicip
