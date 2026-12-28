#include <gtest/gtest.h>
#include <cstdio>
#include <cstring>
#include <string>
#include "../../src/helpers/AdvertDataHelpers.cpp"

TEST(AdvertAntenna, HeightAboveGround) {
  for (int m : {1, 12, 300, 4095}) {
    uint16_t f = AdvertAntenna::aboveGround(m);
    EXPECT_TRUE(AdvertAntenna::hasHeight(f));
    EXPECT_FALSE(AdvertAntenna::isAboveSea(f));
    EXPECT_EQ(AdvertAntenna::getHeight(f), m);
  }
  EXPECT_EQ(AdvertAntenna::getHeight(AdvertAntenna::aboveGround(9000)), 4095);
  EXPECT_FALSE(AdvertAntenna::hasHeight(AdvertAntenna::aboveGround(-5)));
}

TEST(AdvertAntenna, AltitudeAboveSea) {
  for (int m : {-430, -1, 0, 1, 87, 1917, 5000}) {
    uint16_t f = AdvertAntenna::aboveSea(m);
    EXPECT_TRUE(AdvertAntenna::hasHeight(f));
    EXPECT_TRUE(AdvertAntenna::isAboveSea(f));
    EXPECT_NEAR(AdvertAntenna::getHeight(f), m, 1);
  }
  EXPECT_EQ(AdvertAntenna::getHeight(AdvertAntenna::aboveSea(20000)), 7690);
  EXPECT_TRUE(AdvertAntenna::hasHeight(AdvertAntenna::aboveSea(-9000)));      // never looks like "not stated"
}

TEST(AdvertAntenna, Gain) {
  int expected[] = {0, 0, 2, 3, 3, 5, 6, 6, 8, 8, 10, 10, 10};
  for (int dbi = 0; dbi <= 12; dbi++) EXPECT_EQ(AdvertAntenna::getGain(AdvertAntenna::encodeGain(dbi)), expected[dbi]);
  EXPECT_EQ(AdvertAntenna::getGain(AdvertAntenna::aboveGround(12)), -1);
  uint16_t both = AdvertAntenna::aboveSea(250) | AdvertAntenna::encodeGain(6);
  EXPECT_EQ(AdvertAntenna::getHeight(both), 250);
  EXPECT_EQ(AdvertAntenna::getGain(both), 6);
}

TEST(AdvertAntenna, InAnAdvert) {
  uint8_t data[MAX_ADVERT_DATA_SIZE];
  AdvertDataBuilder builder(ADV_TYPE_REPEATER, "Hilltop", 41.7, -71.5);
  builder.setFeat2(AdvertAntenna::aboveGround(30) | AdvertAntenna::encodeGain(5));
  AdvertDataParser parser(data, builder.encodeTo(data));
  ASSERT_TRUE(parser.isValid());
  EXPECT_EQ(std::string(parser.getName()), "Hilltop");
  EXPECT_EQ(AdvertAntenna::getHeight(parser.getFeat2()), 30);
  EXPECT_EQ(AdvertAntenna::getGain(parser.getFeat2()), 5);
  EXPECT_NEAR(parser.getLat(), 41.7, 1e-5);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
