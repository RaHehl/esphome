#ifdef USE_HOST
#include "fake_device.h"

#include "esphome/components/homematicip/recorder.h"

namespace esphome::homematicip::testing {

static std::vector<std::string> reports;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
static std::vector<uint16_t> values;      // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

/// Of a type that the component does not know.
struct NewDevice : public FakeDevice {
  explicit NewDevice(Radio &radio) : FakeDevice(radio, 258) {}
  Bytes status() override { return {0, 0x80, 2, 1, uint8_t(this->is_open ? 200 : 0)}; }
  Bytes command(const Bytes & /*command*/, uint32_t /*now*/) override { return this->status(); }
  bool is_open{false};
};

class RecorderTest : public AccessPointTest {
 protected:
  void create() override {
    reports.clear();
    this->radio_.devices = {&this->unknown_};
    this->device_ =
        std::make_unique<ReportingDevice>(DEVICE, this->type_, this->type_ != 0 ? 3 : 0, this->is_sleeping_);
    this->device_->set_on_report([](const std::string &report) { reports.push_back(report); });
    this->setting_ = std::make_unique<Setting>(this->device_.get(), 3, 1, 7, 1);
    this->setting_->set_value_publisher([](uint16_t value) { values.push_back(value); });
    this->hub_->register_device(this->device_.get());
  }
  void pair_and_use_() {
    this->pair_(this->unknown_);
    this->unknown_.report();
    this->run_(1000);
  }
  std::string report_() {
    reports.clear();
    this->device_->create_report();
    this->run_(120000);
    EXPECT_EQ(reports.size(), 1u);
    return reports.empty() ? "" : reports[0];
  }
  /// How many seconds the recording covers.
  int length_() {
    const std::string report = this->report_();
    const size_t end = report.find(" end\n");
    return end == std::string::npos ? -1 : std::stoi(report.substr(report.rfind('\n', end) + 1));
  }
  static bool contains(const std::string &report, const char *text) { return report.find(text) != std::string::npos; }

