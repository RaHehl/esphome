#pragma once

#include <string>

#include "esphome/components/packet_interface/packet_interface.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"
#include "frame.h"
#include "pairing.h"
#include "recorder.h"
#include "status.h"

namespace esphome::homematicip {

/// What the access point sends to a device, the most urgent first. Also used as bits.
enum class Task : uint16_t {
  TASK_NONE = 0,
  TASK_COUNTER = 1,
  TASK_ANSWER = 2,
  TASK_TIME = 4,
  // The device answers the following ones
  TASK_COMMAND = 8,
  TASK_LEVEL = 16,
  TASK_STATUS = 32,
  TASK_LINK = 64,
  TASK_SETTING = 128,
  TASK_READ_SETTINGS = 256,
};

// Goes on with a channel and its level in steps of 0.5 %
static constexpr uint8_t COMMAND_SET_LEVEL = 2;
static constexpr uint8_t LEVEL_UNKNOWN = 0xFF;
// Its kind, a channel and parameters, such as a level with the time until it is reached and the time it lasts
using Command = StaticVector<uint8_t, 8>;

/// What a device reports: values, each of a type and from a channel.
struct Status {
  /// The bytes of a value. Empty if it is not included.
  std::span<const uint8_t> find(uint8_t type, uint8_t channel) const {
    return find_value(this->message, type, channel);
  }
  std::span<const uint8_t> message;
  /// The last one, if the device did not confirm it yet
  Command command;
  /// It was sent after the command, so it shows whether that was carried out. Without a message, the command was lost.
  bool is_answer;
};

class Device;

/// A value of one or two bytes that a device keeps in its memory, such as whether its buttons are locked. The device
/// gets it again when it was reset.
class Setting final {
 public:
  Setting(Device *device, uint8_t channel, uint8_t list, uint8_t index, uint8_t size);

  /// Sent until another value is set. Without it, nothing is sent before.
  void set_initial(uint16_t value) { this->stored_ = {.wanted = value, .is_set = true, .is_pending = true}; }
  void set(uint16_t value) { this->set_bits(UINT16_MAX, value); }
  /// For entities that share a value
  void set_bits(uint16_t mask, uint16_t value);
  /// Gets the value when the device confirms it, and at the start.
  HUB_PUBLISHER(value, uint16_t)

 protected:
  friend class Device;
  friend class HomematicIP;
  /// Kept in flash
  struct Stored {
    uint16_t value{0};
    uint16_t wanted{0};
    bool has_value{false};   // The device confirmed one
    bool is_set{false};      // Someone wants one
    bool is_pending{false};  // The device does not have it yet
  };

  void setup_();
  void save_();
  void reset_();
  /// The device has this value now, or refused the wanted one.
  void finish_(optional<uint16_t> value);
  void publish_();

  Device *const device_;
  Setting *next_;
  const uint8_t channel_, list_, index_, size_;
  Stored stored_{};
  ESPPreferenceObject preference_;
};

/// The connection to a device. Its entities send commands and get what it reports.
class Device {
 public:
  /// A device that sleeps only listens for a moment after it sent something.
  Device(uint32_t address, uint32_t type, uint8_t channel, bool is_sleeping = false)
      : address_(address), type_(type), status_channels_(1 << channel), channel_(channel), is_sleeping_(is_sleeping) {}

  uint8_t state_channel() const { return this->channel_; }
  uint8_t command_channel() const { return this->channel_ + 1; }
  /// Also asks for the values of this channel, as an answer has only those of similar channels.
  void add_status_channel(uint8_t channel) { this->status_channels_ |= 1 << channel; }
  /// Sent as soon as possible. Replaces a command that was not sent yet, as a device has only one thing to control.
  template<size_t N> void send_command(const uint8_t (&command)[N]) {
    this->retry_.reset();
    this->command_ = StaticVector<uint8_t, N>(std::begin(command), std::end(command));  // It has to fit
    this->request_(Task::TASK_COMMAND);
  }
  /// For a device that controls something with each of its first 8 channels. Sets it in steps of 0.5 %. Unlike a
  /// command, a level that is lost is sent later.
  void set_level(uint8_t channel, uint8_t level) {
    this->levels_[channel - 1] = level;
    this->unsent_levels_ |= 1 << (channel - 1);
    this->request_(Task::TASK_LEVEL);
  }
  /// To be called when the device may have changed them. There may be more than fit into one answer.
  void read_settings(uint8_t channel, uint8_t list, uint8_t start = 0) {
    this->read_channel_ = channel;
    this->read_list_ = list;
    this->read_start_ = start;
    this->request_(Task::TASK_READ_SETTINGS);
  }
  /// The device sends a press of this button only when it is linked with it.
  void add_button(uint8_t channel) { this->buttons_ |= 1 << channel; }
  /// Gets the channel of a pressed button and whether the press was long.
  HUB_PUBLISHER(button, uint8_t, bool)
  /// False if the device was never paired, or was reset since.
  bool is_paired() const { return this->identity_.is_paired; }
  /// Gets the strength of each signal from the device, and NAN when it does not reply any more.
  HUB_PUBLISHER(contact, float)
  /// An entity returns true if an answer shows that its command was not carried out, which is then sent again. Those
  /// that send none return false.
  HUB_PUBLISHER_RETURNING(bool, status, const Status &)

