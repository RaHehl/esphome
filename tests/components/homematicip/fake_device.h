#pragma once

#ifdef USE_HOST
#include "common.h"

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

#include "esphome/components/homematicip/homematicip.h"
#include "esphome/components/host/preferences.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"

namespace esphome::homematicip::testing {

// Another device
static const std::string QR_CODE_2 = "XX01SG3014F711A000000000000002DLKFFEEDDCCBBAA99887766554433221100";
static constexpr uint32_t DEVICE_2 = ACCESS_POINT + 255;
static constexpr uint32_t UNPAIRED_ADDRESS = 0x1ED165;

struct Radio;

/// Behaves like the devices whose radio traffic was recorded, with their reply times.
struct FakeDevice {
  FakeDevice(Radio &radio, uint32_t type) : radio(radio), type(type) {}
  virtual ~FakeDevice() = default;
  /// The flags and values of a status, without its number.
  virtual Bytes status() = 0;
  /// The answer when it is asked for the state of a channel.
  virtual Bytes channel_status(uint8_t channel) {
    EXPECT_EQ(channel, this->state_channel);
    return this->status();
  }
  /// Carries out a command. Returns the flags and values of the answer.
  /// Without them, the device only confirms it, a bit later.
  virtual Bytes command(const Bytes &command, uint32_t now) = 0;
  virtual void act(uint32_t now) {}
  void report(uint32_t at = 0) {
    Bytes message = this->status();
    message.insert(message.begin(), {0x05, this->sequence++});
    this->send(Content::CONTENT_APPLICATION, message, at);
  }
  virtual void receive(const Bytes &packet, uint32_t now);
  void loop(uint32_t now);
  void request_pairing(uint32_t at);
  Frame pairing_request() const;
  void receive_pairing(const Frame &frame, uint32_t now);
  void unpair(const Bytes &message, const Frame &frame, uint32_t now);
  void press(uint8_t button) { this->send(Content::CONTENT_APPLICATION, {0x88, this->sequence++, button, 1}, 0); }
  void send(Content content, const Bytes &payload, uint32_t at);
  // As after a reset by hand
  void forget() {
    this->paired = this->knows_counter = this->is_ready = false;
    this->address = UNPAIRED_ADDRESS;
    this->send_again = 0;
    this->plan.clear();
  }
  /// As recorded: one message to start, one for each byte, and one to store them all.
  void configure(const Bytes &message, uint32_t now);
  /// Acknowledges a message and answers it in the same frame.
  void answer(const Bytes &message, uint32_t now, Content content = Content::CONTENT_APPLICATION);

