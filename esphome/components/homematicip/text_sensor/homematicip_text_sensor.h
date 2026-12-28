#pragma once

#include <cmath>
#include <cstdint>
#include <span>

#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/core/progmem.h"

namespace esphome::homematicip {

/// Publishes the connection when it changes, not with each signal.
inline void publish_connection(text_sensor::TextSensor *sensor, float rssi, bool is_paired) {
  const char *state = !std::isnan(rssi) ? "Connected" : is_paired ? "Not reachable" : "Not paired";
  if (sensor->get_raw_state() != state)
    sensor->publish_state(state);
}

// In the order of the ValveState in the cloud API
PROGMEM_STRING_TABLE(ValveStates, "Not available", "Moving to start", "Waiting for adaption", "Adaption in progress",
                     "Adaption done", "Too tight", "Adjustment too big", "Adjustment too small");

/// When its power returns, the device moves each valve to learn how far it can go. Returns false, as no command waits
/// for this.
inline bool publish_valve_state(text_sensor::TextSensor *sensor, std::span<const uint8_t> value) {
  if (!value.empty())
    sensor->publish_state(ValveStates::get_progmem_str(value[0] >> 5, 0));
  return false;
}

}  // namespace esphome::homematicip