 protected:
  friend class HomematicIP;
  friend class Setting;
  /// Kept in flash. A new board that takes over a paired device does not know its number.
  struct Identity {
    Sgtin sgtin;
    bool is_paired;
  };
  void publish_contact_(float rssi) {
    if (this->contact_publisher_ != nullptr)
      this->contact_publisher_(rssi);
  }
  void set_paired_(bool is_paired);
  Setting *pending_setting_() const {
    Setting *setting = this->settings_;
    while (setting != nullptr && !setting->stored_.is_pending)
      setting = setting->next_;
    return setting;
  }
  bool publish_(std::span<const uint8_t> message, bool is_answer);
  void request_(Task task) {
    if (task == Task::TASK_STATUS) {
      if (this->is_sleeping_)
        return;  // It does not answer this, but reports each change
      this->unasked_channels_ = this->status_channels_;
    }
    this->requested_ |= static_cast<uint16_t>(task);
  }
  /// Those that are to become 0, which must not wait.
  uint8_t closing_levels_() const {
    uint8_t closing = 0;
    for (uint8_t i = 0; i < this->levels_.size(); i++)
      closing |= (this->levels_[i] == 0) << i;
    return closing & this->unsent_levels_;
  }
  bool is_requested_(Task task) const { return (this->requested_ & static_cast<uint16_t>(task)) != 0; }
  Task next_task_() const {
    const uint16_t most_urgent = this->requested_ & -this->requested_;  // The lowest bit
    return this->requested_ != 0 && !this->verified_ ? Task::TASK_COUNTER : static_cast<Task>(most_urgent);
  }

  const uint32_t address_;  // The device gets it when it is paired
  const uint32_t type_;     // Of the model, which the device sends when it asks to be paired
  Command command_;         // Until the device confirms it
  uint32_t counter_{0};     // Of the last frame that is certain to be from the device
  /// A counter of this side that the device has to send back, which no earlier recording can contain. 0 if not asked.
  uint32_t challenge_{0};
  uint32_t button_at_{0};
  Setting *settings_{nullptr};      // The first of a list
  Setting *sent_setting_{nullptr};  // Each is sent in several steps
  uint16_t sent_value_{0};
  uint16_t requested_{0};
  uint16_t status_channels_;  // One bit for each channel
  uint16_t unasked_channels_{0};
  const uint8_t channel_;
  const bool is_sleeping_;
  uint8_t sequence_{0};  // Of the last message to the device, which its answer contains
  uint8_t buttons_{0};   // One bit for each channel
  uint8_t unlinked_buttons_{0};
  std::array<uint8_t, 8> levels_{};
  uint8_t unsent_levels_{0};  // One bit for each, until the device confirms it
  uint8_t sent_index_{0};
  uint8_t sent_level_{0};
  uint8_t button_sequence_{0};
  uint8_t setting_step_{0};
  uint8_t read_channel_{0};
  uint8_t read_list_{0};
  uint8_t read_start_{0};
  uint8_t time_type_{0};  // Of the reply to a request for the time
  uint8_t time_sequence_{0};
  StaticRingBuffer<uint8_t, 4> answers_;  // Sequence numbers of messages to answer, as a button can be pressed again
  uint8_t failures_{0};
  /// It sent the challenge back. Before, and after a failure, frames may be recordings, and it may ignore commands.
  bool verified_{false};
  RateLimiter<2500> retry_;  // Of a command that it ignored, as it may be busy
  /// Someone asked to be paired as this device. If it was the device, it does not reply at its address any more.
  bool may_be_reset_{false};
  bool is_unpairing_{false};  // Until it is paired again, as it may miss the last message
  Identity identity_{};
#ifdef USE_HOMEMATICIP_RECORDER
  Recorder *recorder_{nullptr};
#endif
  ESPPreferenceObject preference_;
};

/// How long the radio sent in the last hour, in slots of 5 minutes: the current one and all that are partly in the hour
class Airtime final {
 public:
  void add(uint32_t ms) { this->slots_ms_[0] += ms; }
  void start_slot();
  uint32_t used() const;

 protected:
  std::array<uint16_t, 13> slots_ms_{};
};

#ifdef USE_HOMEMATICIP_RECORDER
/// Can make a report, which helps to add support for more of what it does.
class ReportingDevice final : public Device {
 public:
  ReportingDevice(uint32_t address, uint32_t type, uint8_t channel, bool is_sleeping)
      : Device(address, type, channel, is_sleeping) {
    this->recorder_ = &this->own_recorder_;
  }
  void set_on_report(void (*callback)(const std::string &)) { this->own_recorder_.set_on_report(callback); }
  void create_report();

