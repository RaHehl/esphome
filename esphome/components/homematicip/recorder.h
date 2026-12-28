#pragma once

#include "esphome/core/defines.h"
#ifdef USE_HOMEMATICIP_RECORDER

#include <array>
#include <cstdint>
#include <span>
#include <string>

#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"
#include "pairing.h"

namespace esphome::homematicip {

/// Collects what a device sends, and its settings. The report helps to add support for it. It
/// contains no keys, and not the number of the device.
class Recorder final {
 public:
  void set_on_report(void (*callback)(const std::string &)) { this->on_report_ = callback; }

  /// The type is 0 if the model is not known.
  void setup(uint32_t preference, uint32_t type, bool is_sleeping);
  /// What the device tells about itself when it asks to be paired.
  void add_request(const PairingRequest &request);
  /// A device with a battery hears nothing most of the time. Without a type, the request was not seen.
  bool can_be_asked() const { return this->about_.type != 0 && (this->about_.mode[0] & HAS_BATTERY) == 0; }
  void add_message(std::span<const uint8_t> message);

  /// The settings are read in several steps, from channel 0 on.
  struct Position {
    uint8_t channel;
    uint8_t list;
    uint8_t start;
  };
  static constexpr uint8_t NOTHING_MORE = 0xFF;  // Instead of the index where the next values start
  void start_settings();
  /// Returns what to read next, or nothing if that was all.
  optional<Position> add_settings(uint8_t next_index, std::span<const uint8_t> values);
  bool is_reading() const { return this->is_reading_; }
  /// Makes the report with what there is, unless that was done already.
  void finish();

 protected:
  static constexpr uint8_t HAS_BATTERY = 0x04;
  static constexpr size_t MAX_MESSAGES = 40;
  static constexpr size_t MAX_MESSAGE_SIZE = 44;  // What fits into a frame
  /// Kept in flash, as the device only tells it when it is paired
  struct About {
    uint32_t type;
    std::array<uint8_t, 3> version;
    std::array<uint8_t, 2> mode;
  };
  struct Message {
    uint32_t at;     // The first time
    uint16_t count;  // How often the device sent the same
    uint8_t size;
    std::array<uint8_t, MAX_MESSAGE_SIZE> bytes;
  };

  std::array<Message, MAX_MESSAGES> messages_{};  // The oldest one is replaced
  uint32_t added_{0};
  void (*on_report_)(const std::string &){nullptr};
  std::string settings_;  // Only while the report is made
  Position position_{};   // What is read now
  uint8_t requests_{0};
  bool is_reading_{false};
  About about_{};
  ESPPreferenceObject preference_;
};

}  // namespace esphome::homematicip
#endif  // USE_HOMEMATICIP_RECORDER
