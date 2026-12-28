#pragma once

#include "esphome/components/homematicip/homematicip.h"
#include "esphome/components/valve/valve.h"

namespace esphome::homematicip {

/// One of the valves that a device moves. Shows the position that the device wants to reach, as it does not report
/// where the valve is. Without a thermostat, the device may close a valve some minutes after the last command. An
/// automation or a controller has to keep it open by setting the position again. This component does not do that, so
/// that the valve still closes if they fail.
class HomematicIPValve final : public valve::Valve {
 public:
  HomematicIPValve(Device *device, uint8_t channel) : device_(device), channel_(channel) {
    this->position = valve::VALVE_CLOSED;  // Until the device reports it
  }

  valve::ValveTraits get_traits() override;
  bool on_status(const Status &status);

 protected:
  void control(const valve::ValveCall &call) override;

  Device *const device_;
  const uint8_t channel_;
  uint8_t level_{0};                   // The last one that was set
  RateLimiter<4 * 60 * 1000> repeat_;  // Of the same level, which a controller may set all the time
};

}  // namespace esphome::homematicip
