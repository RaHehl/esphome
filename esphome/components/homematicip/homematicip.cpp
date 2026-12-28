#include "homematicip.h"

#include <algorithm>
#include <bit>
#include <cinttypes>
#include <cmath>
#include <numeric>
#include <utility>

#include "esphome/core/application.h"
#include "esphome/core/log.h"

namespace esphome::homematicip {

ESPHOME_LOG_TAG(TAG, "homematicip");

static constexpr uint32_t PREF_HASH = fnv1a_hash("homematicip");

// The second payload byte of counter frames; the last counter of the other side follows
static constexpr uint8_t COUNTER_REPLY = 1;
static constexpr uint8_t COUNTER_REQUEST = 3;
static constexpr size_t COUNTER_SIZE = 6;

// The first payload byte of application frames. The second one is a sequence number, the third one an error or flags.
static constexpr uint8_t ANSWER_REQUESTED = 0x80;
static constexpr uint8_t TYPE_MASK = 0x3F;
static constexpr uint8_t TYPE_CONFIGURATION = 1;
static constexpr uint8_t TYPE_ANSWER = 2;
static constexpr uint8_t TYPE_STATUS = 5;
static constexpr uint8_t TYPE_COMMAND = 6;
static constexpr uint8_t TYPE_BUTTON = 8;
static constexpr uint8_t TYPE_STATUS_REQUEST = 33;
static constexpr uint8_t TYPE_TIME = 35;
static constexpr uint8_t IS_REPLY = 0x40;
static constexpr uint8_t TIME_REQUEST = 1;
static constexpr uint8_t TIME_REPLY = 0;
static constexpr uint8_t ANSWER_ERROR = 0x80;
static constexpr uint8_t ANSWER_OK = 0;
static constexpr uint8_t STAY_AWAKE = 0x40;  // For the next step of a configuration
// The fourth byte of a configuration message, after the channel. It goes on with a linked device, or 0, and a list.
static constexpr uint8_t CONFIGURATION_ADD_LINK = 1;
static constexpr uint8_t CONFIGURATION_READ = 4;
static constexpr uint8_t CONFIGURATION_START = 5;
static constexpr uint8_t CONFIGURATION_COMMIT = 6;
static constexpr uint8_t CONFIGURATION_SET = 8;
static constexpr uint8_t CONFIGURATION_VALUES = 11;
static constexpr size_t CONFIGURATION_VALUES_START = 10;
static constexpr uint8_t NO_LINK = 0;
static constexpr uint8_t BUTTON_CHANNEL_MASK = 0x3F;
static constexpr uint8_t BUTTON_IS_LONG = 0x40;

static constexpr uint8_t STATUS_IS_ANSWER = 0x20;  // To the message with the same sequence number

static constexpr uint32_t REPLY_DELAY_MS = 6;   // Devices expect the reply to a frame 7 to 13 ms after it
static constexpr uint32_t REPLY_WINDOW_MS = 8;  // After that, it is too late
// Leaves the device the time to send what it has to say before the next command
static constexpr uint32_t QUIET_MS = 90;
static constexpr uint32_t BUTTON_REPEAT_MS = 10000;
static constexpr uint32_t PAIRING_DELAY_MS = 170;           // A router repeats a request to be paired in the meantime
static constexpr uint32_t PAIRING_TIME_MS = 5 * 60 * 1000;  // Devices ask for 3 minutes after a press of their button
static constexpr uint32_t UNPAIRING_TIME_MS = 1000;         // The device asks to be paired again after 3 seconds
static constexpr uint32_t ACKNOWLEDGEMENT_TIMEOUT_MS = 150;
static constexpr uint32_t BUSY_TIMEOUT_MS = 500;
static constexpr uint32_t ANSWER_TIMEOUT_MS = 2500;
static constexpr uint8_t MAX_SENDS = 4;
static constexpr uint8_t MAX_FAILURES = 2;
static constexpr uint32_t STATUS_RETRY_MS = 15 * 60 * 1000;
static constexpr uint32_t LEVEL_RETRY_MS = 5 * 60 * 1000;
static constexpr uint32_t ANY_TYPE = 0;
static constexpr uint32_t MAX_SILENCE_MS = 15 * 60 * 1000;  // Devices that sleep report every 2 or 3 minutes

// A frame takes 0.8 ms per byte, with 15 more bytes for preamble, sync word, length and CRC
static constexpr uint32_t FRAME_OVERHEAD = 15;
// The 868 MHz band may be used for 36 s of any hour, also all at once. The last request may need more than was left.
static constexpr uint32_t MAX_AIRTIME_MS = 35700;
// A device that gets no reply repeats its message for some seconds, and reacts late to its buttons meanwhile
static constexpr uint32_t RESERVED_FOR_REPLIES_MS = 15000;
// Some messages need an answer as well, also after too many commands
static constexpr uint32_t RESERVED_FOR_ANSWERS_MS = 2700;
// Many devices, or recorded frames, can cause any number of replies and status requests
static constexpr uint32_t RESERVED_FOR_COMMANDS_MS = 3000;
static constexpr uint32_t AIRTIME_SLOT_MS = 5 * 60 * 1000;

// The counter limit is written to flash once for so many frames. A restart skips the rest of them.
static constexpr uint32_t COUNTER_BLOCK = 50;

/// To a message from the device
static bool is_answer_task(Task task) { return task == Task::TASK_ANSWER || task == Task::TASK_TIME; }

static bool reached(uint32_t now, uint32_t time) { return static_cast<int32_t>(now - time) >= 0; }

Setting::Setting(Device *device, uint8_t channel, uint8_t list, uint8_t index, uint8_t size)
    : device_(device), next_(device->settings_), channel_(channel), list_(list), index_(index), size_(size) {
  device->settings_ = this;
}

void Setting::setup_() {
  const uint32_t address = encode_uint32(this->channel_, this->list_, this->index_, 0);
  this->preference_ = global_preferences->make_preference<Stored>(
      fnv1_hash("homematicip setting") ^ this->device_->address_ ^ address, true);
  Stored stored;
  if (this->preference_.load(&stored) && stored.is_set)
    this->stored_ = stored;
  this->publish_();
}

void Setting::save_() {
  this->preference_.save(&this->stored_);
  this->preference_.sync();  // The device gets the wrong value after a power failure if this one is lost
}

void Setting::set_bits(uint16_t mask, uint16_t value) {
  this->stored_.wanted = (this->stored_.wanted & ~mask) | (value & mask);
  this->stored_.is_set = this->stored_.is_pending = true;
  this->save_();
  this->device_->request_(Task::TASK_SETTING);
}

void Setting::reset_() {
  this->stored_.is_pending = this->stored_.is_set;
  this->save_();
}

void Setting::finish_(optional<uint16_t> value) {
  if (value.has_value()) {
    this->stored_.value = *value;
    this->stored_.is_set = this->stored_.has_value = true;
    this->stored_.is_pending &= this->stored_.wanted != *value;  // Unless it was set again meanwhile
  } else {
    this->stored_.is_pending = false;
  }
  if (!this->stored_.is_pending && this->stored_.has_value)
    this->stored_.wanted = this->stored_.value;
  this->save_();
  this->publish_();
}

void Setting::publish_() {
  if (this->stored_.has_value && !this->stored_.is_pending && this->value_publisher_ != nullptr)
    this->value_publisher_(this->stored_.value);
}

void Device::set_paired_(bool is_paired) {
  if (this->identity_.is_paired == is_paired)
    return;
  this->identity_.is_paired = is_paired;
  this->preference_.save(&this->identity_);
  this->preference_.sync();
}

bool Device::publish_(std::span<const uint8_t> message, bool is_answer) {
  const Status status{message, this->command_, is_answer};
  if (is_answer)
    this->command_.clear();  // Before the entities get it, as they can send another one
  const bool is_ignored = this->status_publisher_ != nullptr && this->status_publisher_(status) && is_answer;
  if (is_ignored && this->command_.empty())
    this->command_ = status.command;
  return is_ignored;
}

#ifdef USE_HOMEMATICIP_RECORDER
void ReportingDevice::create_report() {
  if (this->own_recorder_.is_reading()) {
    ESP_LOGW(TAG, "The last report is not ready yet");
    return;
  }
  this->own_recorder_.start_settings();
  if (this->own_recorder_.can_be_asked()) {
    this->read_settings(0, 0);
  } else {
    this->own_recorder_.finish();
  }
}
#endif

void HomematicIP::setup() {
  // With another network key, and so another address, all counters are new
  this->preference_ = global_preferences->make_preference<uint32_t>(PREF_HASH ^ this->address_, true);
  if (this->preference_.load(&this->counter_limit_))
    this->counter_ = this->counter_limit_;
  this->interface_->add_packet_interface_listener([this](const packet_interface::PacketBuffer &data,
                                                         const packet_interface::PacketMetaData &meta_data) {
    this->receive_(data.as_span(), meta_data.rssi);  // Final validation allows no layers, which would add other parts
  });
  for (Device *device : this->devices_) {
    for (Setting *setting = device->settings_; setting != nullptr; setting = setting->next_)
      setting->setup_();
    device->preference_ =
        global_preferences->make_preference<Device::Identity>(fnv1_hash("homematicip") ^ device->address_, true);
    const bool is_known = device->preference_.load(&device->identity_);
    if (!is_known)
      device->preference_.save(&device->identity_);
    device->unlinked_buttons_ = device->buttons_;  // Some may be new in the configuration
#ifdef USE_HOMEMATICIP_RECORDER
    if (device->recorder_ != nullptr)
      device->recorder_->setup(fnv1_hash("homematicip_recorder") ^ device->address_, device->type_,
                               device->is_sleeping_);
#endif
    // At its first start, this board may have replaced another one. After that, asking those that are not paired would
    // only take airtime.
    if (device->is_paired() || (!is_known && !device->is_sleeping_)) {
      device->request_(Task::TASK_STATUS);
      this->expect_message_(*device);
    } else {
      device->publish_contact_(NAN);
    }
  }
}

void HomematicIP::dump_config() {
  ESP_LOGCONFIG(TAG, "Homematic IP:\n  Address: 0x%06" PRIX32, this->address_);
  if (this->counter_ == 0) {
    ESP_LOGW(TAG, "  No commands are sent until the time is known");
  }
}

bool HomematicIP::prepare_counter_() {
  if (const ESPTime time = this->clock_->utcnow(); !this->clock_used_ && time.is_valid()) {
    // Far less than one frame is sent per second, so the time is ahead of the counters of a board that this one
    // replaces. The devices then accept its frames without being paired again.
    this->counter_ = std::max(this->counter_, static_cast<uint32_t>(time.timestamp));
    this->clock_used_ = true;
  }
  if (this->counter_ < this->counter_limit_)
    return true;
  if (this->counter_ == 0 ||
      (this->status_has_warning() && !this->save_retry_.allow(App.get_loop_component_start_time())))
    return false;
  // A counter that is used again after a restart would break the encryption, so the limit is saved first
  const uint32_t limit = this->counter_ + COUNTER_BLOCK;
  if (!this->status_comm_result(this->preference_.save(&limit) && this->preference_.sync(),
                                LOG_STR("Cannot save the counter, so nothing is sent")))
    return false;
  this->counter_limit_ = limit;
  return true;
}

static bool is_counter(const Frame &frame, uint8_t kind) {
  const auto payload = frame.payload();
  return frame.content() == Content::CONTENT_COUNTER && payload.size() == COUNTER_SIZE && payload[1] == kind;
}

Frame HomematicIP::make_counter_(Device &device, uint8_t kind, uint32_t last_counter) {
  if (kind == COUNTER_REQUEST)
    device.challenge_ = this->counter_;  // The device replies with its counter and this frame's one
  uint8_t payload[COUNTER_SIZE] = {0, kind};
  put_be32(&payload[2], last_counter);
  return this->seal_(device, Content::CONTENT_COUNTER, payload);
}

Frame HomematicIP::make_task_(Device &device, Task task) {
  if (task == Task::TASK_COUNTER)
    return this->make_counter_(device, COUNTER_REQUEST, device.counter_);
  StaticVector<uint8_t, 10> message;
  if (task == Task::TASK_ANSWER) {
    message = {TYPE_ANSWER, device.answers_.front(), ANSWER_OK};
    device.answers_.pop();
    if (!device.answers_.empty())
      device.request_(task);
  } else if (task == Task::TASK_TIME) {
    const ESPTime time = this->clock_->now();
    message = {device.time_type_,
               device.time_sequence_,
               TIME_REPLY,
               static_cast<uint8_t>(time.year % 100),
               time.month,
               static_cast<uint8_t>((time.day_of_week - 1) << 5 | time.day_of_month),
               static_cast<uint8_t>((time.is_dst ? 2 : 1) << 6 | time.hour),
               time.minute,
               time.second};
  } else if (task == Task::TASK_SETTING) {
    if (device.setting_step_ == 0) {
      device.sent_setting_ = device.pending_setting_();
      device.sent_value_ = device.sent_setting_->stored_.wanted;
    }
    const Setting &setting = *device.sent_setting_;
    message = {ANSWER_REQUESTED | STAY_AWAKE | TYPE_CONFIGURATION, ++device.sequence_, setting.channel_};
    if (device.setting_step_ == 0) {
      for (const uint8_t byte : {CONFIGURATION_START, NO_LINK, NO_LINK, NO_LINK, NO_LINK, setting.list_, uint8_t{0}})
        message.push_back(byte);
    } else if (device.setting_step_ <= setting.size_) {
      const uint8_t byte = device.setting_step_ - 1;
      message.push_back(CONFIGURATION_SET);
      message.push_back(setting.index_ + byte);
      message.push_back(device.sent_value_ >> 8 * (setting.size_ - 1 - byte));
    } else {
      message.push_back(CONFIGURATION_COMMIT);
    }
  } else if (task == Task::TASK_READ_SETTINGS) {
    message = {ANSWER_REQUESTED | STAY_AWAKE | TYPE_CONFIGURATION,
               ++device.sequence_,
               device.read_channel_,
               CONFIGURATION_READ,
               NO_LINK,
               NO_LINK,
               NO_LINK,
               NO_LINK,
               device.read_list_,
               device.read_start_};
  } else if (task == Task::TASK_LINK) {
    message = {ANSWER_REQUESTED | TYPE_CONFIGURATION, ++device.sequence_,
               static_cast<uint8_t>(std::countr_zero(device.unlinked_buttons_)), CONFIGURATION_ADD_LINK};
    message.resize(10);
    put_be24(&message[4], this->address_);
    message[7] = message[8] = 0;
    message[9] = 0x80;
  } else if (task == Task::TASK_COMMAND) {
    message = {ANSWER_REQUESTED | TYPE_COMMAND, ++device.sequence_};
    for (const uint8_t byte : device.command_)
      message.push_back(byte);
  } else if (task == Task::TASK_LEVEL) {
    const uint8_t closing = device.closing_levels_();
    device.sent_index_ = std::countr_zero(closing != 0 ? closing : device.unsent_levels_);
    device.sent_level_ = device.levels_[device.sent_index_];
    message = {ANSWER_REQUESTED | TYPE_COMMAND, ++device.sequence_, COMMAND_SET_LEVEL,
               static_cast<uint8_t>(device.sent_index_ + 1), device.sent_level_};
  } else {
    message = {ANSWER_REQUESTED | TYPE_STATUS_REQUEST, ++device.sequence_,
               static_cast<uint8_t>(std::countr_zero(device.unasked_channels_))};
    device.unasked_channels_ &= device.unasked_channels_ - 1;  // Without the lowest bit
    if (device.unasked_channels_ != 0)
      device.requested_ |= static_cast<uint16_t>(Task::TASK_STATUS);
  }
  return this->seal_(device, Content::CONTENT_APPLICATION, message);
}

Frame HomematicIP::make_reply_(Device &device, const Frame &frame) {
  // After pairing, a device ignores everything else until it knows the counter. One that sleeps would do so right after
  // an acknowledgement, so it has to prove now that this is no recording.
  const bool may_be_recording =
      device.is_sleeping_ && !device.verified_ && frame.content() == Content::CONTENT_APPLICATION;
  if ((confirms_pairing(frame) || may_be_recording) && this->prepare_counter_())
    return this->make_counter_(device, COUNTER_REQUEST, frame.counter());
  if (is_counter(frame, COUNTER_REQUEST) && this->prepare_counter_())
    return this->make_counter_(device, COUNTER_REPLY, frame.counter());
  if (device.is_unpairing_ && this->prepare_counter_()) {
    // As the acknowledgement, because even a device that sleeps listens for that
    const uint8_t message[] = {is_ready_to_unpair(frame) ? UNPAIRING_CONFIRMATION : UNPAIRING_REQUEST};
    Frame reply = this->seal_(device, Content::CONTENT_NETWORK_MANAGEMENT, message);
    reply.set_acknowledges();
    return reply;
  }
  return Frame::acknowledgement(frame);
}

void Airtime::start_slot() {
  std::copy_backward(this->slots_ms_.begin(), this->slots_ms_.end() - 1, this->slots_ms_.end());
  this->slots_ms_[0] = 0;
}

uint32_t Airtime::used() const { return std::accumulate(this->slots_ms_.begin(), this->slots_ms_.end(), 0u); }

void HomematicIP::update_airtime_() {
  const uint32_t now = App.get_loop_component_start_time();
  while (now - this->airtime_slot_started_ >= AIRTIME_SLOT_MS) {
    this->airtime_slot_started_ += AIRTIME_SLOT_MS;
    this->reply_airtime_.start_slot();
    this->request_airtime_.start_slot();
  }
}

float HomematicIP::airtime_percent() {
  this->update_airtime_();
  return (this->reply_airtime_.used() + this->request_airtime_.used()) / (MAX_AIRTIME_MS / 100.0f);
}

bool HomematicIP::can_reply_() {
  this->update_airtime_();
  const uint32_t replies = this->reply_airtime_.used();
  return replies < RESERVED_FOR_REPLIES_MS ||
         replies + this->request_airtime_.used() < MAX_AIRTIME_MS - RESERVED_FOR_ANSWERS_MS - RESERVED_FOR_COMMANDS_MS;
}

bool HomematicIP::can_request_(uint32_t reserved_ms) {
  this->update_airtime_();
  const uint32_t requests = this->request_airtime_.used();
  return requests < MAX_AIRTIME_MS - RESERVED_FOR_REPLIES_MS - reserved_ms &&
         requests + this->reply_airtime_.used() < MAX_AIRTIME_MS;
}

bool HomematicIP::send_(const Frame &frame, Airtime &airtime) {
  uint8_t buffer[Frame::MAX_SIZE];
  const auto packet = frame.encode(buffer);
  if (!this->interface_->send_to_interface(packet_interface::PacketBuffer(packet.data(), packet.size()), {}))
    return false;
  airtime.add(((packet.size() + FRAME_OVERHEAD) * 8 + 9) / 10);
  return true;
}

void HomematicIP::receive_(std::span<const uint8_t> packet, float rssi) {
  Frame frame;
  if (!frame.decode(packet))
    return;
  const uint32_t now = millis();
  if (!frame.is_acknowledgement() && !frame.is_encrypted()) {
    this->receive_pairing_request_(frame, now);
    return;
  }
  auto *const device = std::ranges::find(this->devices_, frame.source(), &Device::address_);
  if (device == this->devices_.end() || frame.destination() != this->address_)
    return;
  if (frame.is_acknowledgement()) {
    this->receive_acknowledgement_(**device, now);
  } else {
    this->receive_from_device_(**device, frame, rssi, now);
  }
}

void HomematicIP::receive_pairing_request_(const Frame &frame, uint32_t now) {
  const auto request = PairingRequest::parse(frame);
  if (!request.has_value())
    return;
  const Pairing &pairing = this->pairing_;
  const bool has_code = pairing.device != nullptr && std::ranges::equal(request->sgtin, pairing.label.sgtin);
  if (has_code && (request->type == pairing.device->type_ || pairing.device->type_ == ANY_TYPE)) {
    this->accept_pairing_(frame, *request, now);
  } else if (this->request_log_.allow(now)) {
    char sgtin_hex[2 * sizeof(Sgtin) + 1];
    ESP_LOGI(TAG, "Device %s of type %" PRIu32 " wants to be paired, which needs %s",
             format_hex_to(sgtin_hex, request->sgtin.data(), request->sgtin.size()), request->type,
             has_code ? LOG_STR_LITERAL("another model in the configuration") : LOG_STR_LITERAL("its code"));
    for (Device *device : this->devices_) {
      if (device->is_paired() && std::ranges::equal(device->identity_.sgtin, request->sgtin)) {
        device->may_be_reset_ = true;
        device->request_(Task::TASK_STATUS);  // Anyone can send this request, but only the device can reply
      }
    }
  }
}

void HomematicIP::pair(uint32_t number, const std::string &code) {
  auto *const device = std::ranges::find(this->devices_, this->address_ + number, &Device::address_);
  const auto label = Label::parse(code);
  if (device == this->devices_.end() || !label.has_value()) {
    ESP_LOGE(TAG, "Device %" PRIu32 " is not in the configuration, or this is not the text of its QR code", number);
    return;
  }
  ESP_LOGI(TAG, "Device %" PRIu32 ": waiting for it to ask to be paired", number);
  this->pairing_ = {.device = *device, .label = *label, .deadline = millis() + PAIRING_TIME_MS};
}

void HomematicIP::unpair(uint32_t number) {
  auto *const device = std::ranges::find(this->devices_, this->address_ + number, &Device::address_);
  if (device == this->devices_.end() || !(*device)->is_paired()) {
    ESP_LOGE(TAG, "Device %" PRIu32 " is not paired", number);
    return;
  }
  ESP_LOGI(TAG, "Device %" PRIu32 ": will be unpaired when it sends something", number);
  (*device)->is_unpairing_ = true;
  (*device)->request_(Task::TASK_STATUS);  // A device that sleeps sends something every few minutes
}

void HomematicIP::accept_pairing_(const Frame &frame, const PairingRequest &request, uint32_t now) {
  Pairing &pairing = this->pairing_;
  // The device will count from the next counter of this side, which is set to the time first
  this->clock_used_ = false;
  std::array<uint8_t, 12> random;
  if (!this->can_reply_() || !this->clock_->utcnow().is_valid() || !random_bytes(random.data(), random.size()) ||
      !this->prepare_counter_()) {
    ESP_LOGW(TAG, "Cannot pair a device without airtime, the time, random numbers and a saved counter");
    return;
  }
  // A device that got settings since then may have sent more than one frame per second
  const uint32_t counter = std::max(this->counter_, pairing.device->counter_ + 1);
  pairing.counter = std::min(pairing.counter, counter);  // The device may confirm any of the replies
  const auto accept =
      make_pairing_accept(pairing.label, request, this->network_key_, pairing.device->address_, counter, random);
  // It may have had another number before
  for (Device *other : this->devices_) {
    if (other != pairing.device && other->is_paired() && other->identity_.sgtin == pairing.label.sgtin) {
      other->may_be_reset_ = true;
      this->lose_contact_(*other, LOG_STR("paired again with another number"));
    }
  }
  pairing.device->set_paired_(false);
  pairing.device->publish_contact_(NAN);
  pairing.device->identity_ = {pairing.label.sgtin, false};
  pairing.device->is_unpairing_ = false;
  this->cancel_timeout(this->number_(*pairing.device));  // It may be for the device that had this number before
#ifdef USE_HOMEMATICIP_RECORDER
  if (pairing.device->recorder_ != nullptr)
    pairing.device->recorder_->add_request(request);
#endif
  this->pairing_reply_ = Frame::plain(this->address_, frame.source(), Content::CONTENT_NETWORK_MANAGEMENT, accept);
  this->pairing_reply_at_ = now + PAIRING_DELAY_MS;
}

void HomematicIP::receive_from_device_(Device &device, Frame &frame, float rssi, uint32_t now) {
  if (!frame.decrypt(this->network_key_))
    return;
  const uint32_t counter = frame.counter();
  if (device.verified_ && counter < device.counter_)
    return;  // Recorded and sent again by someone else
  const bool repeated = device.verified_ && counter == device.counter_;
  this->last_received_ = now;
  // Also to a repeated frame, as the device missed the first reply. One that cannot be sent would use up a counter.
  if (this->can_reply_()) {
    const Frame reply = this->make_reply_(device, frame);
    // Waits here, as the next pass of the main loop can be too late, and so can the entities, which publish and log
    if (const uint32_t passed = millis() - now; passed < REPLY_DELAY_MS)
      delay(REPLY_DELAY_MS - passed);
    if (millis() - now >= REPLY_DELAY_MS + REPLY_WINDOW_MS || !this->send_(reply, this->reply_airtime_)) {
      ESP_LOGW(TAG, "No reply sent in time, as a counter was saved or the radio was busy");
      this->reply_airtime_.add(30);  // It may have used up a counter, and these must stay behind the clock
    }
  } else if (this->request_log_.allow(now)) {
    ESP_LOGW(TAG, "No reply sent, as the airtime for replies is used up");
  }
  if (!repeated)
    this->handle_message_(device, frame, rssi, now);
}

void HomematicIP::handle_message_(Device &device, const Frame &frame, float rssi, uint32_t now) {
  if (device.is_unpairing_ && is_ready_to_unpair(frame)) {
    if (this->exchange_.device == &device)
      this->exchange_.device = nullptr;
    device.requested_ = 0;
    device.unsent_levels_ = 0;
    device.answers_.clear();
    device.may_be_reset_ = true;
    this->set_timeout(this->number_(device), UNPAIRING_TIME_MS,
                      [this, &device]() { this->lose_contact_(device, LOG_STR("unpaired")); });
    return;
  }

  const uint32_t counter = frame.counter();
  const auto payload = frame.payload();
  // A lower counter is that of a recording from an earlier pairing
  const bool is_paired = this->pairing_.device == &device && counter >= this->pairing_.counter;
  if (is_paired || confirms_pairing(frame)) {  // The confirmation may be lost
    // It was reset
    device.unlinked_buttons_ = device.buttons_;
    for (Setting *setting = device.settings_; setting != nullptr; setting = setting->next_)
      setting->reset_();
    device.setting_step_ = 0;
    if (is_paired) {
      ESP_LOGI(TAG, "Device %" PRIu32 ": paired", this->number_(device));
      this->pairing_ = {};
    }
    device.failures_ = 0;  // What was requested meanwhile can be sent now
    if (this->exchange_.device == &device)
      this->fail_exchange_();
    device.failures_ = 0;  // It did not fail, but was interrupted
    device.verified_ = false;
  }
  if (!device.verified_)
    device.request_(Task::TASK_STATUS);  // It may have changed in the meantime
  if (is_counter(frame, COUNTER_REPLY) && encode_value<uint32_t>(&payload[2]) == device.challenge_) {
    device.challenge_ = 0;  // It counts only once
    device.verified_ = true;
    if (device.unlinked_buttons_ != 0)
      device.request_(Task::TASK_LINK);
    if (device.pending_setting_() != nullptr)
      device.request_(Task::TASK_SETTING);
    if (device.unsent_levels_ != 0)
      device.request_(Task::TASK_LEVEL);
    if (this->current_task_(device) == Task::TASK_COUNTER)
      this->finish_exchange_(true);
  }
  const bool is_message = frame.content() == Content::CONTENT_APPLICATION && payload.size() > 2;
  if (!device.verified_) {
    if (device.is_sleeping_ && is_message)
      this->unverified_ = frame;
    return;
  }
  device.counter_ = counter;
  this->expect_message_(device);
  device.may_be_reset_ = false;
  device.set_paired_(true);
  device.publish_contact_(rssi);
  if (frame.acknowledges())
    this->receive_acknowledgement_(device, now);
  if (this->unverified_.has_value() && this->unverified_->source() == frame.source()) {
    // The reply has the next counter, so the device sent this message just before it
    if (this->unverified_->counter() + 1 == counter)
      this->receive_application_(device, this->unverified_->payload(), now);
    this->unverified_.reset();
  }
  if (is_message)
    this->receive_application_(device, payload, now);
}

void HomematicIP::receive_application_(Device &device, std::span<const uint8_t> message, uint32_t now) {
#if ESPHOME_LOG_LEVEL >= ESPHOME_LOG_LEVEL_VERBOSE
  char message_hex[2 * Frame::MAX_SIZE + 1];
  ESP_LOGV(TAG, "Device %" PRIu32 " sent %s", this->number_(device),
           format_hex_to(message_hex, message.data(), message.size()));
#endif
  const uint8_t type = message[0] & TYPE_MASK;
#ifdef USE_HOMEMATICIP_RECORDER
  // The settings have a part of their own, also if they come late
  if (device.recorder_ != nullptr && type != TYPE_ANSWER && type != TYPE_CONFIGURATION)
    device.recorder_->add_message(message);
#endif
  const Task task = this->current_task_(device);
  const bool is_answer = task >= Task::TASK_COMMAND && message[1] == device.sequence_ &&
                         (type == TYPE_ANSWER || type == TYPE_CONFIGURATION ||
                          (type == TYPE_STATUS && (message[2] & STATUS_IS_ANSWER) != 0));
  bool is_ignored = false;
  if (type == TYPE_STATUS) {
    // Not to a command that still waits
    is_ignored = device.publish_(message, is_answer && !device.is_requested_(Task::TASK_COMMAND));
  } else if (is_answer && (task == Task::TASK_COMMAND || task == Task::TASK_LEVEL)) {
    device.request_(Task::TASK_STATUS);  // This answer does not show what the command did
  }
  if (type == TYPE_CONFIGURATION && message[2] == device.read_channel_)
    this->receive_settings_(device, message);
  if (is_ignored) {
    device.retry_.mark(now);  // Meanwhile, the others get their turn
    this->exchange_.step = Step::STEP_ANSWER;
    this->fail_exchange_();
  } else if (is_answer) {
    this->finish_exchange_(type != TYPE_ANSWER || message[2] < ANSWER_ERROR);
#ifdef USE_HOMEMATICIP_RECORDER
    if (task == Task::TASK_READ_SETTINGS && device.recorder_ != nullptr && device.recorder_->is_reading())
      this->record_settings_(device, message);
#endif
  }
  if (type == TYPE_BUTTON && device.button_publisher_ != nullptr) {
    // The device sends a press again if it missed the answer
    const bool is_repeated = message[1] == device.button_sequence_ && now - device.button_at_ < BUTTON_REPEAT_MS;
    device.button_sequence_ = message[1];
    device.button_at_ = now;
    if (!is_repeated)
      device.button_publisher_(message[2] & BUTTON_CHANNEL_MASK, (message[2] & BUTTON_IS_LONG) != 0);
  }
  if (type == TYPE_TIME) {
    if (message[2] != TIME_REQUEST || !this->clock_->now().is_valid())
      return;
    device.time_type_ = (message[0] & ANSWER_REQUESTED) != 0 ? IS_REPLY | TYPE_TIME : TYPE_TIME;
    device.time_sequence_ = message[1];
    device.request_(Task::TASK_TIME);
  } else if ((message[0] & ANSWER_REQUESTED) != 0) {
    device.answers_.push(message[1]);
    device.request_(Task::TASK_ANSWER);
  }
}

void HomematicIP::receive_acknowledgement_(const Device &device, uint32_t now) {
  Exchange &exchange = this->exchange_;
  if (this->current_task_(device) == Task::TASK_NONE || exchange.step != Step::STEP_ACKNOWLEDGEMENT)
    return;
  this->last_received_ = now;
  if (exchange.task < Task::TASK_COMMAND && exchange.task != Task::TASK_COUNTER) {
    this->finish_exchange_(true);
  } else {
    exchange.step = Step::STEP_ANSWER;
    exchange.at = now + ANSWER_TIMEOUT_MS;
  }
}

void HomematicIP::finish_exchange_(bool accepted) {
  Device &device = *std::exchange(this->exchange_.device, nullptr);
  device.requested_ |= this->exchange_.others;
  if (this->exchange_.task == Task::TASK_SETTING)
    this->finish_setting_step_(device, accepted);
  if (this->exchange_.task == Task::TASK_LINK) {
    device.unlinked_buttons_ &= device.unlinked_buttons_ - 1;  // Without the lowest bit. Not again if it was refused.
    if (device.unlinked_buttons_ != 0)
      device.request_(Task::TASK_LINK);
  }
  if (this->exchange_.task == Task::TASK_LEVEL) {
    if (device.levels_[device.sent_index_] == device.sent_level_)  // It was not set again in the meantime
      device.unsent_levels_ &= ~(1 << device.sent_index_);
    // It was requested as well if the level was changed and changed back in the meantime
    device.requested_ &= ~static_cast<uint16_t>(Task::TASK_LEVEL);
    if (device.unsent_levels_ != 0)
      device.request_(Task::TASK_LEVEL);
  }
  // Only after everything. A device that replies, but never does what it is told, must not get the command forever.
  if (device.requested_ == 0)
    device.failures_ = 0;
  if (!accepted)
    this->report_failure_(device, LOG_STR("it refused a request"));
}

void HomematicIP::finish_setting_step_(Device &device, bool accepted) {
  Setting &setting = *device.sent_setting_;
  const uint8_t last_step = setting.size_ + 1;  // One step starts, one for each byte, and one commits all
  if (accepted && device.setting_step_ < last_step) {
    device.setting_step_++;
  } else {
    device.setting_step_ = 0;
    setting.finish_(accepted ? optional<uint16_t>(device.sent_value_) : nullopt);
  }
  // It was requested as well if someone set the value again that was just stored
  device.requested_ &= ~static_cast<uint16_t>(Task::TASK_SETTING);
  if (device.pending_setting_() != nullptr)
    device.request_(Task::TASK_SETTING);
}

// After the list: whether it is the end, then pairs of index and value
void HomematicIP::receive_settings_(Device &device, std::span<const uint8_t> message) {
  if (message.size() < CONFIGURATION_VALUES_START || message[3] != CONFIGURATION_VALUES)
    return;
  for (Setting *setting = device.settings_; setting != nullptr; setting = setting->next_) {
    if (setting->channel_ != message[2] || setting->list_ != message[8] || setting->stored_.is_pending)
      continue;
    uint16_t value = 0;
    uint8_t found = 0;
    for (size_t i = CONFIGURATION_VALUES_START; i + 1 < message.size(); i += 2) {
      const uint8_t byte = message[i] - setting->index_;
      if (byte < setting->size_) {
        value |= message[i + 1] << 8 * (setting->size_ - 1 - byte);
        found++;
      }
    }
    if (found == setting->size_)
      setting->finish_(value);
  }
}

#ifdef USE_HOMEMATICIP_RECORDER
// Any answer leads to the next request, as a device may refuse to read one of its channels
void HomematicIP::record_settings_(Device &device, std::span<const uint8_t> answer) {
  const bool has_values = (answer[0] & TYPE_MASK) == TYPE_CONFIGURATION &&
                          answer.size() >= CONFIGURATION_VALUES_START && answer[3] == CONFIGURATION_VALUES;
  const auto next = has_values ? device.recorder_->add_settings(answer[9], answer.subspan(CONFIGURATION_VALUES_START))
                               : device.recorder_->add_settings(Recorder::NOTHING_MORE, {});
  if (next.has_value()) {
    device.read_settings(next->channel, next->list, next->start);
  } else {
    device.recorder_->finish();
  }
}
#endif

void HomematicIP::fail_exchange_() {
  Device &device = *std::exchange(this->exchange_.device, nullptr);
  device.setting_step_ = 0;  // It may have restarted
  // Without an answer or the time, the device asks again
  if (!is_answer_task(this->exchange_.task)) {
    if (++device.failures_ == MAX_FAILURES) {
      // Contact starts again when the device sends something, or with the next command
      device.failures_ = 0;
#ifdef USE_HOMEMATICIP_RECORDER
      if (device.recorder_ != nullptr)
        device.recorder_->finish();
#endif
      if (this->exchange_.step == Step::STEP_ANSWER) {
        if (this->exchange_.task == Task::TASK_STATUS) {
          // It may send other messages instead of an answer. They would lead to the next request, and that to more
          // messages, without an end.
          device.verified_ = true;
          device.requested_ &= ~static_cast<uint16_t>(Task::TASK_STATUS);  // Nor for its other channels
          this->set_timeout(this->number_(device), STATUS_RETRY_MS, [&device]() {
            device.verified_ = false;
            device.request_(Task::TASK_STATUS);
          });
        }
        // It acknowledged the last request, but its answer did not come, or showed that nothing had changed
        this->report_failure_(device, LOG_STR("it did not carry out a request"));
      } else {
        this->lose_contact_(device, LOG_STR("no reply"));
      }
      if (device.unsent_levels_ != 0) {
        this->set_timeout(this->number_(device), LEVEL_RETRY_MS, [&device]() {
          if (device.unsent_levels_ != 0)
            device.request_(Task::TASK_LEVEL);
        });
      }
      return;
    }
    device.request_(this->exchange_.task);
  }
  device.requested_ |= this->exchange_.others;
}

void HomematicIP::report_failure_(Device &device, const LogString *failure) {
  ESP_LOGW(TAG, "Device %" PRIu32 ": %s", this->number_(device), LOG_STR_ARG(failure));
  if (!device.is_requested_(Task::TASK_COMMAND))  // Which is still to come
    device.publish_({}, true);
}

// A device that sleeps cannot be asked, so only its silence shows that it is gone
void HomematicIP::expect_message_(Device &device) {
  if (!device.is_sleeping_)
    return;
  this->set_timeout(this->number_(device), MAX_SILENCE_MS,
                    [this, &device]() { this->lose_contact_(device, LOG_STR("no message for 15 minutes")); });
}

void HomematicIP::lose_contact_(Device &device, const LogString *failure) {
  this->cancel_timeout(this->number_(device));
  device.verified_ = false;  // Its counter may start lower after a change of the battery
  if (std::exchange(device.may_be_reset_, false))
    device.set_paired_(false);
  device.publish_contact_(NAN);
  this->report_failure_(device, failure);
#ifdef USE_HOMEMATICIP_RECORDER
  if (device.recorder_ != nullptr)
    device.recorder_->finish();
#endif
}

bool HomematicIP::start_exchange_(uint32_t now) {
  for (size_t i = 0; i < this->devices_.size(); i++) {
    // They take turns, so that one that does not reply cannot hold up the others for long
    Device *device = this->devices_[this->next_device_];
    this->next_device_ = (this->next_device_ + 1) % this->devices_.size();
    const Task task = device->next_task_();
    if (task == Task::TASK_NONE || (task >= Task::TASK_COMMAND && !device->retry_.ready(now)))
      continue;
    const bool is_command = device->is_requested_(Task::TASK_COMMAND);
    const bool is_urgent = is_command || (device->is_requested_(Task::TASK_LEVEL) && device->closing_levels_() != 0);
    uint32_t reserved_ms = 0;
    if (!is_answer_task(task))
      reserved_ms = RESERVED_FOR_ANSWERS_MS + (is_urgent ? 0 : RESERVED_FOR_COMMANDS_MS);
    if (!this->can_request_(reserved_ms) || !this->prepare_counter_()) {
      // These would come too late. The device sends a message again that is not answered. Levels wait, as only the last
      // ones count, so that something that sets them all the time leaves airtime for commands.
      for (const Task late : {Task::TASK_ANSWER, Task::TASK_TIME, Task::TASK_COMMAND})
        device->requested_ &= ~static_cast<uint16_t>(late);
      device->answers_.clear();
      device->setting_step_ = 0;  // The device does not wait that long for the next step
      device->request_(Task::TASK_STATUS);
      if (is_command) {
        this->report_failure_(
            *device, LOG_STR("command dropped, as the time or a saved counter is missing, or the airtime used up"));
      }
      continue;
    }
    // Making the frame can request the task again
    const uint16_t others = std::exchange(device->requested_, 0) & ~static_cast<uint16_t>(task);
    this->exchange_ = {.device = device, .frame = this->make_task_(*device, task), .at = now, .task = task};
    this->exchange_.others = others;
    return true;
  }
  return false;
}

void HomematicIP::continue_exchange_(uint32_t now) {
  Exchange &exchange = this->exchange_;
  if (now - this->last_received_ < QUIET_MS || (exchange.device == nullptr && !this->start_exchange_(now)) ||
      !reached(now, exchange.at))
    return;
  if (exchange.step == Step::STEP_SEND) {
    // If the channel is busy, this counts as a lost frame, but leaves it more time
    const bool is_sent = this->send_(exchange.frame, this->request_airtime_);
    exchange.sends++;
    exchange.step = is_sent ? Step::STEP_ACKNOWLEDGEMENT : Step::STEP_BUSY;
    exchange.at = millis() + (is_sent ? ACKNOWLEDGEMENT_TIMEOUT_MS : BUSY_TIMEOUT_MS);
  } else if (exchange.step != Step::STEP_ANSWER && exchange.sends < MAX_SENDS) {
    // The same frame again, which the device recognizes if only its reply was lost
    exchange.step = Step::STEP_SEND;
    exchange.at = now + random_uint32() % ACKNOWLEDGEMENT_TIMEOUT_MS;
  } else {
    if (!is_answer_task(exchange.task))
      exchange.device->verified_ = false;  // It may have forgotten the counter
    this->fail_exchange_();
  }
}

void HomematicIP::loop() {
  const uint32_t now = millis();  // Not the start of this pass, as a message may have arrived since
  if (!this->pairing_reply_.has_value()) {
    this->continue_exchange_(now);
  } else if (reached(now, this->pairing_reply_at_)) {
    this->send_(*this->pairing_reply_, this->reply_airtime_);  // If it cannot be sent, the device asks again
    this->pairing_reply_.reset();
  }
  if (this->pairing_.device != nullptr && reached(now, this->pairing_.deadline)) {
    ESP_LOGW(TAG, "Device %" PRIu32 ": not paired in time, check its code and the radio settings",
             this->number_(*this->pairing_.device));
    this->pairing_ = {};
  }
}

}  // namespace esphome::homematicip
