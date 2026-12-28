#pragma once

#include <span>

#include "esphome/components/sensor/sensor.h"

namespace esphome::homematicip {

/// Publishes a number of up to 32 bits from the bytes of a value, if there are any. Returns false, as no command waits
/// for it.
bool publish_number(sensor::Sensor *sensor, std::span<const uint8_t> value, uint8_t first_bit, uint8_t bits,
                    bool is_signed, float step, float offset);
/// The device does not know the position before it moved the valve for the first time.
bool publish_valve_position(sensor::Sensor *sensor, std::span<const uint8_t> value);

}  // namespace esphome::homematicip
