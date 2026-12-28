#include "homematicip_valve.h"

#include <cmath>

namespace esphome::homematicip {

static constexpr uint8_t VALUE_TYPE_LEVEL = 2;
static constexpr uint8_t LEVEL_OPEN = 200;

valve::ValveTraits HomematicIPValve::get_traits() {
  valve::ValveTraits traits;
  traits.set_supports_position(true);
  return traits;
}

void HomematicIPValve::control(const valve::ValveCall &call) {
  const auto position = call.get_position();
  if (!position.has_value() || std::isnan(*position))
    return;
  const uint8_t level = lroundf(*position * LEVEL_OPEN);
  const uint32_t now = millis();
  if (level == this->level_ && !this->repeat_.ready(now))
    return;
  this->level_ = level;
  this->repeat_.mark(now);
  this->device_->set_level(this->channel_, level);  // Published when the device reports it
}

bool HomematicIPValve::on_status(const Status &status) {
  const auto value = status.find(VALUE_TYPE_LEVEL, this->channel_);
  // Not known until the device has measured how far it can move the valve
  if (!value.empty() && value[0] != LEVEL_UNKNOWN) {
    this->position = value[0] / static_cast<float>(LEVEL_OPEN);
  } else if (!status.message.empty()) {
    return false;
  }  // Else the command was lost, so it is still the old one
  if (this->level_ != lroundf(this->position * LEVEL_OPEN))
    this->repeat_.reset();
  this->publish_state(false);
  return false;
}

}  // namespace esphome::homematicip