  Radio &radio;
  Label label{*Label::parse(QR_CODE)};
  Key network_key{};
  uint32_t address{UNPAIRED_ADDRESS};
  uint32_t access_point{0};
  uint32_t counter{0};
  uint32_t other_counter{0};
  uint32_t next_request{0};
  uint32_t send_again{0};
  uint32_t type;
  std::array<uint8_t, 2> mode{0, 3};
  uint8_t sequence{1};
  uint8_t state_channel{3};
  bool paired{false};
  bool knows_counter{false};
  bool is_ready{false};  // To be unpaired
  bool refuses{false};
  /// Answers commands without its new state
  bool only_confirms{false};
  /// Acknowledges commands and status requests, but nothing follows
  bool only_acknowledges{false};
  uint8_t last_number{0};
  int commands{0};
  int counter_requests{0};
  int repeated{0};
  Bytes counter_reply;
  std::vector<uint8_t> answers;
  std::vector<uint8_t> links;
  /// By channel, list and index
  std::map<std::array<uint8_t, 3>, uint8_t> memory;
  std::map<std::array<uint8_t, 3>, uint8_t> not_stored;
  uint8_t list{0};
  bool is_configured{false};
  int stored{0};
  /// Stops to answer at the message with this kind
  uint8_t deaf_to{0};
  /// Replaces the answer to a request for settings, unless it returns nothing
  std::function<Bytes(const Bytes &)> read_answer;
  uint32_t read_delay{60};
  std::vector<Bytes> time_replies;
  Frame last;
  std::deque<std::pair<uint32_t, Bytes>> plan;
};

/// The channel between the access point and the switch. Frames take their time, collide and get lost.
struct Radio : public packet_interface::PacketInterface {
  Radio() : PacketInterface(Frame::MAX_SIZE) {}
  bool send_to_interface(const packet_interface::PacketBuffer &data,
                         const packet_interface::PacketMetaData & /*meta_data*/) override {
    this->now = millis();  // The hub waits before it replies
    if (this->jammed || this->is_busy())
      return false;
    Bytes packet(data.size());
    data.copy_to(packet.data(), packet.size());
    this->sent.push_back(packet);
    this->sent_at.push_back(this->now);
    this->transmit(true, packet);
    return true;
  }
  // Also after weeks, and when the milliseconds overflow
  bool is_over(uint32_t end) const { return static_cast<int32_t>(this->now - end) >= 0; }
  bool is_busy() const {
    return std::ranges::any_of(this->on_air, [this](const OnAir &frame) { return !this->is_over(frame.end); });
  }
  void transmit(bool from_access_point, const Bytes &packet) {
    const bool collision = this->is_busy();
    if (collision) {
      for (auto &frame : this->on_air)
        frame.lost = true;
    }
    const uint32_t end = this->now + (packet.size() + 15) * 8 / 10 + 1;
    int &lose = from_access_point ? this->lose_from_access_point : this->lose_from_device;
    const bool lost = collision || lose > 0 || std::uniform_real_distribution<>(0, 1)(this->random) < this->loss;
    lose -= lose > 0;
    this->on_air.push_back({end, packet, from_access_point, lost});
    if (!collision || static_cast<int32_t>(end - this->busy_until) > 0)
      this->busy_until = end;
  }
  void step() {
    std::erase_if(this->waiting, [this](const auto &frame) {
      if (frame.first > this->now)
        return false;
      this->transmit(false, frame.second);
      return true;
    });
    while (!this->on_air.empty() && this->is_over(this->on_air.front().end)) {
      const auto frame = this->on_air.front();
      this->on_air.pop_front();
      if (frame.lost)
        continue;
      if (frame.from_access_point) {
        for (FakeDevice *device : this->devices)
          device->receive(frame.packet, this->now);
      } else {
        packet_interface::PacketMetaData meta_data;
        meta_data.rssi = -60;
        this->on_receive_from_interface_(packet_interface::PacketBuffer(frame.packet), meta_data);
      }
    }
  }

  void forget_listeners() {
    std::destroy_at(&this->callback_);
    std::construct_at(&this->callback_);
  }

