#pragma once

#include <cmath>

#include "esphome/components/text_sensor/text_sensor.h"

namespace esphome::homematicip {

/// Publishes the connection when it changes, not with each signal.
inline void publish_connection(text_sensor::TextSensor *sensor, float rssi, bool is_paired) {
  const char *state = !std::isnan(rssi) ? "Connected" : is_paired ? "Not reachable" : "Not paired";
  if (sensor->get_raw_state() != state)
    sensor->publish_state(state);
}

}  // namespace esphome::homematicip
