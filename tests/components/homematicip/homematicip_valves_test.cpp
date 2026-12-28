#ifdef USE_HOST
#include "fake_valves.h"

namespace esphome::homematicip::testing {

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
