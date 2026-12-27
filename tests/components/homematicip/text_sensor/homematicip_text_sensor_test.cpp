#ifdef USE_HOST
#include "../fake_device.h"

#include "esphome/components/homematicip/text_sensor/homematicip_text_sensor.h"

namespace esphome::homematicip::testing {

struct SilentDevice : public FakeDevice {
  using FakeDevice::FakeDevice;
  Bytes status() override { return {0x02, 0x80, 8, 3, 0, 4, 0}; }
  Bytes command(const Bytes & /*command*/, uint32_t /*now*/) override { return this->status(); }
};

// The generated publishers are plain functions
static Device *devices[2];                  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
static text_sensor::TextSensor *status[2];  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
static float rssi;                          // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

class ConnectionTest : public AccessPointTest {
 protected:
  void create() override {
    this->radio_.devices = {&this->device_};
    for (size_t i = 0; i < 2; i++) {
      this->connections_[i] = std::make_unique<Device>(i == 0 ? DEVICE : DEVICE_2, i == 0 ? 355 : 288, 3);
      this->hub_->register_device(this->connections_[i].get());
      this->status_[i] = std::make_unique<text_sensor::TextSensor>();
      devices[i] = this->connections_[i].get();
      status[i] = this->status_[i].get();
    }
    devices[0]->set_contact_publisher([](float strength) {
      rssi = strength;
      publish_connection(status[0], strength, devices[0]->is_paired());
    });
    devices[1]->set_contact_publisher(
        [](float strength) { publish_connection(status[1], strength, devices[1]->is_paired()); });
  }
  const std::string &state_(size_t i = 0) const { return this->status_[i]->state; }
  void pair_() { AccessPointTest::pair_(this->device_); }

  SilentDevice device_{this->radio_, 355};
  std::unique_ptr<Device> connections_[2];
  std::unique_ptr<text_sensor::TextSensor> status_[2];
};

TEST_F(ConnectionTest, TellsWhetherADeviceIsPairedAndReachable) {
  this->start_();
  this->run_(10000);
  EXPECT_EQ(this->state_(), "Not paired");
  this->pair_();
  EXPECT_EQ(this->state_(), "Connected");
  EXPECT_EQ(rssi, -60);
  this->radio_.loss = 1;
  devices[0]->send_command({2, 4, 200});
  this->run_(10000);
  EXPECT_EQ(this->state_(), "Not reachable");
  EXPECT_TRUE(std::isnan(rssi));
  this->restart_();
  this->run_(10000);
  EXPECT_EQ(this->state_(), "Not reachable");
  this->radio_.loss = 0;
  this->device_.report();
  this->run_(2000);
  EXPECT_EQ(this->state_(), "Connected");
}

TEST_F(ConnectionTest, NoticesThatADeviceWasReset) {
  this->pair_();
  this->device_.forget();
  this->device_.next_request = this->radio_.now + 1;
  this->run_(15000);
  EXPECT_EQ(this->state_(), "Not paired");
  this->device_.next_request = 0;
  this->restart_();  // It is remembered, and the device is not asked in vain
  this->radio_.sent.clear();
  this->run_(10000);
  EXPECT_EQ(this->state_(), "Not paired");
  EXPECT_TRUE(this->radio_.sent.empty());
  this->hub_->pair(1, QR_CODE);
  this->device_.next_request = this->radio_.now + 1;
  this->run_(15000);
  EXPECT_EQ(this->state_(), "Connected");
}

TEST_F(ConnectionTest, AForgedRequestChangesNothing) {
  this->pair_();
  for (int i = 0; i < 20; i++) {
    this->radio_.waiting.emplace_back(0, to_packet(this->device_.pairing_request()));
    this->run_(1100);
    EXPECT_EQ(this->state_(), "Connected");
  }
  this->restart_();
  this->run_(2000);
  EXPECT_TRUE(devices[0]->is_paired());
}

TEST_F(ConnectionTest, ADeviceCanGetAnotherNumber) {
  this->pair_();
  this->device_.forget();
  this->device_.type = 288;
  this->hub_->pair(255, QR_CODE);
  this->device_.next_request = millis() + 1;
  this->run_(20000);
  EXPECT_EQ(this->device_.address, DEVICE_2);
  EXPECT_EQ(this->state_(0), "Not paired");
  EXPECT_EQ(this->state_(1), "Connected");
}

TEST_F(ConnectionTest, PublishesOnlyChanges) {
  this->pair_();
  int published = 0;
  this->status_[0]->add_on_state_callback([&published](const std::string &) { published++; });
  for (int i = 0; i < 5; i++) {
    this->device_.report();
    this->run_(500);
  }
  EXPECT_EQ(published, 0);
}

}  // namespace esphome::homematicip::testing
#endif  // USE_HOST
