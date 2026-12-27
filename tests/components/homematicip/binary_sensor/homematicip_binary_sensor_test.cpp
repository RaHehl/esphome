#ifdef USE_HOST
#include "../fake_device.h"

#include <cmath>

#include "esphome/components/homematicip/binary_sensor/homematicip_binary_sensor.h"

namespace esphome::homematicip::testing {

/// As recorded: it hears a reply to its regular messages, and after a change also what follows in the next moment.
struct FakeContact : public FakeDevice {
  explicit FakeContact(Radio &radio) : FakeDevice(radio, 257) { this->state_channel = 1; }
  Bytes status() override {
    return {
        uint8_t(this->has_low_battery ? 0x80 : 0), 0x80, 2, 1, uint8_t(this->is_open ? 200 : 0), 3, 0, 0x19, 6, 0, 0};
  }
  Bytes command(const Bytes & /*command*/, uint32_t /*now*/) override { return {}; }
  void receive(const Bytes &packet, uint32_t now) override {
    const bool is_waiting = !this->paired || this->send_again != 0;
    if (!is_waiting && (this->is_regular || now - this->awake_at > 300)) {
      this->missed++;
      return;
    }
    this->awake_at = now;
    FakeDevice::receive(packet, now);
  }
  void act(uint32_t now) override {
    if (this->tries_left > 0 && this->send_again != 0 && now >= this->send_again && --this->tries_left == 0)
      this->send_again = 0;  // It gives up, and sleeps until the next message
  }
  void move(bool is_open) {
    this->is_open = is_open;
    this->tell(0x85);
  }
  /// Every two or three minutes. It wants no answer.
  void tell_regularly() { this->tell(0x05); }
  void tell(uint8_t kind) {
    Bytes message = this->status();
    message.insert(message.begin(), {kind, this->sequence++});
    this->awake_at = this->radio.now;
    this->is_regular = kind == 0x05;
    this->tries_left = 4;
    this->send(Content::CONTENT_APPLICATION, message, 0);
  }
  bool is_open{false};
  bool has_low_battery{false};
  bool is_regular{false};
  int tries_left{0};
  uint32_t awake_at{0};
  int missed{0};
};

struct Contact {
  bool on_status(const Status &status) {
    this->failures += status.message.empty();
    return publish_opening(&this->opening, status, 1) || publish_low_battery(&this->low_battery, status);
  }
  binary_sensor::BinarySensor opening, low_battery;
  int failures{0};
};

static float signal;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

class ContactTest : public AccessPointTest {
 protected:
  void create() override {
    this->radio_.devices = {&this->contact_};
    this->device_ = std::make_unique<Device>(DEVICE, 257, 1, true);
    this->device_->set_contact_publisher([](float rssi) { signal = rssi; });
    this->hub_->register_device(this->device_.get());
    this->entity_ = std::make_unique<Contact>();
    this->add_entity_(this->device_.get(), this->entity_.get());
  }
  void pair_() { AccessPointTest::pair_(this->contact_); }
  bool has_state_() const { return this->entity_->opening.has_state(); }
  bool is_open_() const { return this->entity_->opening.state; }
  void replay_(const Bytes &recording, uint32_t after = 0) {
    this->radio_.waiting.emplace_back(this->radio_.now + after, recording);
  }

