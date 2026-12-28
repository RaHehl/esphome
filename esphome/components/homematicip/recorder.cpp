#include "recorder.h"
#ifdef USE_HOMEMATICIP_RECORDER

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <utility>

#include "esphome/core/hal.h"

namespace esphome::homematicip {

static constexpr uint8_t MAX_CHANNEL = 40;  // A device answers also if it has less, without values
// Limits the airtime and the size of the report
static constexpr uint8_t MAX_REQUESTS = 120;

void Recorder::setup(uint32_t preference, uint32_t type, bool is_sleeping) {
  this->preference_ = global_preferences->make_preference<About>(preference, true);
  this->preference_.load(&this->about_);
  // It may have been paired before it was to make reports, so its version is not known
  if (type != 0 && this->about_.type != type)
    this->about_ = {.type = type, .version = {}, .mode = {is_sleeping ? HAS_BATTERY : uint8_t{0}, 0}};
}

void Recorder::add_request(const PairingRequest &request) {
  this->about_.type = request.type;
  std::ranges::copy(request.version, this->about_.version.begin());
  std::ranges::copy(request.mode, this->about_.mode.begin());
  this->preference_.save(&this->about_);
  this->added_ = 0;
}

void Recorder::add_message(std::span<const uint8_t> message) {
  message = message.first(std::min(message.size(), MAX_MESSAGE_SIZE));
  // Otherwise what a device sends every few minutes would soon replace the rest. The second byte is a number that
  // counts up.
  for (Message &known : std::span(this->messages_).first(std::min<size_t>(this->added_, MAX_MESSAGES))) {
    if (known.size == message.size() && known.bytes[0] == message[0] &&
        std::equal(message.begin() + 2, message.end(), known.bytes.begin() + 2)) {
      known.count++;
      return;
    }
  }
  Message &next = this->messages_[this->added_++ % MAX_MESSAGES];
  next.at = millis();
  next.count = 1;
  next.size = message.size();
  std::ranges::copy(message, next.bytes.begin());
}

void Recorder::start_settings() {
  this->is_reading_ = true;
  this->position_ = {};
  this->requests_ = 0;
}

optional<Recorder::Position> Recorder::add_settings(uint8_t next_index, std::span<const uint8_t> values) {
  if (!values.empty()) {
    char line[16 + 2 * MAX_MESSAGE_SIZE];
    const int size = snprintf(line, sizeof(line), "%u/%u ", this->position_.channel, this->position_.list);
    format_hex_to(line + size, sizeof(line) - size, values.data(), values.size());
    this->settings_.append(line).append("\n");
  }
  if (next_index != NOTHING_MORE && next_index > this->position_.start) {
    this->position_.start = next_index;
  } else {
    // The general settings are in list 0, and most of the other channels in list 1. Others, such as week programs, are
    // not in the report.
    this->position_ = {.channel = static_cast<uint8_t>(this->position_.channel + 1), .list = 1, .start = 0};
  }
  if (this->position_.channel > MAX_CHANNEL || ++this->requests_ == MAX_REQUESTS)
    return {};
  return this->position_;
}

void Recorder::finish() {
  if (!std::exchange(this->is_reading_, false))
    return;
  char line[32 + 2 * MAX_MESSAGE_SIZE];
  const About &about = this->about_;
  if (about.type == 0) {
    this->on_report_("Pair the device first\n");
    return;
  }
  snprintf(line, sizeof(line), "Homematic IP report 1\ntype %" PRIu32 ", firmware %u.%u.%u, mode %02x%02x\n",
           about.type, about.version[0], about.version[1], about.version[2], about.mode[0], about.mode[1]);
  std::string report = line;
  // Otherwise it would look finished, and nobody could use it
  if (this->added_ == 0 && this->settings_.empty()) {
    report += "\nNothing received yet. Check that the device is paired, use it for some minutes, then try again.\n";
    this->on_report_(report);
    return;
  }
  report += "\nmessages: seconds, times, content\n";
  const uint32_t first = this->added_ > MAX_MESSAGES ? this->added_ - MAX_MESSAGES : 0;
  for (uint32_t i = first; i < this->added_; i++) {
    const Message &message = this->messages_[i % MAX_MESSAGES];
    const uint32_t after = message.at - this->messages_[first % MAX_MESSAGES].at;
    const int size =
        snprintf(line, sizeof(line), "%" PRIu32 ".%" PRIu32 " %u ", after / 1000, after % 1000 / 100, message.count);
    format_hex_to(line + size, sizeof(line) - size, message.bytes.data(), message.size);
    report.append(line).append("\n");
  }
  if (this->added_ > 0) {
    // Shows whether the recording is long enough, or starts after a restart
    snprintf(line, sizeof(line), "%" PRIu32 " end\n", (millis() - this->messages_[first % MAX_MESSAGES].at) / 1000);
    report += line;
  }
  report += "\nsettings: channel/list, index and value\n";
  report += std::exchange(this->settings_, {});
  if (!this->can_be_asked()) {
    report += "not read\n";
  } else if (this->position_.channel <= MAX_CHANNEL) {
    snprintf(line, sizeof(line), "stopped at channel %u\n", this->position_.channel);
    report += line;
  }
  this->on_report_(report);
}

}  // namespace esphome::homematicip
#endif  // USE_HOMEMATICIP_RECORDER
