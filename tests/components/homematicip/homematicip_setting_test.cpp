#ifdef USE_HOST
#include "fake_device.h"

namespace esphome::homematicip::testing {

struct ConfigurableDevice : public FakeDevice {
  explicit ConfigurableDevice(Radio &radio) : FakeDevice(radio, 354) {}
  Bytes status() override { return {0x02, 0x80, 8, 3, 0, 4, 0}; }
  Bytes command(const Bytes & /*command*/, uint32_t /*now*/) override { return this->status(); }
};

// The generated publishers are plain functions
static std::vector<uint16_t> locks;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
static std::vector<uint16_t> times;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

class SettingTest : public AccessPointTest {
 protected:
  void create() override {
    locks.clear();
    times.clear();
    this->radio_.devices = {&this->memory_};
    this->device_ = std::make_unique<Device>(DEVICE, 354, 3);
    this->lock_ = std::make_unique<Setting>(this->device_.get(), 0, 0, 13, 1);
    this->time_ = std::make_unique<Setting>(this->device_.get(), 3, 1, 0x9D, 2);
    this->time_->set_initial(0x40B0);
    this->lock_->set_value_publisher([](uint16_t value) { locks.push_back(value); });
    this->time_->set_value_publisher([](uint16_t value) { times.push_back(value); });
    this->hub_->register_device(this->device_.get());
  }
  void pair_() { AccessPointTest::pair_(this->memory_); }
  void pair_again_() {
    this->memory_.forget();
    this->memory_.memory.clear();
    this->hub_->pair(1, QR_CODE);
    this->memory_.next_request = this->radio_.now + 1;
    while (!this->memory_.paired)
      this->run_(1);
  }
  uint16_t stored_time_() { return this->memory_.memory[{3, 1, 0x9D}] << 8 | this->memory_.memory[{3, 1, 0x9E}]; }