  struct OnAir {
    uint32_t end;
    Bytes packet;
    bool from_access_point;
    bool lost;
  };
  std::vector<FakeDevice *> devices;
  std::deque<OnAir> on_air;
  std::vector<std::pair<uint32_t, Bytes>> waiting;
  std::vector<Bytes> sent;
  std::vector<uint32_t> sent_at;
  bool jammed{false};
  // How many of the next frames in each direction are lost
  int lose_from_access_point{0};
  int lose_from_device{0};
  std::mt19937 random{1};  // NOLINT(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed) reproducible
  double loss{0};
  uint32_t now{0};
  uint32_t busy_until{0};
};

inline void FakeDevice::send(Content content, const Bytes &payload, uint32_t at) {
  this->last =
      Frame::encrypted(this->address, this->access_point, content, payload, this->counter++, this->network_key);
  this->send_again = std::max(at, this->radio.now) + 150;
  this->radio.waiting.emplace_back(at, to_packet(this->last));
}

inline void FakeDevice::answer(const Bytes &message, uint32_t now, Content content) {
  this->send(content, message, now + 10);
  this->last.set_acknowledges();
  this->radio.waiting.back().second = to_packet(this->last);
}

inline void FakeDevice::configure(const Bytes &message, uint32_t now) {
  const uint8_t channel = message[2], kind = message[3];
  uint8_t error = this->refuses ? 0x81 : 0;
  if (kind == this->deaf_to)
    return;
  if (kind == 5) {
    ASSERT_EQ(Bytes(message.begin() + 4, message.begin() + 8), (Bytes{0, 0, 0, 0}));
    ASSERT_EQ(message.size(), 10u);
    this->list = message[8];
    this->not_stored.clear();
    this->is_configured = true;
  } else if (kind == 8) {
    ASSERT_EQ(message.size(), 6u);
    ASSERT_TRUE(this->is_configured);
    this->not_stored[{channel, this->list, message[4]}] = message[5];
  } else if (kind == 6) {
    ASSERT_EQ(message.size(), 4u);
    ASSERT_TRUE(this->is_configured);
    this->is_configured = false;
    this->stored++;
    for (const auto &[address, value] : this->not_stored)
      this->memory[address] = value;
  } else {
    ASSERT_EQ(message, (Bytes{0xC1, message[1], channel, 4, 0, 0, 0, 0, message[8], message[9]}));
    Bytes reply{0x01, message[1], channel, 0x0B, 0, 0, 0, 0, message[8], 0xFF};
    for (const auto &[address, value] : this->memory) {
      if (address[0] != channel || address[1] != message[8] || address[2] < message[9])
        continue;
      if (reply.size() + 2 > 38) {
        reply[9] = address[2];  // Where to go on
        break;
      }
      reply.insert(reply.end(), {address[2], value});
    }
    if (const Bytes other = this->read_answer ? this->read_answer(message) : Bytes{}; !other.empty())
      reply = other;
    this->plan.push_back({now + this->read_delay, reply});
    return;
  }
  this->plan.push_back({now + 60, {0x02, message[1], error}});
}

inline Frame FakeDevice::pairing_request() const {
  Bytes payload{0x10};
  payload.insert(payload.end(), this->label.sgtin.begin(), this->label.sgtin.end());
  payload.insert(payload.end(), {0, 1, 0, 0, uint8_t(this->type >> 8), uint8_t(this->type)});
  payload.insert(payload.end(),
                 {1, 22, 8, this->mode[0], this->mode[1], 0xEA, 2, 23, 0, 9, 9, 9, 9, 1, 2, 3, 4, 5, 6, 7, 8});
  return Frame::plain(this->address, 0xF00003, Content::CONTENT_NETWORK_MANAGEMENT, payload);
}

inline void FakeDevice::receive_pairing(const Frame &frame, uint32_t now) {
  const auto accept = frame.payload();
  ASSERT_EQ(accept.size(), sizeof(PairingAccept));
  // The other test checks how it is encrypted, so this only makes the same again from the parts that can be read
  std::array<uint8_t, 12> random;
  std::copy_n(&accept[10], 8, std::copy_n(&accept[2], 4, random.begin()));
  const uint32_t new_address = encode_uint24(accept[34], accept[35], accept[36]);
  const auto new_counter = encode_value<uint32_t>(&accept[37]);
  const Frame request = this->pairing_request();
  if (!std::ranges::equal(accept, make_pairing_accept(this->label, *PairingRequest::parse(request), NETWORK_KEY,
                                                      new_address, new_counter, random)))
    return;  // The access point does not know the key on the label
  this->network_key = NETWORK_KEY;
  this->access_point = frame.source();
  this->paired = true;
  this->radio.waiting.emplace_back(now + 10, to_packet(Frame::acknowledgement(frame)));
  this->address = new_address;
  this->counter = new_counter;
  this->send(Content::CONTENT_NETWORK_MANAGEMENT, {0x30}, now + 150);
}

// As recorded: it asks to be paired again a few seconds later
inline void FakeDevice::unpair(const Bytes &message, const Frame &frame, uint32_t now) {
  if (message == Bytes{0xF0}) {
    this->is_ready = true;
    this->answer({0xF1}, now, Content::CONTENT_NETWORK_MANAGEMENT);
    return;
  }
  ASSERT_EQ(message, Bytes{0xF2});
  ASSERT_TRUE(this->is_ready);
  this->radio.waiting.emplace_back(now + 10, to_packet(Frame::acknowledgement(frame)));
  this->forget();
  this->next_request = now + 3500;
}

inline void FakeDevice::request_pairing(uint32_t at) {
  this->radio.waiting.emplace_back(at, to_packet(this->pairing_request()));
}

inline void FakeDevice::loop(uint32_t now) {
  if (!this->paired) {
    if (this->next_request != 0 && now >= this->next_request) {
      this->next_request = now + 10000;
      this->request_pairing(now);
    }
    return;
  }
  this->act(now);
  if (this->send_again != 0 && now >= this->send_again) {
    this->radio.waiting.emplace_back(now, to_packet(this->last));
    this->send_again = now + 150 + this->radio.random() % 100;
  }
  if (this->send_again == 0 && !this->plan.empty() && now >= this->plan.front().first) {
    this->send(Content::CONTENT_APPLICATION, this->plan.front().second, now);
    this->plan.pop_front();
  }
}

inline void FakeDevice::receive(const Bytes &packet, uint32_t now) {
  Frame frame;
  ASSERT_TRUE(frame.decode(packet));
  if (frame.destination() != this->address)
    return;
  if (frame.is_acknowledgement()) {
    if (frame.source() == this->access_point)
      this->send_again = 0;
    return;
  }
  if (!frame.is_encrypted()) {
    this->receive_pairing(frame, now);
    return;
  }
  if (!this->paired || frame.source() != this->access_point || !frame.decrypt(this->network_key))
    return;
  const Bytes payload(frame.payload().begin(), frame.payload().end());
  if (frame.content() == Content::CONTENT_COUNTER) {
    this->send_again = 0;
    this->other_counter = frame.counter();
    this->knows_counter = true;
    if (payload[1] == 1)  // The reply to a request of its own
      return;
    ASSERT_EQ(payload[1], 3);
    this->counter_requests++;
    Bytes reply{0, 1, 0, 0, 0, 0};
    put_be32(&reply[2], frame.counter());
    this->send(Content::CONTENT_COUNTER, reply, now + 10);
    this->counter_reply = to_packet(this->last);
    return;
  }
  if (!this->knows_counter || frame.counter() < this->other_counter)
    return;
  const bool is_repeated = frame.counter() == this->other_counter;
  this->repeated += is_repeated;
  this->other_counter = frame.counter();
  if (frame.acknowledges())
    this->send_again = 0;
  if (frame.content() == Content::CONTENT_NETWORK_MANAGEMENT) {
    this->unpair(payload, frame, now);
    return;
  }
  const uint8_t kind = payload[0], number = payload[1];
  const bool is_command = kind == 0x86, is_status_request = kind == 0xA1;
  this->last_number = number;
  const bool will_answer = (is_command || is_status_request) && !this->refuses && !this->only_acknowledges;
  if (is_repeated || !will_answer)
    this->radio.waiting.emplace_back(now + 10, to_packet(Frame::acknowledgement(frame)));
  if (is_repeated)
    return;
  if (is_command)
    ASSERT_GT(payload.size(), 2u);
  this->commands += is_command;
  if (will_answer) {
    if (is_status_request)
      ASSERT_EQ(payload.size(), 3u);
    Bytes message =
        is_command ? this->command(Bytes(payload.begin() + 2, payload.end()), now) : this->channel_status(payload[2]);
    if (message.empty()) {
      this->radio.waiting.emplace_back(now + 10, to_packet(Frame::acknowledgement(frame)));
      this->plan.push_back({now + 60, {0x02, number, 0}});
      return;
    }
    message[0] |= 0x20;
    message.insert(message.begin(), {0x05, number});
    this->answer(is_command && this->only_confirms ? Bytes{0x02, number, 0} : message, now);
  } else if (kind == 0x02) {
    ASSERT_EQ(payload, (Bytes{kind, number, 0}));
    this->answers.push_back(number);
  } else if (kind == 0xC1) {
    this->configure(payload, now);
  } else if (kind == 0x81) {
    ASSERT_EQ(Bytes(payload.begin() + 3, payload.end()), (Bytes{1, 0x12, 0x34, 0x56, 0, 0, 0x80}));
    this->links.push_back(payload[2]);
    this->plan.push_back({now + 60, {0x02, number, uint8_t(this->refuses ? 0x81 : 0)}});
  } else if (kind == 0x23 || kind == 0x63) {
    this->time_replies.push_back(payload);
  } else if (!is_command && !is_status_request) {
    ADD_FAILURE() << "unknown message " << int(kind);
  } else if (this->refuses) {
    this->plan.push_back({now + 60, {0x02, number, 0x81}});
  }
}

class FakeClock : public time::RealTimeClock {
 public:
  void update() override {}
  time_t timestamp_now() override {
    return this->timestamp == 0 ? 0 : this->timestamp + (millis() - this->started) / 1000;
  }
  const uint32_t started{millis()};
  time_t timestamp{1800000000};
};

/// Preferences that are written to a folder of their own.
class TestPreferences {
 public:
  TestPreferences() : previous_(global_preferences), previous_host_(host::host_preferences) {
    setenv("ESPHOME_PREFDIR", mkdtemp(this->directory_), 1);
    global_preferences = &this->preferences_;
    host::host_preferences = &this->preferences_;
  }
  // From now on, nothing can be written
  void fail() { std::filesystem::remove_all(this->directory_); }
  void work_again() { std::filesystem::create_directory(this->directory_); }
  ~TestPreferences() {
    global_preferences = this->previous_;
    host::host_preferences = this->previous_host_;
    unsetenv("ESPHOME_PREFDIR");
    std::filesystem::remove_all(this->directory_);
  }

