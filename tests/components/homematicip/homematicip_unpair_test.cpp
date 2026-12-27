#ifdef USE_HOST
#include "fake_device.h"

namespace esphome::homematicip::testing {

struct AnyDevice : public FakeDevice {
  explicit AnyDevice(Radio &radio) : FakeDevice(radio, 355) {}
  Bytes status() override { return {0, 0x80, 2, 1, 0}; }
  Bytes command(const Bytes & /*command*/, uint32_t /*now*/) override { return this->status(); }
};

/// With a device that sleeps, or one that always listens.
class UnpairTest : public AccessPointTest, public ::testing::WithParamInterface<bool> {
 protected:
  void create() override {
    this->radio_.devices = {&this->fake_};
    this->device_ = std::make_unique<Device>(DEVICE, 355, 3, this->is_sleeping_());
    this->hub_->register_device(this->device_.get());
  }
  static bool is_sleeping_() { return GetParam(); }
  void pair_and_verify_() {
    this->pair_(this->fake_);
    this->fake_.report();
    this->run_(1000);
    ASSERT_TRUE(this->device_->is_paired());
  }
  void unpair_until_it_is_ready_() {
    this->hub_->unpair(1);
    this->fake_.report();
    for (int i = 0; i < 1000 && !this->fake_.is_ready; i++)
      this->run_(1);
    ASSERT_TRUE(this->fake_.is_ready);
  }

  // Otherwise the device would send its message again instead of listening
  void expect_acknowledgements_() {
    int found = 0;
    for (const Bytes &packet : this->radio_.sent) {
      Frame frame;
      ASSERT_TRUE(frame.decode(packet));
      if (frame.is_acknowledgement() || !frame.is_encrypted() || frame.content() != Content::CONTENT_NETWORK_MANAGEMENT)
        continue;
      EXPECT_TRUE(frame.acknowledges());
      found++;
    }
    EXPECT_EQ(found, 2);
  }