  ConfigurableDevice memory_{this->radio_};
  std::unique_ptr<Device> device_;
  std::unique_ptr<Setting> lock_;
  std::unique_ptr<Setting> time_;
  const std::array<uint8_t, 3> lock_address_{0, 0, 13};
};

TEST_F(SettingTest, SendsOnlyWhatIsSet) {
  this->pair_();
  EXPECT_EQ(this->stored_time_(), 0x40B0);  // 17.6 s, as recorded
  EXPECT_EQ(times, (std::vector<uint16_t>{0x40B0}));
  EXPECT_FALSE(this->memory_.memory.contains(this->lock_address_));
  EXPECT_TRUE(locks.empty());
  this->lock_->set(1);
  this->run_(3000);
  EXPECT_EQ(this->memory_.memory[this->lock_address_], 1);
  EXPECT_EQ(locks, (std::vector<uint16_t>{1}));
  EXPECT_EQ(this->memory_.stored, 2);
  // Nothing again after a restart, but the values are known
  this->restart_();
  EXPECT_EQ(locks, (std::vector<uint16_t>{1}));
  this->run_(10000);
  EXPECT_EQ(this->memory_.stored, 2);
}

TEST_F(SettingTest, SendsThemAgainAfterAReset) {
  this->pair_();
  this->lock_->set(1);
  this->time_->set(0x428A);
  this->run_(5000);
  this->pair_again_();
  this->run_(10000);
  EXPECT_EQ(this->memory_.memory[this->lock_address_], 1);
  EXPECT_EQ(this->stored_time_(), 0x428A);
}

TEST_F(SettingTest, SendsThemAgainAlsoWhenTheConfirmationOfThePairingIsLost) {
  this->pair_();
  this->lock_->set(1);
  this->run_(5000);
  this->pair_again_();
  this->device_->read_settings(0, 0);  // So the hub asks for the counter
  for (int i = 0; i < 2000; i++) {
    this->run_(1);
    std::erase_if(this->radio_.waiting, [](const auto &waiting) {
      Frame frame;
      return frame.decode(waiting.second) && frame.is_encrypted() &&
             frame.content() == Content::CONTENT_NETWORK_MANAGEMENT;
    });
  }
  this->run_(10000);
  EXPECT_EQ(this->memory_.memory[this->lock_address_], 1);
}

// At any moment, also between the two bytes of a value
TEST_F(SettingTest, NeverLeavesHalfAValue) {
  this->pair_();
  uint16_t value = 0x40B0;
  for (uint32_t after = 0; after < 900; after += 20) {
    value ^= 0x023A;  // Both bytes change
    const uint16_t before = this->stored_time_();
    this->time_->set(value);
    for (uint32_t i = 0; i < after; i++) {
      this->run_(1);
      ASSERT_TRUE(this->stored_time_() == before || this->stored_time_() == value) << after;
    }
    this->restart_(0);
    this->run_(5000);
    ASSERT_EQ(this->stored_time_(), value) << after;
    ASSERT_EQ(times.back(), value) << after;
  }
}

TEST_F(SettingTest, TheLastValueCounts) {
  this->pair_();
  for (uint32_t pause = 0; pause < 900; pause += 10) {
    delay(60000);  // Otherwise the airtime would be used up
    this->lock_->set(1);
    this->run_(pause);
    this->lock_->set(0);
    this->run_(5000);
    ASSERT_EQ(this->memory_.memory[this->lock_address_], 0) << pause;
    ASSERT_EQ(locks.back(), 0) << pause;
  }
}

TEST_F(SettingTest, StartsAgainAfterAPowerFailure) {
  this->pair_();
  this->lock_->set(1);
  this->memory_.not_stored.clear();
  while (this->memory_.not_stored.empty())
    this->run_(1);
  this->memory_.is_configured = this->memory_.knows_counter = false;
  this->memory_.not_stored.clear();
  this->memory_.report(this->radio_.now + 2000);
  this->run_(20000);
  EXPECT_EQ(this->memory_.memory[this->lock_address_], 1);
}

TEST_F(SettingTest, GivesUpIfTheDeviceStopsToAnswer) {
  this->pair_();
  for (const uint8_t kind : {5, 8, 6}) {
    this->memory_.deaf_to = kind;
    this->lock_->set(1);
    this->run_(60000);
    const size_t sent = this->radio_.sent.size();
    this->run_(600000);
    EXPECT_EQ(this->radio_.sent.size(), sent);
    EXPECT_TRUE(locks.empty());
  }
}

TEST_F(SettingTest, WaitsForADeviceThatIsBusy) {
  this->memory_.only_acknowledges = true;
  this->pair_();
  EXPECT_NE(this->stored_time_(), 0x40B0);
  this->memory_.only_acknowledges = false;
  this->run_(16 * 60 * 1000);
  EXPECT_EQ(this->stored_time_(), 0x40B0);
}

TEST_F(SettingTest, KeepsTheOldValueIfTheNewOneIsRefused) {
  this->pair_();
  this->memory_.refuses = true;
  this->time_->set(0x428A);
  this->run_(5000);
  EXPECT_EQ(times.back(), 0x40B0);
  this->memory_.refuses = false;
  this->pair_again_();
  this->run_(10000);
  EXPECT_EQ(this->stored_time_(), 0x40B0);
}

TEST_F(SettingTest, SharesAValue) {
  this->pair_();
  this->lock_->set(0x80);
  this->lock_->set_bits(0x7F, 0xFF);
  this->run_(3000);
  EXPECT_EQ(locks.back(), 0xFF);
  this->lock_->set_bits(0x80, 0);
  this->run_(3000);
  EXPECT_EQ(this->memory_.memory[this->lock_address_], 0x7F);
}

TEST_F(SettingTest, ReadsWhatTheDeviceChanged) {
  this->pair_();
  this->memory_.memory[{3, 1, 0x9D}] = 0x06;
  this->memory_.memory[{3, 1, 0x9E}] = 0xDF;
  this->memory_.memory[{3, 1, 0xB0}] = 0xFF;      // Which no entity needs
  this->memory_.memory[this->lock_address_] = 1;  // In another list
  this->device_->read_settings(3, 1);
  this->run_(3000);
  EXPECT_EQ(times.back(), 0x06DF);
  EXPECT_TRUE(locks.empty());
  this->pair_again_();
  this->run_(10000);
  EXPECT_EQ(this->stored_time_(), 0x06DF);
}

// At any moment, also when the device just stored it
TEST_F(SettingTest, TheSameValueCanBeSetAgain) {
  this->pair_();
  for (uint32_t pause = 0; pause < 900; pause += 3) {
    delay(60000);  // Otherwise the airtime would be used up
    this->lock_->set(pause % 2);
    this->run_(pause);
    this->lock_->set(pause % 2);
    this->run_(3000);
    ASSERT_EQ(this->memory_.memory[this->lock_address_], pause % 2) << pause;
    ASSERT_EQ(locks.back(), pause % 2) << pause;
  }
}

TEST_F(SettingTest, ARefusedInitialValueIsTriedAgainAfterPairing) {
  this->memory_.refuses = true;
  this->pair_();
  this->run_(5000);
  EXPECT_EQ(this->memory_.stored, 0);
  const size_t sent = this->radio_.sent.size();
  this->run_(60000);
  EXPECT_EQ(this->radio_.sent.size(), sent);
  this->restart_();
  this->memory_.refuses = false;
  this->pair_again_();
  this->run_(10000);
  EXPECT_EQ(this->stored_time_(), 0x40B0);
}

TEST_F(SettingTest, IgnoresOtherValuesThatItReads) {
  this->pair_();
  this->lock_->set(1);
  this->run_(3000);
  const size_t before = times.size();
  const auto read = [this](Bytes values) {
    this->device_->read_settings(3, 1);
    this->run_(3000);
    values.insert(values.begin(), {0x01, this->memory_.last_number});
    this->memory_.send(Content::CONTENT_APPLICATION, values, 0);
    this->run_(500);
  };
  this->memory_.memory.erase({3, 1, 0x9E});  // Half a value
  read({4, 0x0B, 0, 0, 0, 0, 1, 0xFF, 0x9D, 0x40, 0x9E, 1});
  EXPECT_EQ(times.size(), before);
  read({3, 0x0B, 0, 0, 0, 0, 2, 0xFF, 0x9D, 0x40, 0x9E, 1});
  EXPECT_EQ(times.size(), before);
  EXPECT_EQ(locks.back(), 1);
  // Set by hand at the same time
  this->memory_.memory[{3, 1, 0x9D}] = 0x40;
  this->memory_.memory[{3, 1, 0x9E}] = 0x05;
  this->device_->read_settings(3, 1);
  this->time_->set(0x4032);
  this->run_(5000);
  EXPECT_EQ(times.back(), 0x4032);
  EXPECT_EQ(this->stored_time_(), 0x4032);
}

}  // namespace esphome::homematicip::testing
#endif  // USE_HOST
