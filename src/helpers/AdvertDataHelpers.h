#pragma once

#include <stddef.h>
#include <stdint.h>
#include <Mesh.h>

#define ADV_TYPE_NONE         0
#define ADV_TYPE_CHAT         1
#define ADV_TYPE_REPEATER     2
#define ADV_TYPE_ROOM         3
#define ADV_TYPE_SENSOR       4
//FUTURE: 5..15

#define ADV_LATLON_MASK       0x10
#define ADV_FEAT1_MASK        0x20   // ADV_CAP_* bits
#define ADV_FEAT2_MASK        0x40   // antenna, see AdvertAntenna
#define ADV_NAME_MASK         0x80

// feature 1: what this node can do.  Sent only if ADV_CAPABILITIES is not zero.
#define ADV_CAP_VERSION_MASK   0x000F   // newest packet version it can read (0 = not stated)
#define ADV_CAP_RELAYS_NEWER   0x0010   // relays packets of versions it cannot read
#define ADV_CAP_V2_IN_V1       0x0020   // reads version 2 packets carried inside version 1
#define ADV_CAP_V2_NATIVE_OK   0x0040   // owner allows version 2 packets to be sent as such
#ifndef ADV_CAPABILITIES
  #define ADV_CAPABILITIES     0
#endif

/**
 * \brief  Feature 2: how high the antenna is, and its gain.  With this and a terrain map, others can work out whom it can see.
 *
 *  Bits 0-11 are the height, 0 = not stated.  If bit 15 is not set, it is in metres above the ground, as the owner has entered it.  If it
 *  is set, it comes from GPS: above sea level, in steps of 2 m from -500 m.  Bits 12-14 are the gain, as an index into GAINS.
 */
struct AdvertAntenna {
  static const uint16_t HEIGHT_MASK = 0x0FFF, ABOVE_SEA = 0x8000;
  static const int GAIN_SHIFT = 12, SEA_STEP = 2, SEA_MIN = -500;
  static int gainOf(int index) { static const int8_t GAINS[] = {-1, 0, 2, 3, 5, 6, 8, 10}; return GAINS[index & 7]; }     // dBi.  -1 = not stated, 10 = or more

  static uint16_t encodeGain(int dbi) {       // the highest that is not more than this
    int i = 7;
    while (i > 1 && gainOf(i) > dbi) i--;
    return i << GAIN_SHIFT;
  }
  static uint16_t aboveGround(int metres) { return metres < 0 ? 0 : metres > HEIGHT_MASK ? HEIGHT_MASK : metres; }
  static uint16_t aboveSea(int metres) {
    int steps = (metres - SEA_MIN) / SEA_STEP;
    return ABOVE_SEA | (steps < 1 ? 1 : steps > HEIGHT_MASK ? HEIGHT_MASK : steps);
  }

  static bool hasHeight(uint16_t f) { return (f & HEIGHT_MASK) != 0; }
  static bool isAboveSea(uint16_t f) { return (f & ABOVE_SEA) != 0; }
  static int getHeight(uint16_t f) { return isAboveSea(f) ? (f & HEIGHT_MASK) * SEA_STEP + SEA_MIN : f & HEIGHT_MASK; }
  static int getGain(uint16_t f) { return gainOf(f >> GAIN_SHIFT); }
};

class AdvertDataBuilder {
  uint8_t _type;
  bool _has_loc;
  const char* _name;
  int32_t _lat, _lon;
  uint16_t _extra1 = ADV_CAPABILITIES;
  uint16_t _extra2 = 0;
public:
  AdvertDataBuilder(uint8_t adv_type) : _type(adv_type), _name(NULL), _has_loc(false) { }
  AdvertDataBuilder(uint8_t adv_type, const char* name) : _type(adv_type), _name(name), _has_loc(false) { }
  AdvertDataBuilder(uint8_t adv_type, const char* name, double lat, double lon) : 
      _type(adv_type), _name(name), _has_loc(true), _lat(lat * 1E6), _lon(lon * 1E6)  { }

  void setFeat1(uint16_t extra) { _extra1 = extra; }
  void setFeat2(uint16_t extra) { _extra2 = extra; }

  /**
   * \brief  encode the given advertisement data.
   * \param app_data  dest array, must be MAX_ADVERT_DATA_SIZE
   * \returns  the encoded length in bytes
   */
  uint8_t encodeTo(uint8_t app_data[]);
};

class AdvertDataParser {
  uint8_t _flags;
  bool _valid;
  char _name[MAX_ADVERT_DATA_SIZE];
  int32_t _lat, _lon;
  uint16_t _extra1;
  uint16_t _extra2;
public:
  AdvertDataParser(const uint8_t app_data[], uint8_t app_data_len);

  static bool isValidName(const char* name);

  bool isValid() const { return _valid; }
  uint8_t getType() const { return _flags & 0x0F; }
  uint16_t getFeat1() const { return _extra1; }
  uint16_t getFeat2() const { return _extra2; }

  bool hasName() const { return _name[0] != 0; }
  const char* getName() const { return _name; }

  bool hasLatLon() const { return (_flags & ADV_LATLON_MASK) != 0; }
  int32_t getIntLat() const { return _lat; }
  int32_t getIntLon() const { return _lon; }
  double getLat() const { return ((double)_lat) / 1000000.0; }
  double getLon() const { return ((double)_lon) / 1000000.0; }
};

class AdvertTimeHelper {
public:
  static void formatRelativeTimeDiff(char dest[], int32_t seconds_from_now, bool short_fmt);
};
