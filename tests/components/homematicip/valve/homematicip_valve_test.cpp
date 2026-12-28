#ifdef USE_HOST
#include "../fake_valves.h"

#include "esphome/components/homematicip/valve/homematicip_valve.h"

namespace esphome::homematicip::testing {

class ValveTest : public AccessPointTest {
 protected:
  void create() override {
    this->radio_.devices = {&this->motors_};
    this->device_ = std::make_unique<Device>(DEVICE, 592, 1);
    this->hub_->register_device(this->device_.get());
    for (uint8_t i = 0; i < 8; i++) {
      this->valves_[i] = std::make_unique<HomematicIPValve>(this->device_.get(), i + 1);
      this->add_entity_(this->device_.get(), this->valves_[i].get());
    }
  }
  void move_(uint8_t index, float position) { this->valves_[index]->make_call().set_position(position).perform(); }
  void pair_() {
    this->motors_.levels.fill(0);
    AccessPointTest::pair_(this->motors_);
    this->run_(3000);
    this->motors_.commands = 0;
    this->motors_.requests = 0;
  }

  FakeValves motors_{this->radio_};
  std::unique_ptr<Device> device_;
  std::array<std::unique_ptr<HomematicIPValve>, 8> valves_;
};

TEST_F(ValveTest, MovesAValve) {
  this->pair_();
  EXPECT_EQ(this->valves_[2]->position, 0);
  this->move_(2, 0.75f);
  this->run_(3000);
  EXPECT_EQ(this->motors_.levels, (std::array<uint8_t, 8>{0, 0, 150}));
  EXPECT_FLOAT_EQ(this->valves_[2]->position, 0.75f);
  EXPECT_EQ(this->valves_[1]->position, 0);
}

TEST_F(ValveTest, MovesAllAtOnceAndAsksOnce) {
  this->pair_();
  for (uint8_t i = 0; i < 8; i++)
    this->move_(i, (i + 1) / 10.0f);
  this->run_(5000);
  EXPECT_EQ(this->motors_.levels, (std::array<uint8_t, 8>{20, 40, 60, 80, 100, 120, 140, 160}));
  EXPECT_EQ(this->motors_.commands, 8);
  EXPECT_EQ(this->motors_.requests, 1);
  for (uint8_t i = 0; i < 8; i++)
    EXPECT_FLOAT_EQ(this->valves_[i]->position, (i + 1) / 10.0f);
}

TEST_F(ValveTest, OnlyTheLastPositionCounts) {
  this->pair_();
  std::mt19937 random{1};
  for (int i = 0; i < 40; i++) {
    std::array<uint8_t, 8> wanted = this->motors_.levels;
    for (int j = 0; j < 10; j++) {
      const uint8_t index = random() % 8;
      wanted[index] = random() % 201;
      this->move_(index, wanted[index] / 200.0f);
      this->run_(random() % 200);
    }
    this->run_(4 * 60 * 1000);  // More often, the airtime is used up
    ASSERT_EQ(this->motors_.levels, wanted) << i;
    for (uint8_t j = 0; j < 8; j++)
      ASSERT_FLOAT_EQ(this->valves_[j]->position, wanted[j] / 200.0f) << i;
  }
}

// Also if that happens while the first command is sent, or while it is lost
TEST_F(ValveTest, CanMoveBackAtOnce) {
  this->pair_();
  for (const double loss : {0, 1}) {
    for (int delay = 0; delay < 300; delay += 7) {
      this->radio_.loss = loss;
      this->move_(0, 1);
      this->run_(delay);
      this->move_(0, 0.5f);
      this->run_(delay);
      this->move_(0, 1);
      this->run_(10000);
      this->radio_.loss = 0;
      this->move_(0, 0.25f);
      this->run_(5 * 60 * 1000);  // More often, the airtime is used up
      ASSERT_EQ(this->motors_.levels, (std::array<uint8_t, 8>{50})) << loss << " " << delay;
    }
  }
}

// Then a command can get lost, but the next one works
TEST_F(ValveTest, WorksWithABadConnection) {
  this->pair_();
  std::mt19937 random{1};
  this->radio_.loss = 0.2;
  int lost = 0;
  for (int i = 0; i < 60; i++) {
    const uint8_t index = random() % 8, level = random() % 201;
    int tries = 0;
    do {
      ASSERT_LT(tries++, 5) << i;
      this->move_(index, level / 200.0f);
      this->run_(3 * 60 * 1000);
    } while (this->motors_.levels[index] != level || lroundf(this->valves_[index]->position * 200) != level);
    lost += tries - 1;
  }
  EXPECT_LE(lost, 10);
}

// The device closes it, unless something sets it again, such as an automation
TEST_F(ValveTest, StaysOpenOnlyIfItIsSetAgain) {
  this->pair_();
  this->motors_.closes_valves = true;
  this->move_(1, 0.5f);
  for (int i = 0; i < 12; i++) {
    this->move_(0, 1);
    this->run_(5 * 60 * 1000);
    ASSERT_EQ(this->motors_.levels[0], 200) << i;
  }
  EXPECT_EQ(this->motors_.levels[1], 0);
  EXPECT_EQ(this->motors_.commands, 13);
}

// As a controller may set it
TEST_F(ValveTest, SendsTheSamePositionOnlyNowAndThen) {
  this->pair_();
  for (int i = 0; i < 60 * 60; i++) {
    this->move_(0, 0.5f);
    this->run_(1000);
  }
  EXPECT_NEAR(this->motors_.commands, 15, 1);
  EXPECT_EQ(this->motors_.levels[0], 100);
}

TEST_F(ValveTest, LeavesAirtimeIfAllPositionsChangeAllTheTime) {
  this->pair_();
  std::array<uint8_t, 8> wanted;
  for (int i = 0; i < 6 * 60; i++) {
    for (uint8_t j = 0; j < 8; j++) {
      wanted[j] = 1 + (i * 7 + j * 11) % 200;
      this->move_(j, wanted[j] / 200.0f);
    }
    this->run_(20000);
    ASSERT_LT(this->hub_->airtime_percent(), 75) << i;
  }
  this->run_(60 * 60 * 1000);
  EXPECT_EQ(this->motors_.levels, wanted);
}

TEST_F(ValveTest, LeavesAirtimeIfAllPositionsAreSetAgainAllTheTime) {
  this->pair_();
  for (int i = 0; i < 2 * 60 * 60; i++) {
    for (uint8_t j = 0; j < 8; j++)
      this->move_(j, 1);
    this->run_(1000);
  }
  EXPECT_LT(this->hub_->airtime_percent(), 30);
  for (const auto &valve : this->valves_)
    EXPECT_EQ(valve->position, 1);
}

TEST_F(ValveTest, ShowsThatTheDeviceClosedIt) {
  this->pair_();
  this->move_(0, 1);
  this->run_(3000);
  this->motors_.levels[0] = 0;
  this->motors_.send(Content::CONTENT_APPLICATION, {0x85, this->motors_.sequence++, 0, 0x4E, 2, 1, 0}, 0);
  this->run_(3000);
  EXPECT_EQ(this->valves_[0]->position, 0);
  this->move_(0, 1);  // Although that was the last one that was set
  this->run_(3000);
  EXPECT_EQ(this->motors_.levels[0], 200);
  EXPECT_EQ(this->valves_[0]->position, 1);
}

// As with its buttons, or to keep it from getting stuck
TEST_F(ValveTest, ClosesWhatTheDeviceOpened) {
  this->pair_();
  this->motors_.levels[0] = 200;
  this->motors_.send(Content::CONTENT_APPLICATION, {0x85, this->motors_.sequence++, 0, 0x4E, 2, 1, 200}, 0);
  this->run_(3000);
  EXPECT_EQ(this->valves_[0]->position, 1);
  this->move_(0, 0);
  this->run_(3000);
  EXPECT_EQ(this->motors_.levels[0], 0);
  EXPECT_EQ(this->valves_[0]->position, 0);
}

TEST_F(ValveTest, ForgetsThePositionsWhenItIsUnpaired) {
  this->pair_();
  this->move_(0, 1);
  this->run_(10000);
  this->hub_->unpair(1);
  this->motors_.send(Content::CONTENT_APPLICATION, {0x05, this->motors_.sequence++, 0, 0x4E, 13, 0, 0}, 0);
  this->run_(10000);
  ASSERT_FALSE(this->motors_.paired);
  this->motors_.levels.fill(0);
  this->hub_->pair(1, QR_CODE);
  this->motors_.next_request = this->radio_.now + 1;
  this->run_(60 * 60 * 1000);
  ASSERT_TRUE(this->motors_.paired);
  EXPECT_EQ(this->motors_.levels, (std::array<uint8_t, 8>{}));
}

TEST_F(ValveTest, IgnoresWhatIsNoPosition) {
  this->pair_();
  this->move_(0, 0.5f);
  this->run_(10000);
  this->move_(0, NAN);
  this->run_(10000);
  EXPECT_EQ(this->motors_.levels, (std::array<uint8_t, 8>{100}));
}

// It shows the old position until then
TEST_F(ValveTest, SendsALostPositionLater) {
  this->pair_();
  int published = 0;
  this->valves_[0]->add_on_state_callback([&published]() { published++; });
  for (const float position : {1.0f, 0.0f}) {
    const uint8_t before = this->motors_.levels[0];
    this->radio_.loss = 1;
    published = 0;
    this->move_(0, position);
    this->run_(10000);
    EXPECT_GT(published, 0);
    EXPECT_EQ(this->valves_[0]->position, before / 200.0f);
    EXPECT_EQ(this->motors_.levels[0], before);
    this->radio_.loss = 0;
    this->run_(6 * 60 * 1000);
    EXPECT_EQ(this->motors_.levels[0], position * 200);
    EXPECT_EQ(this->valves_[0]->position, position);
  }
  // At once if the device sends something
  this->radio_.loss = 1;
  this->move_(1, 1);
  this->run_(10000);
  this->radio_.loss = 0;
  this->motors_.send(Content::CONTENT_APPLICATION, {0x05, this->motors_.sequence++, 0, 0x4E, 13, 0, 0}, 0);
  this->run_(5000);
  EXPECT_EQ(this->motors_.levels, (std::array<uint8_t, 8>{0, 200}));
}

TEST_F(ValveTest, TriesAgainAtOnce) {
  this->pair_();
  for (int i = 0; i < 10; i++) {
    this->run_(i * 17000);
    const float position = this->motors_.levels[0] == 0 ? 1 : 0;
    this->radio_.loss = 1;
    this->move_(0, position);
    this->run_(5000);
    this->radio_.loss = 0;
    this->move_(0, position);
    this->run_(5000);
    ASSERT_EQ(this->motors_.levels[0], position * 200) << i;
  }
}

// Also when the others use up what they may
TEST_F(ValveTest, ClosesWithoutWaiting) {
  this->pair_();
  for (int step = 0; step < 6 * 60; step++) {
    for (uint8_t i = 0; i < 8; i++)
      this->move_(i, (step / 10 + i) % 4 == 0 ? 0 : (1 + (step * 7 + i * 11) % 200) / 200.0f);
    this->run_(60000);
    for (uint8_t i = 0; i < 8; i++) {
      if ((step / 10 + i) % 4 == 0)
        ASSERT_EQ(this->motors_.levels[i], 0) << step;
    }
  }
}

TEST_F(ValveTest, AReportDoesNotReplaceANewPosition) {
  this->pair_();
  for (int delay = 0; delay < 200; delay += 5) {
    const float position = this->motors_.levels[0] == 0 ? 1 : 0;
    this->motors_.send(Content::CONTENT_APPLICATION,
                       {0x05, this->motors_.sequence++, 0, 0x4E, 2, 1, this->motors_.levels[0]}, 0);
    this->run_(delay);
    this->move_(0, position);
    this->run_(3 * 60 * 1000);
    ASSERT_EQ(this->motors_.levels[0], position * 200) << delay;
    ASSERT_EQ(this->valves_[0]->position, position) << delay;
  }
}

TEST_F(ValveTest, KeepsThePositionWhileItIsNotKnown) {
  this->pair_();
  this->move_(0, 0.5f);
  this->run_(10000);
  this->motors_.send(Content::CONTENT_APPLICATION, {0x85, this->motors_.sequence++, 0, 0x4E, 2, 1, 0xFF}, 0);
  this->run_(1000);
  EXPECT_EQ(this->valves_[0]->position, 0.5f);
}

TEST_F(ValveTest, ARefusedPositionChangesNothing) {
  this->pair_();
  this->motors_.refuses = true;
  this->move_(0, 1);
  this->move_(1, 1);
  this->run_(10000);
  EXPECT_EQ(this->motors_.levels, (std::array<uint8_t, 8>{}));
  this->motors_.refuses = false;
  this->run_(10 * 60 * 1000);
  EXPECT_EQ(this->motors_.levels, (std::array<uint8_t, 8>{}));
}

}  // namespace esphome::homematicip::testing
#endif  // USE_HOST