 protected:
  char directory_[32]{"/tmp/esphome_homematicip_XXXXXX"};
  host::HostPreferences preferences_;
  ESPPreferences *previous_;
  host::HostPreferences *previous_host_;
};

/// The generated publishers are plain functions, so the entities of both devices are kept here.
inline std::vector<std::function<bool(const Status &)>> entities[2];
template<size_t N> bool publish(const Status &status) {
  bool is_ignored = false;
  for (const auto &entity : entities[N])
    is_ignored |= entity(status);
  return is_ignored;
}

/// A board that restarts forgets that something wanted a fast loop.
struct FastLoop : private HighFrequencyLoopRequester {
  static void reset() { num_requests = 0; }
};

/// An access point with devices around it.
class AccessPointTest : public ::testing::Test {
 protected:
  /// Creates the devices and entities, also after a restart.
  virtual void create() = 0;
  virtual void loop_entities() {}
  void SetUp() override { this->create_(); }
  void create_() {
    this->forget_timers_();
    this->hub_ = std::make_unique<HomematicIP>(&this->radio_, &this->clock_, ACCESS_POINT, NETWORK_KEY);
    for (auto &of_device : entities)
      of_device.clear();
    this->create();
  }
  template<size_t N = 0, typename T> void add_entity_(Device *device, T *entity) {
    entities[N].push_back([entity](const Status &status) { return entity->on_status(status); });
    device->set_status_publisher(publish<N>);
  }
  // As a new board does, or the same one if the preferences are kept
  void restart_(uint32_t after_ms = 10000) {  // By then nothing is left to send
    this->run_(after_ms);
    this->radio_.forget_listeners();
    FastLoop::reset();
    this->create_();
    this->start_();
  }
  void TearDown() override {
    this->radio_.loss = 0;
    this->radio_.jammed = false;
    this->run_(30000);  // Until nothing is left to send
    this->forget_timers_();
  }
  void forget_timers_() {
    if (this->hub_ != nullptr) {
      for (const uint32_t number : {1, 255})
        App.scheduler.cancel_timeout(this->hub_.get(), number);
    }
  }
  void start_() { this->hub_->call(); }
  void run_(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
      delay(1);
      this->radio_.now = millis();
      this->radio_.step();
      for (FakeDevice *device : this->radio_.devices)
        device->loop(this->radio_.now);
      App.scheduler.call(this->radio_.now);
      const LoopBlockingGuard guard{nullptr, nullptr, millis()};  // As in the main loop, after the radio's one
      this->hub_->loop();
      this->loop_entities();
    }
  }
  void pair_(FakeDevice &device) {
    this->start_();
    this->hub_->pair(1, QR_CODE);
    device.next_request = 1;
    this->run_(15000);  // Time for a second request, as the first one may collide with the status request at the start
    ASSERT_TRUE(device.paired);
  }
  // Every encrypted frame has a counter of its own, unless it is exactly the same frame
  void expect_unique_counters_() {
    std::map<uint32_t, Bytes> frames;
    for (const Bytes &packet : this->radio_.sent) {
      Frame frame;
      ASSERT_TRUE(frame.decode(packet));
      if (frame.is_acknowledgement() || !frame.is_encrypted())
        continue;
      const auto [entry, is_new] = frames.try_emplace(frame.counter(), packet);
      EXPECT_TRUE(is_new || entry->second == packet);
    }
  }

  TestPreferences preferences_;
  Radio radio_;
  FakeClock clock_;
  std::unique_ptr<HomematicIP> hub_;
};

}  // namespace esphome::homematicip::testing
#endif  // USE_HOST
