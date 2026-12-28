#pragma once

#include "fake_device.h"

namespace esphome::homematicip::testing {

enum class Confirmation { NONE, FIRST, LAST };

/// A device that moves 8 valves. As recorded, it confirms a request first, and then reports the wanted levels of all.
/// Other devices may confirm it later or never.
struct FakeValves : public FakeDevice {
  explicit FakeValves(Radio &radio, Confirmation confirmation = Confirmation::FIRST)
      : FakeDevice(radio, 592), confirmation(confirmation) {
    this->state_channel = 1;
  }
  Bytes status() override {
    this->requests++;
    Bytes positions, states;
    for (uint8_t i = 0; i < 8; i++) {
      positions.insert(positions.end(), {2, uint8_t(i + 1), this->levels[i]});
      states.insert(states.end(), {6, uint8_t(i + 1), uint8_t(this->levels[i] == 0xFF ? 0xE0 : 0x80)});
    }
    for (Bytes message : {positions, states, Bytes{13, 0, 0}}) {
      message.insert(message.begin(), {0x85, this->sequence++, 0, 0x4E});
      this->plan.push_back({this->radio.now + 60, message});
    }
    return {};
  }
  Bytes command(const Bytes &command, uint32_t now) override {
    EXPECT_EQ(command.size(), 3u);
    EXPECT_EQ(command[0], 2);
    this->levels.at(command[1] - 1) = command[2];
    this->set_at.at(command[1] - 1) = now;
    return {};
  }
  void act(uint32_t now) override {
    const auto is_confirmation = [](const auto &planned) { return planned.second[0] == 0x02; };
    if (this->confirmation == Confirmation::NONE) {
      std::erase_if(this->plan, is_confirmation);
    } else if (this->confirmation == Confirmation::FIRST) {
      std::stable_partition(this->plan.begin(), this->plan.end(), is_confirmation);
    }
    for (uint8_t i = 0; i < 8; i++) {
      if (this->closes_valves && this->levels[i] != 0xFF && now - this->set_at[i] > 13 * 60 * 1000)
        this->levels[i] = 0;
    }
  }
  Confirmation confirmation;
  std::array<uint8_t, 8> levels{0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  std::array<uint32_t, 8> set_at{};
  int requests{0};
  bool closes_valves{false};  // By itself, some time after the last command
};

}  // namespace esphome::homematicip::testing