 protected:
  Recorder own_recorder_;
};
#endif

/// An access point for Homematic IP devices. A device that asks to be paired gets the network key, encrypted with the
/// key on its label. Each side ignores frames that do not count up. It learns the other's counter by sending its own.
class HomematicIP final : public Component {
 public:
  HomematicIP(packet_interface::PacketInterface *interface, time::RealTimeClock *clock, uint32_t address,
              const Key &network_key)
      : interface_(interface), clock_(clock), address_(address), network_key_(network_key) {}

  void setup() override;
  void loop() override;
  void dump_config() override;
  /// Lets a device join in the next minutes, with its number in the configuration and the text of its QR code.
  void pair(uint32_t number, const std::string &code);
  /// Makes a device forget the network key when it sends something the next time, unless this board restarts before. It
  /// can be paired again, also elsewhere, without being reset by hand.
  void unpair(uint32_t number);
  /// The airtime of the last hour, in percent of what is allowed.
  float airtime_percent();

  SLOT_LIST(Device, devices_, register_device, HOMEMATICIP_DEVICE_COUNT)

 protected:
  enum class Step : uint8_t { STEP_SEND, STEP_BUSY, STEP_ACKNOWLEDGEMENT, STEP_ANSWER };
  /// A frame that is sent until the device acknowledges it, and then waits for its answer.
  struct Exchange {
    Device *device{nullptr};
    Frame frame;
    uint32_t at{0};  // When to go on if nothing arrives
    Task task{Task::TASK_NONE};
    uint16_t others{0};  // What else was requested before it. Dropped if the device does not reply.
    Step step{Step::STEP_SEND};
    uint8_t sends{0};
  };

  struct Pairing {
    Device *device{nullptr};
    Label label;
    uint32_t deadline{0};          // When it cannot join any more
    uint32_t counter{UINT32_MAX};  // The lowest one that it was given to count from
  };

  void receive_(std::span<const uint8_t> packet, float rssi);
  void receive_pairing_request_(const Frame &frame, uint32_t now);
  void receive_from_device_(Device &device, Frame &frame, float rssi, uint32_t now);
  void handle_message_(Device &device, const Frame &frame, float rssi, uint32_t now);
  void receive_application_(Device &device, std::span<const uint8_t> message, uint32_t now);
  void receive_acknowledgement_(const Device &device, uint32_t now);

  void accept_pairing_(const Frame &frame, const PairingRequest &request, uint32_t now);
  void expect_message_(Device &device);
  void lose_contact_(Device &device, const LogString *failure);
  bool start_exchange_(uint32_t now);
  void continue_exchange_(uint32_t now);
  void finish_exchange_(bool accepted);
  void fail_exchange_();
  void finish_setting_step_(Device &device, bool accepted);
  void receive_settings_(Device &device, std::span<const uint8_t> message);
#ifdef USE_HOMEMATICIP_RECORDER
  void record_settings_(Device &device, std::span<const uint8_t> answer);
#endif
  void report_failure_(Device &device, const LogString *failure);
  Task current_task_(const Device &device) const {
    return this->exchange_.device == &device ? this->exchange_.task : Task::TASK_NONE;
  }
  uint32_t number_(const Device &device) const { return device.address_ - this->address_; }

  void update_airtime_();
  bool can_reply_();
  bool can_request_(uint32_t reserved_ms);  // For what is more urgent
  bool send_(const Frame &frame, Airtime &airtime);
  /// These encrypt, so they require prepare_counter_().
  Frame seal_(const Device &device, Content content, std::span<const uint8_t> payload) {
    return Frame::encrypted(this->address_, device.address_, content, payload, this->counter_++, this->network_key_);
  }
  Frame make_counter_(Device &device, uint8_t kind, uint32_t last_counter);
  Frame make_task_(Device &device, Task task);
  Frame make_reply_(Device &device, const Frame &frame);
  bool prepare_counter_();  // False while there is no counter that is certain to be new

  packet_interface::PacketInterface *interface_;
  time::RealTimeClock *clock_;
  const uint32_t address_;
  uint32_t counter_{0};        // Of the next frame. 0 if not known yet.
  uint32_t counter_limit_{0};  // All counters below it may have been used, also before a restart
  uint32_t pairing_reply_at_{0};
  uint32_t last_received_{0};
  uint32_t airtime_slot_started_{0};
  Airtime reply_airtime_;
  Airtime request_airtime_;
  const Key network_key_;
  optional<Frame> pairing_reply_;
  optional<Frame> unverified_;  // The last message of a sleeping device, which may be a recording
  Exchange exchange_;
  Pairing pairing_{};
  ESPPreferenceObject preference_;
  RateLimiter<1000> request_log_;
  RateLimiter<10000> save_retry_;
  uint8_t next_device_{0};
  bool clock_used_{false};
};

}  // namespace esphome::homematicip
