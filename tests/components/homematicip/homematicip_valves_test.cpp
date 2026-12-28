#ifdef USE_HOST
#include "fake_device.h"

namespace esphome::homematicip::testing {

enum class Confirmation { NONE, FIRST, LAST };

/// Reports all its values when it is asked, as recorded. It confirms the request first, which other devices may do
/// later or never.
struct FakeValves : public FakeDevice {
  FakeValves(Radio &radio, Confirmation confirmation) : FakeDevice(radio, 592), confirmation(confirmation) {
    this->state_channel = 1;
  }
  Bytes status() override {
    this->requests++;
    const Bytes values[] = {
        {2, 1, 0, 2, 2, 0xFF, 2, 3, 0xFF, 2, 4, 0xFF, 2, 5, 0xFF, 2, 6, 0xFF, 2, 7, 0xFF, 2, 8, 0xFF},
        {6, 1, 0x80, 6, 2, 0xE0, 6, 3, 0xE0, 6, 4, 0xE0, 6, 5, 0xE0, 6, 6, 0xE0, 6, 7, 0xE0, 6, 8, 0xE0},
        {13, 0, 0},
    };
    for (Bytes message : values) {
      message.insert(message.begin(), {0x85, this->sequence++, 0, 0x4E});
      this->plan.push_back({this->radio.now + 60, message});
    }
    return {};  // Then it confirms the request
  }
  Bytes command(const Bytes & /*command*/, uint32_t /*now*/) override { return {}; }
  void act(uint32_t /*now*/) override {
    const auto is_confirmation = [](const auto &planned) { return planned.second[0] == 0x02; };
    if (this->confirmation == Confirmation::NONE) {
      std::erase_if(this->plan, is_confirmation);
    } else if (this->confirmation == Confirmation::FIRST) {
      std::stable_partition(this->plan.begin(), this->plan.end(), is_confirmation);
    }
  }
  Confirmation confirmation;
  int requests{0};
};

class ValvesTest : public AccessPointTest, public ::testing::WithParamInterface<Confirmation> {
 public:
  bool on_status(const Status &status) {
    for (const uint8_t type : {2, 6}) {
      for (uint8_t channel = 1; channel <= 8; channel++) {
        const auto value = status.find(type, channel);
        if (!value.empty())
          this->values_[{type, channel}] = value[0];
      }
    }
    return false;
  }

 protected:
  void create() override {
    this->radio_.devices = {&this->valves_};
    this->device_ = std::make_unique<Device>(DEVICE, 592, 1);
    this->hub_->register_device(this->device_.get());
    this->add_entity_(this->device_.get(), this);
  }

  FakeValves valves_{this->radio_, GetParam()};
  std::unique_ptr<Device> device_;
  std::map<std::array<uint8_t, 2>, uint8_t> values_;
};

TEST_P(ValvesTest, KnowsAllOfThemAfterARestart) {
  this->pair_(this->valves_);
  this->restart_();
  this->values_.clear();
  this->valves_.requests = 0;
  this->run_(10 * 60 * 1000);
  // Its messages must not lead to the next request forever
  EXPECT_EQ(this->valves_.requests, GetParam() == Confirmation::NONE ? 2 : 1);
  EXPECT_EQ(this->values_.size(), 16u);
  EXPECT_EQ((this->values_[{2, 1}]), 0);
  EXPECT_EQ((this->values_[{2, 8}]), 0xFF);
  EXPECT_EQ((this->values_[{6, 1}]), 0x80);
  EXPECT_EQ((this->values_[{6, 8}]), 0xE0);
}

INSTANTIATE_TEST_SUITE_P(Confirmations, ValvesTest,
                         ::testing::Values(Confirmation::NONE, Confirmation::FIRST, Confirmation::LAST));

}  // namespace esphome::homematicip::testing
#endif  // USE_HOST
