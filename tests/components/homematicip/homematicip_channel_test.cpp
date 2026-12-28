#ifdef USE_HOST
#include "fake_device.h"

namespace esphome::homematicip::testing {

/// Reports only changes, so a new value is seen only if the hub asks for its channel.
struct FakeChannels : public FakeDevice {
  explicit FakeChannels(Radio &radio) : FakeDevice(radio, 592) { this->state_channel = 1; }
  Bytes status() override { return {0x00, 0x80, 6, 1, 0x80}; }
  Bytes channel_status(uint8_t channel) override {
    this->asked.push_back(channel);
    return {0x00, 0x80, 2, channel, this->positions[channel - 1], 6, channel, 0x80};
  }
  Bytes command(const Bytes & /*command*/, uint32_t /*now*/) override { return {}; }
  std::array<uint8_t, 8> positions{0, 20, 40, 60, 80, 100, 120, 200};
  std::vector<uint8_t> asked;
};

class ChannelTest : public AccessPointTest {
 protected:
  void create() override {
    this->radio_.devices = {&this->valves_};
    this->device_ = std::make_unique<Device>(DEVICE, 592, 1);
    for (uint8_t channel = 1; channel <= 8; channel++)
      this->device_->add_status_channel(channel);
    this->hub_->register_device(this->device_.get());
    this->positions_.fill(0xFF);
    this->add_entity_(this->device_.get(), this);
  }

 public:
  bool on_status(const Status &status) {
    for (uint8_t channel = 1; channel <= 8; channel++) {
      const auto value = status.find(2, channel);
      if (!value.empty())
        this->positions_[channel - 1] = value[0];
    }
    return false;
  }

 protected:
  FakeChannels valves_{this->radio_};
  std::unique_ptr<Device> device_;
  std::array<uint8_t, 8> positions_{};
};

TEST_F(ChannelTest, AsksForEachChannelOnceAfterARestart) {
  this->pair_(this->valves_);
  this->restart_();
  this->valves_.asked.clear();
  this->run_(10000);
  EXPECT_EQ(this->valves_.asked, (std::vector<uint8_t>{1, 2, 3, 4, 5, 6, 7, 8}));
  EXPECT_EQ(this->positions_, this->valves_.positions);
}

TEST_F(ChannelTest, KnowsAllChannelsWithABadConnection) {
  this->pair_(this->valves_);
  this->radio_.loss = 0.1;
  for (int i = 0; i < 50; i++) {
    this->restart_();
    this->run_(30000);
    EXPECT_EQ(this->positions_, this->valves_.positions);
  }
}

// It asks again for what may have changed in the meantime
TEST_F(ChannelTest, AsksForAllChannelsWhenTheDeviceIsBack) {
  this->pair_(this->valves_);
  this->radio_.loss = 1;
  this->device_->send_command({2, 2, 0});
  this->run_(10000);
  this->radio_.loss = 0;
  this->valves_.positions.fill(10);
  this->valves_.report();
  this->run_(10000);
  EXPECT_EQ(this->positions_, this->valves_.positions);
}

TEST_F(ChannelTest, DoesNotAskASilentDeviceForever) {
  this->pair_(this->valves_);
  this->valves_.only_acknowledges = true;
  this->restart_();
  this->run_(10000);
  const size_t sent = this->radio_.sent.size();
  this->run_(10 * 60 * 1000);
  EXPECT_EQ(this->radio_.sent.size(), sent);
}

}  // namespace esphome::homematicip::testing
#endif  // USE_HOST
