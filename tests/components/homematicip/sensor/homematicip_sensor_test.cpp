#ifdef USE_HOST
#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "esphome/components/homematicip/sensor/homematicip_sensor.h"
#include "esphome/components/homematicip/status.h"

namespace esphome::homematicip::testing {

using Bytes = std::vector<uint8_t>;

static float read(const Bytes &value, uint8_t first_bit, uint8_t bits, bool is_signed, float step, float offset = 0) {
  sensor::Sensor sensor;
  EXPECT_FALSE(publish_number(&sensor, value, first_bit, bits, is_signed, step, offset));
  return sensor.state;
}

// As recorded, with the numbers of the table in __init__.py
TEST(HomematicIPSensor, ReadsTheNumbers) {
  const Bytes meter{0, 1, 0x1B, 0x0E, 0x3F, 0, 0xA7, 0x8C, 0x0F, 0xFE};
  EXPECT_FLOAT_EQ(read(meter, 0, 24, false, 0.1f), 28.3f);
  EXPECT_FLOAT_EQ(read(meter, 24, 16, false, 0.01f), 36.47f);
  EXPECT_FLOAT_EQ(read(meter, 40, 16, false, 0.001f), 0.167f);
  EXPECT_FLOAT_EQ(read(meter, 56, 12, false, 0.1f), 224);
  EXPECT_FLOAT_EQ(read(meter, 68, 12, true, 0.01f, 50), 49.98f);
  EXPECT_FLOAT_EQ(read({0, 1, 0x35, 0, 0, 0, 0, 0x8D, 0x40, 2}, 68, 12, true, 0.01f, 50), 50.02f);
  const Bytes climate{0, 0xDB, 0x33};
  EXPECT_FLOAT_EQ(read(climate, 0, 16, true, 0.1f), 21.9f);
  EXPECT_FLOAT_EQ(read(climate, 16, 8, false, 1), 51);
  EXPECT_FLOAT_EQ(read({0xFF, 0xF1, 0x33}, 0, 16, true, 0.1f), -1.5f);
  EXPECT_FLOAT_EQ(read({0xB4}, 0, 8, false, 0.5f), 90);
  EXPECT_FLOAT_EQ(read({0x1B}, 0, 8, false, 0.1f), 2.7f);
}

TEST(HomematicIPSensor, ReadsAll32Bits) {
  const Bytes all{0xFF, 0xFF, 0xFF, 0xFF};
  EXPECT_FLOAT_EQ(read(all, 0, 32, false, 1), 4294967295.0f);
  EXPECT_FLOAT_EQ(read(all, 0, 32, true, 1), -1);
}

TEST(HomematicIPSensor, PublishesNothingWithoutAValue) {
  EXPECT_TRUE(std::isnan(read({}, 0, 8, false, 1)));
  EXPECT_TRUE(std::isnan(read({1, 2}, 0, 24, false, 1)));
}

// As recorded, before and after the device moved its only valve
TEST(HomematicIPSensor, ReadsThePositionOfEachValve) {
  sensor::Sensor position;
  const auto read_position = [&position](const Bytes &status, uint8_t channel) {
    EXPECT_FALSE(publish_valve_position(&position, find_value(status, 2, channel)));
    return position.state;
  };
  const Bytes moved{0x85, 7, 0x00, 0x80, 2, 1, 0, 6, 1, 0x80, 6, 2, 0x60};
  EXPECT_EQ(read_position(moved, 1), 0);
  EXPECT_EQ(read_position({0x05, 1, 0x00, 0x80, 6, 1, 0x80, 2, 3, 0x65}, 3), 50.5f);  // Made up
  EXPECT_EQ(read_position(moved, 2), 50.5f);                                          // Not included
  const Bytes unknown{0x85, 1,    0x04, 0x80, 2,    1, 0xFF, 2,    2, 0xFF, 2,    3, 0xFF, 2,
                      4,    0xFF, 2,    5,    0xFF, 2, 6,    0xFF, 2, 7,    0xFF, 2, 8,    0xFF};
  EXPECT_TRUE(std::isnan(read_position(unknown, 8)));
}

}  // namespace esphome::homematicip::testing
#endif  // USE_HOST