  NewDevice unknown_{this->radio_};
  std::unique_ptr<ReportingDevice> device_;
  std::unique_ptr<Setting> setting_;
  uint32_t type_{0};
  bool is_sleeping_{true};
  bool is_late_{true};
};

TEST_F(RecorderTest, ReportsWhatADeviceSends) {
  this->pair_and_use_();
  this->unknown_.is_open = true;
  this->unknown_.report();
  this->run_(60000);
  const std::string report = this->report_();
  EXPECT_TRUE(contains(report, "type 258, firmware 1.22.8, mode 0003\n")) << report;
  EXPECT_TRUE(contains(report, "00800201c8\n")) << report;
}

TEST_F(RecorderTest, ReadsAllSettings) {
  this->pair_and_use_();
  for (uint8_t index = 1; index < 60; index++)
    this->unknown_.memory[{0, 0, index}] = index;
  this->unknown_.memory[{12, 1, 7}] = 99;
  const std::string report = this->report_();
  EXPECT_TRUE(contains(report, "\n0/0 0101")) << report;
  EXPECT_TRUE(contains(report, "3b3b\n")) << report;
  EXPECT_TRUE(contains(report, "\n12/1 0763\n")) << report;
  EXPECT_FALSE(contains(report, "stopped")) << report;
  EXPECT_TRUE(this->report_().ends_with(report.substr(report.find("\nsettings"))));
}

TEST_F(RecorderTest, AsksOnceForEachChannel) {
  this->pair_and_use_();
  int requests = 0;
  this->unknown_.read_answer = [&requests](const Bytes & /*message*/) {
    requests++;
    return Bytes{};
  };
  for (int i = 1; i <= 6; i++) {
    EXPECT_FALSE(contains(this->report_(), "stopped"));
    EXPECT_EQ(requests, i * 41);
  }
}

TEST_F(RecorderTest, ReadsTheOtherChannelsIfOneHasNoValues) {
  this->pair_and_use_();
  this->unknown_.memory[{40, 1, 7}] = 99;
  const Bytes answers[] = {{0x02, 0, 0}, {0x02, 0, 0x81}, {0x01, 0, 2, 0x0B, 0, 0, 0, 0, 1}};
  for (const Bytes &answer : answers) {
    this->unknown_.read_answer = [&answer](const Bytes &message) {
      Bytes reply = message[2] == 2 ? answer : Bytes{};
      if (!reply.empty())
        reply[1] = message[1];
      return reply;
    };
    const std::string report = this->report_();
    EXPECT_TRUE(contains(report, " 1 05010080020100\n")) << report;
    EXPECT_TRUE(contains(report, "\n40/1 0763\n")) << report;
    EXPECT_FALSE(contains(report, "stopped")) << report;
  }
}

TEST_F(RecorderTest, ReadsAllPagesIfAnAnswerIsLate) {
  this->pair_and_use_();
  for (uint8_t index = 1; index < 60; index++)
    this->unknown_.memory[{0, 0, index}] = index;
  this->unknown_.read_answer = [this](const Bytes &message) {
    // Only the first one, after the hub asked again
    this->unknown_.read_delay = std::exchange(this->is_late_, false) ? 2800 : 60;
    return Bytes{};
  };
  const std::string report = this->report_();
  EXPECT_EQ(std::ranges::count(report, '/'), 6) << report;  // Five pages, and one in the heading
  EXPECT_TRUE(contains(report, " 1 05010080020100\n")) << report;
}

TEST_F(RecorderTest, StopsIfTheSettingsNeverEnd) {
  this->pair_and_use_();
  int requests = 0;
  this->unknown_.read_answer = [&requests](const Bytes &message) {
    requests++;
    Bytes reply{0x01, message[1], message[2], 0x0B, 0, 0, 0, 0, message[8], uint8_t(message[9] + 1)};
    reply.resize(44, 0xAB);
    return reply;
  };
  const std::string report = this->report_();
  EXPECT_EQ(requests, 120);
  EXPECT_LT(report.size(), 10000u);
  EXPECT_TRUE(contains(report, "\nstopped at channel 0\n")) << report;
}

TEST_F(RecorderTest, StopsIfAPageStartsWhereTheLastOneDid) {
  this->pair_and_use_();
  this->unknown_.read_answer = [](const Bytes &message) {
    return Bytes{0x01, message[1], message[2], 0x0B, 0, 0, 0, 0, message[8], message[9], message[2], 1};
  };
  const std::string report = this->report_();
  EXPECT_TRUE(contains(report, "\n39/1 2701\n40/1 2801\n")) << report;
}

TEST_F(RecorderTest, ShowsThatTheDeviceStoppedToAnswer) {
  this->pair_and_use_();
  this->unknown_.read_answer = [this](const Bytes &message) {
    if (message[2] == 7)
      this->radio_.loss = 1;
    return Bytes{};
  };
  EXPECT_TRUE(contains(this->report_(), "\nstopped at channel 7\n"));
  this->radio_.loss = 0;
  this->unknown_.read_answer = nullptr;
  this->unknown_.report();
  this->run_(10000);
  EXPECT_FALSE(contains(this->report_(), "stopped"));
}

TEST_F(RecorderTest, MakesOneReportAtATime) {
  this->pair_and_use_();
  this->unknown_.memory[{0, 0, 1}] = 1;
  this->device_->create_report();
  this->run_(1000);
  this->device_->create_report();
  this->run_(120000);
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_EQ(std::ranges::count(reports[0], '/'), 2) << reports[0];  // One is in the heading
}

TEST_F(RecorderTest, DoesNotAskADeviceWithABattery) {
  this->unknown_.mode = {4, 3};
  this->pair_and_use_();
  this->run_(60000);
  this->unknown_.report();
  this->run_(1000);
  const size_t sent = this->radio_.sent.size();
  const std::string report = this->report_();
  EXPECT_EQ(this->radio_.sent.size(), sent);
  EXPECT_TRUE(contains(report, "mode 0403\n")) << report;
  EXPECT_TRUE(contains(report, "0080020100\n")) << report;
  EXPECT_TRUE(contains(report, "not read\n")) << report;
}

TEST_F(RecorderTest, ShowsHowLongItListened) {
  this->unknown_.mode = {4, 3};
  this->pair_and_use_();
  this->run_(600000);
  EXPECT_GE(this->length_(), 600);
  // Looks short, as the messages before the restart are lost
  this->restart_();
  this->unknown_.report();
  this->run_(5500);
  EXPECT_EQ(this->length_(), 5);
}

TEST_F(RecorderTest, SaysIfTheDeviceNeverAnswered) {
  this->pair_and_use_();
  this->radio_.loss = 1;
  const std::string report = this->report_();
  EXPECT_TRUE(contains(report, "\nstopped at channel 0\n")) << report;
  EXPECT_FALSE(contains(report, "not read")) << report;
}

TEST_F(RecorderTest, ThereIsAReportEvenWithoutTheDevice) {
  EXPECT_EQ(this->report_(), "Pair the device first\n");
  this->pair_and_use_();
  this->radio_.loss = 1;
  EXPECT_TRUE(contains(this->report_(), "type 258,"));
}

// As if it was paired before it was to make reports
TEST_F(RecorderTest, NeedsToKnowTheType) {
  this->pair_and_use_();
  this->run_(10000);
  auto about =
      global_preferences->make_preference<std::array<uint8_t, 12>>(fnv1_hash("homematicip_recorder") ^ DEVICE, true);
  const std::array<uint8_t, 12> nothing{};
  ASSERT_TRUE(about.save(&nothing));
  this->restart_();
  this->unknown_.report();
  this->run_(10000);
  const size_t sent = this->radio_.sent.size();
  EXPECT_EQ(this->report_(), "Pair the device first\n");
  EXPECT_EQ(this->radio_.sent.size(), sent);

  this->unknown_.memory[{0, 0, 1}] = 5;
  this->type_ = 258;
  this->is_sleeping_ = false;
  this->restart_();
  this->run_(10000);
  std::string report = this->report_();
  EXPECT_TRUE(contains(report, "type 258, firmware 0.0.0, mode 0000\n")) << report;
  EXPECT_TRUE(contains(report, "80020100\n")) << report;
  EXPECT_TRUE(contains(report, "\n0/0 0105\n")) << report;

  this->is_sleeping_ = true;
  this->restart_();
  this->unknown_.report();
  this->run_(10000);
  report = this->report_();
  EXPECT_TRUE(contains(report, "type 258, firmware 0.0.0, mode 0400\n")) << report;
  EXPECT_TRUE(contains(report, "not read\n")) << report;
}

// A shutter reads its running times after a calibration
TEST_F(RecorderTest, WhatIsReadForAnEntityIsNoReport) {
  this->type_ = 258;
  this->is_sleeping_ = false;
  this->pair_and_use_();
  this->unknown_.memory[{3, 1, 7}] = 9;
  int requests = 0;
  this->unknown_.read_answer = [&requests](const Bytes & /*message*/) {
    requests++;
    return Bytes{};
  };
  values.clear();
  this->device_->read_settings(3, 1);
  this->run_(10000);
  EXPECT_EQ(requests, 1);
  EXPECT_EQ(values, (std::vector<uint16_t>{9}));
  values.clear();
  const std::string report = this->report_();
  EXPECT_TRUE(contains(report, "value\n3/1 0709\n\n") || report.ends_with("value\n3/1 0709\n")) << report;
  EXPECT_EQ(values, (std::vector<uint16_t>{9}));
}

TEST_F(RecorderTest, KeepsTheVersionOfAKnownModel) {
  this->type_ = 258;
  this->is_sleeping_ = false;
  this->pair_and_use_();
  this->restart_();
  this->run_(10000);
  EXPECT_TRUE(contains(this->report_(), "type 258, firmware 1.22.8, mode 0003\n"));
}

TEST_F(RecorderTest, MakesTheReportIfTheDeviceIsUnpaired) {
  this->pair_and_use_();
  this->device_->create_report();
  this->run_(500);
  this->hub_->unpair(1);
  this->unknown_.report();
  this->run_(3000);
  ASSERT_FALSE(this->unknown_.paired);
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_TRUE(contains(reports[0], "\nstopped at channel ")) << reports[0];
  EXPECT_TRUE(contains(this->report_(), "type 258"));
}

TEST_F(RecorderTest, MakesNoReportOnItsOwn) {
  this->pair_and_use_();
  this->radio_.loss = 1;
  this->device_->read_settings(0, 0);
  this->run_(60000);
  EXPECT_TRUE(reports.empty());
}

TEST_F(RecorderTest, KeepsWhatIsSentWhileItReadsTheSettings) {
  this->pair_and_use_();
  this->device_->create_report();
  this->run_(500);
  this->unknown_.is_open = true;
  this->unknown_.report();
  this->run_(120000);
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_TRUE(contains(reports[0], "00800201c8\n")) << reports[0];
  EXPECT_FALSE(contains(reports[0], "stopped")) << reports[0];
}

TEST_F(RecorderTest, ReadsTheSettingsOfADeviceThatSentNothingYet) {
  this->pair_(this->unknown_);
  this->unknown_.memory[{1, 1, 7}] = 99;
  const std::string report = this->report_();
  EXPECT_TRUE(contains(report, "\n1/1 0763\n")) << report;
  EXPECT_FALSE(contains(report, "Nothing received")) << report;
  EXPECT_FALSE(contains(report, " end\n")) << report;
}

TEST_F(RecorderTest, HasTheSettingsOnceIfTheDeviceIsPairedAgainMeanwhile) {
  this->pair_and_use_();
  this->unknown_.memory[{0, 0, 1}] = 1;
  this->device_->create_report();
  this->run_(500);
  this->unknown_.forget();
  this->hub_->pair(1, QR_CODE);
  this->unknown_.next_request = 1;
  this->run_(120000);
  this->unknown_.report();
  this->run_(1000);
  const std::string report = this->report_();
  EXPECT_EQ(std::ranges::count(report, '/'), 2) << report;  // One is in the heading
}

TEST_F(RecorderTest, KnowsTheDeviceAfterARestart) {
  this->pair_and_use_();
  this->restart_();
  this->run_(10000);
  // What it sent before is lost
  const std::string report = this->report_();
  EXPECT_TRUE(contains(report, "type 258, firmware 1.22.8, mode 0003\n\nNothing received yet.")) << report;
  EXPECT_FALSE(contains(report, "settings")) << report;
  this->unknown_.report();
  this->run_(10000);
  EXPECT_TRUE(contains(this->report_(), "type 258, firmware 1.22.8, mode 0003\n"));
}

TEST_F(RecorderTest, ContainsNothingSecret) {
  this->pair_and_use_();
  for (uint8_t index = 1; index < 60; index++)
    this->unknown_.memory[{0, 0, index}] = index;
  this->unknown_.press(1);
  this->run_(1000);
  const std::string report = this->report_();
  const auto contains_part = [&report](std::span<const uint8_t> bytes, size_t size) {
    for (size_t start = 0; start + size <= bytes.size(); start++) {
      char hex[9];
      if (report.find(format_hex_to(hex, &bytes[start], size)) != std::string::npos)
        return true;
    }
    return false;
  };
  EXPECT_FALSE(contains_part(this->unknown_.label.sgtin, 4)) << report;
  EXPECT_FALSE(contains_part(this->unknown_.label.key, 4)) << report;
  EXPECT_FALSE(contains_part(NETWORK_KEY, 4)) << report;
  for (const uint32_t address : {ACCESS_POINT, DEVICE, UNPAIRED_ADDRESS}) {
    const uint8_t bytes[] = {uint8_t(address >> 16), uint8_t(address >> 8), uint8_t(address)};
    EXPECT_FALSE(contains_part(bytes, 3)) << report;
  }
}

TEST_F(RecorderTest, CountsWhatIsSentAgainAndAgain) {
  this->unknown_.mode = {4, 3};
  this->pair_and_use_();
  this->unknown_.press(1);
  this->run_(1000);
  for (int i = 0; i < 100; i++) {
    this->unknown_.is_open = i % 2 == 0;
    this->unknown_.report();
    this->run_(1000);
  }
  const std::string report = this->report_();
  EXPECT_TRUE(contains(report, " 1 88")) << report;
  EXPECT_TRUE(contains(report, "00800201c8\n")) << report;
  EXPECT_TRUE(contains(report, " 50 05")) << report;
}

TEST_F(RecorderTest, KeepsTheLastDifferentMessages) {
  this->unknown_.mode = {4, 3};
  this->pair_and_use_();
  this->run_(5000);
  for (uint8_t i = 0; i < 50; i++) {
    // Two of each size, which differ only in the first byte. The next ones are the start of them.
    Bytes message(27 - i / 2, 1);
    message[0] = 9 + i % 2;
    this->unknown_.send(Content::CONTENT_APPLICATION, message, 0);
    this->run_(1000);
  }
  const std::string report = this->report_();
  const size_t start = report.find("content\n") + 8;
  EXPECT_EQ(report.substr(start, 8), "0.0 1 09") << report;
  EXPECT_EQ(report.find('\n', start), start + 6 + 2 * 22) << report;  // The size of the 11th message
  EXPECT_EQ(std::count(report.begin() + start, report.begin() + report.find(" end\n"), '\n'), 40) << report;
  EXPECT_TRUE(contains(report, " 1 090101\n")) << report;
  EXPECT_TRUE(contains(report, " 1 0a0101\n")) << report;
}

TEST_F(RecorderTest, ForgetsTheMessagesOfThePreviousDevice) {
  this->unknown_.mode = {4, 3};
  this->pair_and_use_();
  this->unknown_.press(1);
  this->run_(1000);
  EXPECT_TRUE(contains(this->report_(), " 1 88"));
  this->unknown_.forget();
  this->hub_->pair(1, QR_CODE);
  this->unknown_.next_request = 1;
  this->run_(15000);
  ASSERT_TRUE(this->unknown_.paired);
  EXPECT_FALSE(contains(this->report_(), " 1 88"));
}

}  // namespace esphome::homematicip::testing
#endif  // USE_HOST