  FakeContact contact_{this->radio_};
  std::unique_ptr<Device> device_;
  std::unique_ptr<Contact> entity_;
};

TEST_F(ContactTest, ReportsEachChange) {
  this->pair_();
  for (const bool is_open : {true, false, true, false}) {
    this->contact_.move(is_open);
    this->run_(600);
    EXPECT_EQ(this->is_open_(), is_open);
    this->run_(60000);
  }
  EXPECT_EQ(this->contact_.answers.size(), 4u);
  EXPECT_EQ(this->contact_.counter_requests, 1);
  EXPECT_FLOAT_EQ(signal, -60);
}

TEST_F(ContactTest, WarnsAboutTheBattery) {
  this->pair_();
  this->contact_.move(true);
  this->run_(1000);
  EXPECT_FALSE(this->entity_->low_battery.state);
  this->contact_.has_low_battery = true;
  this->contact_.tell_regularly();
  this->run_(3600000);
  EXPECT_FALSE(this->has_state_());
  EXPECT_TRUE(this->entity_->low_battery.state);
}

TEST_F(ContactTest, IsLeftAloneWhileItSleeps) {
  this->pair_();
  this->contact_.move(true);
  this->run_(5000);
  this->contact_.missed = 0;
  const size_t sent = this->radio_.sent.size();
  this->radio_.waiting.emplace_back(0, to_packet(this->contact_.pairing_request()));  // By someone else
  this->run_(600000);
  EXPECT_EQ(this->radio_.sent.size(), sent);
  EXPECT_EQ(this->contact_.missed, 0);
  EXPECT_EQ(this->entity_->failures, 0);
}

// The access point does not know then whether the message is a recording
TEST_F(ContactTest, TheFirstMessageAfterARestartCounts) {
  this->pair_();
  for (const bool is_open : {true, false, true}) {
    this->restart_();
    EXPECT_FALSE(this->has_state_());
    this->contact_.move(is_open);
    this->run_(1000);
    EXPECT_TRUE(this->has_state_());
    EXPECT_EQ(this->is_open_(), is_open);
  }
  this->restart_();
  const size_t sent = this->radio_.sent.size();
  this->contact_.tell_regularly();
  this->run_(3000);
  EXPECT_TRUE(this->has_state_());
  EXPECT_TRUE(this->is_open_());
  EXPECT_EQ(this->contact_.missed, 0);
  EXPECT_EQ(this->radio_.sent.size() - sent, 2u);  // A request for the counter and an acknowledgement
}

// As recorded when a magnet passed by
TEST_F(ContactTest, TwoQuickChanges) {
  this->pair_();
  for (int i = 0; i < 3; i++) {
    this->contact_.move(false);
    this->run_(270);
    this->contact_.move(true);
    this->run_(1000);
    EXPECT_TRUE(this->is_open_());
  }
}

TEST_F(ContactTest, ARecordingChangesNothing) {
  this->pair_();
  this->contact_.move(true);
  const Bytes recording = to_packet(this->contact_.last);
  this->run_(5000);
  this->contact_.move(false);
  this->run_(5000);
  this->replay_(recording);
  this->run_(5000);
  EXPECT_FALSE(this->is_open_());
  this->restart_();
  this->replay_(recording);
  this->run_(5000);
  EXPECT_FALSE(this->has_state_());
}

// The device proves that it is awake, but not with which message
TEST_F(ContactTest, ARecordingDoesNotReplaceTheRealMessage) {
  this->pair_();
  for (const bool is_lost : {false, true}) {
    int reported = 0;
    for (int after = 40; after < 400; after += 5) {
      this->contact_.move(true);
      const Bytes recording = to_packet(this->contact_.last);
      this->restart_();
      this->contact_.move(false);
      this->radio_.lose_from_device = is_lost;
      this->replay_(recording, after);
      this->run_(3000);
      this->radio_.lose_from_device = 0;
      EXPECT_FALSE(this->has_state_() && this->is_open_()) << after;
      reported += this->has_state_();
    }
    EXPECT_GE(reported, 40);
  }
}

TEST_F(ContactTest, IsUnknownWhenItFallsSilent) {
  this->pair_();
  this->contact_.move(true);
  for (int i = 0; i < 30; i++) {
    this->run_(i % 10 == 9 ? 840000 : 160000);  // Some are lost
    EXPECT_TRUE(this->has_state_());
    this->contact_.tell_regularly();
  }
  const Bytes recording = to_packet(this->contact_.last);
  EXPECT_EQ(this->entity_->failures, 0);
  for (int i = 0; i < 2; i++) {
    this->run_(16 * 60000);
    EXPECT_FALSE(this->has_state_());
    EXPECT_TRUE(std::isnan(signal));
    this->replay_(recording);
    this->replay_(
        to_packet(Frame::encrypted(DEVICE, ACCESS_POINT, Content::CONTENT_APPLICATION, Bytes{1, 2, 3}, 1, Key{})),
        1000);
    this->run_(3600000);
    EXPECT_FALSE(this->has_state_());
    EXPECT_TRUE(std::isnan(signal));
    EXPECT_EQ(this->entity_->failures, i + 1);  // Only once
    this->contact_.tell_regularly();
    this->run_(1000);
    EXPECT_TRUE(this->has_state_());
    EXPECT_FLOAT_EQ(signal, -60);
  }
}

// Such as with an empty battery, or if it was reset or never paired
TEST_F(ContactTest, IsAlsoNotReachableAfterARestart) {
  signal = 0;
  this->start_();
  this->run_(1000);
  EXPECT_TRUE(std::isnan(signal));
  EXPECT_FALSE(this->device_->is_paired());
  this->pair_();
  for (const bool is_reset : {false, true}) {
    this->restart_();
    signal = 0;
    if (is_reset) {
      this->contact_.forget();
      this->contact_.next_request = this->radio_.now;
    }
    this->run_(16 * 60000);
    EXPECT_TRUE(std::isnan(signal));
    EXPECT_EQ(this->device_->is_paired(), !is_reset);
  }
}

TEST_F(ContactTest, ItsCounterMayStartLowerAfterAChangeOfTheBattery) {
  this->pair_();
  this->contact_.move(true);
  this->run_(16 * 60000);
  this->contact_.counter -= 1000;
  this->contact_.move(false);
  this->run_(1000);
  EXPECT_TRUE(this->has_state_());
  EXPECT_FALSE(this->is_open_());
}

TEST_F(ContactTest, WorksWithBadReception) {
  this->pair_();
  this->radio_.loss = 0.2;
  int right = 0;
  for (int i = 0; i < 200; i++) {
    if (i % 10 == 0)
      this->restart_();
    this->contact_.move(i % 2 == 0);
    this->run_(10000);
    right += this->has_state_() && this->is_open_() == (i % 2 == 0);
  }
  EXPECT_GE(right, 185);
}

}  // namespace esphome::homematicip::testing
#endif  // USE_HOST