  static inline int lost{0};
  AnyDevice fake_{this->radio_};
  AnyDevice other_{this->radio_};
  std::unique_ptr<Device> device_;
};

INSTANTIATE_TEST_SUITE_P(, UnpairTest, ::testing::Bool(),
                         [](const auto &info) { return info.param ? "Sleeping" : "Listening"; });

TEST_P(UnpairTest, ADeviceCanBePairedAgain) {
  this->pair_and_verify_();
  this->hub_->unpair(1);
  this->run_(2000);
  // One that sleeps does not know it yet
  EXPECT_EQ(this->device_->is_paired(), is_sleeping_());
  if (is_sleeping_())
    this->fake_.report();
  this->run_(2000);
  EXPECT_FALSE(this->fake_.paired);
  EXPECT_FALSE(this->device_->is_paired());

  this->hub_->pair(1, QR_CODE);
  this->run_(20000);
  this->fake_.report();
  this->run_(20000);
  EXPECT_TRUE(this->fake_.paired);
  EXPECT_TRUE(this->device_->is_paired());
  this->expect_unique_counters_();
}

TEST_P(UnpairTest, NothingIsSentToADeviceThatIsGone) {
  this->pair_and_verify_();
  this->unpair_until_it_is_ready_();
  this->device_->send_command({2, 4, 200});  // Too late
  this->run_(1100);
  ASSERT_FALSE(this->fake_.paired);
  EXPECT_EQ(this->fake_.commands, 0);
  this->expect_acknowledgements_();
  const size_t sent = this->radio_.sent.size();
  this->run_(20 * 60 * 1000);
  this->hub_->unpair(1);
  this->run_(3000);
  EXPECT_EQ(this->radio_.sent.size(), sent);
}

TEST_P(UnpairTest, WorksWithABadConnection) {
  for (int i = 0; i < 20; i++) {
    this->radio_.loss = 0;
    this->pair_and_verify_();
    this->hub_->unpair(1);
    this->radio_.loss = 0.4;
    int messages = 0;
    for (; this->fake_.paired && messages < 30; messages++) {
      this->fake_.report();
      this->run_(5000);
    }
    EXPECT_LT(messages, 30);
    this->run_(1000);  // It is saved a bit later
    EXPECT_FALSE(this->device_->is_paired());
  }
}

TEST_P(UnpairTest, RepeatsTheEnd) {
  this->pair_and_verify_();
  this->device_->set_contact_publisher([](float rssi) { lost += std::isnan(rssi); });
  lost = 0;
  this->unpair_until_it_is_ready_();
  this->radio_.lose_from_access_point = 2;
  this->run_(800);
  EXPECT_FALSE(this->fake_.paired);
  this->run_(3000);
  EXPECT_EQ(lost, 1);
}

// Writing takes longer than the device waits for a reply
TEST_P(UnpairTest, SavesNothingBeforeTheEnd) {
  this->pair_and_verify_();
  this->unpair_until_it_is_ready_();
  for (int i = 0; i < 1000 && this->fake_.paired; i++) {
    EXPECT_TRUE(this->device_->is_paired());
    this->run_(1);
  }
  EXPECT_FALSE(this->fake_.paired);
}

TEST_P(UnpairTest, WorksAfterARestart) {
  this->pair_and_verify_();
  this->restart_();
  this->run_(1000);
  this->hub_->unpair(1);
  this->fake_.report();
  this->run_(3000);
  EXPECT_FALSE(this->fake_.paired);
  EXPECT_FALSE(this->device_->is_paired());
  this->expect_unique_counters_();
}

// After bad moments of different lengths, so that the hub sometimes gives up before it is sure
TEST_P(UnpairTest, CanBeAskedTwice) {
  for (int bad_ms = 400; bad_ms < 1700; bad_ms += 100) {
    this->pair_and_verify_();
    this->radio_.loss = 1;
    this->hub_->unpair(1);
    this->run_(bad_ms);
    this->radio_.loss = 0;
    if (is_sleeping_())
      this->fake_.report();
    for (int i = 0; i < 5000 && this->fake_.paired; i++)
      this->run_(1);
    this->run_(50);
    this->hub_->unpair(1);
    this->fake_.next_request = 0;
    this->run_(5000);
    EXPECT_EQ(this->device_->is_paired(), this->fake_.paired) << bad_ms;
    this->fake_.forget();
  }
}

TEST_P(UnpairTest, AnotherDeviceCanTakeTheNumberAtOnce) {
  this->pair_and_verify_();
  this->other_.label = *Label::parse(QR_CODE_2);
  this->unpair_until_it_is_ready_();
  this->hub_->pair(1, QR_CODE_2);
  this->radio_.devices.push_back(&this->other_);
  this->other_.next_request = millis() + 100;
  for (int i = 0; i < 900 && !this->other_.paired; i++)
    this->run_(1);
  ASSERT_TRUE(this->other_.paired);
  this->device_->set_contact_publisher([](float rssi) { lost += std::isnan(rssi); });
  lost = 0;
  this->run_(5000);
  EXPECT_EQ(lost, 0);
  EXPECT_TRUE(this->device_->is_paired());
}

// The device wanted an answer to the message that it was unpaired after
TEST_P(UnpairTest, OldAnswersAreNotSentAfterPairingAgain) {
  this->pair_and_verify_();
  this->hub_->unpair(1);
  this->fake_.press(1);
  this->run_(3000);
  ASSERT_FALSE(this->fake_.paired);
  this->hub_->pair(1, QR_CODE);
  this->run_(15000);
  ASSERT_TRUE(this->fake_.paired);
  this->fake_.answers.clear();
  this->fake_.press(1);
  this->run_(3000);
  EXPECT_EQ(this->fake_.answers, std::vector<uint8_t>{uint8_t(this->fake_.sequence - 1)});
}

// Each frame needs a counter that was never used before
TEST_P(UnpairTest, WaitsForASavedCounter) {
  this->pair_and_verify_();
  this->preferences_.fail();
  this->restart_();
  this->radio_.sent.clear();
  this->hub_->unpair(1);
  this->fake_.report();
  this->run_(3000);
  for (const Bytes &packet : this->radio_.sent) {
    Frame frame;
    ASSERT_TRUE(frame.decode(packet));
    EXPECT_TRUE(frame.is_acknowledgement());
  }
  EXPECT_TRUE(this->fake_.paired);
  this->preferences_.work_again();
  this->run_(11000);
  this->fake_.report();
  this->run_(3000);
  EXPECT_FALSE(this->fake_.paired);
}

// It gave up, but is still paired
TEST_P(UnpairTest, StartsAgainIfTheDeviceMissedTheEnd) {
  this->pair_and_verify_();
  this->unpair_until_it_is_ready_();
  this->radio_.loss = 1;
  this->run_(3000);
  this->fake_.send_again = 0;
  this->radio_.loss = 0;
  EXPECT_TRUE(this->fake_.paired);
  for (int i = 0; i < 3; i++) {
    this->fake_.report();
    this->run_(3000);
  }
  EXPECT_FALSE(this->fake_.paired);
  EXPECT_FALSE(this->device_->is_paired());
}

TEST_P(UnpairTest, OnlyWhenAsked) {
  this->pair_and_verify_();
  this->hub_->unpair(2);
  this->fake_.send(Content::CONTENT_NETWORK_MANAGEMENT, {0xF1}, 0);
  this->run_(3000);
  EXPECT_TRUE(this->device_->is_paired());
  this->fake_.report();
  this->run_(3000);
  EXPECT_TRUE(this->fake_.paired);
  EXPECT_TRUE(this->device_->is_paired());
}

}  // namespace esphome::homematicip::testing
#endif  // USE_HOST
