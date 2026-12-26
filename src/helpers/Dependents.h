#pragma once

#include <Mesh.h>

#define CTL_TYPE_ONLY_HEARS_YOU   0xB0     // sub-type of control packets, which nodes that do not know it ignore

/**
 * \brief  People who hear hardly anybody but one repeater.  That repeater must not leave out relays just because others have made them.
 *
 *  A companion that notices this about itself tells the repeater, with a small packet that nobody relays.  Older companions cannot do
 *  that.  But when they send something, and no other repeater ever picks it up at first hand, they probably depend on this one.
 *
 *  Margins are in dB above the weakest signal that the radio can decode.  Times are in seconds since start.
 */
class Dependents {        // for repeaters
public:
  static const int RESERVE = 10;          // dB to spare on top of what the weakest of them needs
  static const int NOBODY = 127;

  void onNotice(const uint8_t* payload, size_t len, const mesh::Identity& self, uint32_t now);

  /**
   * \brief  Call for every flood packet received, also for repeats, before anything is added to its path.
   */
  void onFloodRecv(const mesh::Packet* packet, const mesh::Identity& self, int margin, uint32_t now);

  /**
   * \returns  by how many dB the power may be reduced so that everybody who depends on us still hears it.  NOBODY if there are none.
   */
  int getSpareDecibels(uint32_t now) const;
  int count(uint32_t now) const;

private:
  static const uint32_t NOTICE_VALID_SECS = 36*60*60;       // notices come twice a day
  static const uint32_t LEARNED_VALID_SECS = 7*24*60*60;
  static const uint32_t WAIT_SECS = 60;                     // for other repeaters to relay what we heard at first hand

  struct Person {
    uint8_t id[2];
    int8_t margin;
    bool notified;            // else learned
    uint8_t heard, alone;     // learned: packets heard at first hand, and those of them that no other repeater picked up
    uint32_t at;              // 0 = unused
  } _people[16] = {};
  struct Pending {
    uint8_t hash[4], id[2];
    int8_t margin;
    bool others;
    uint32_t at;              // 0 = unused
  } _pending[8] = {};

  Person* find(const uint8_t* id, bool notified);
  void settle(uint32_t now);
  bool counts(const Person& p, uint32_t now) const;
};

class RepeaterCensus {     // for companions
public:
  /**
   * \brief  Call for every flood packet received, also for repeats.
   */
  void onFloodRecv(const mesh::Packet* packet, int margin);

  /**
   * \brief  Call every hour or so.
   * \returns  length of a notice to the only repeater that we hear well enough, or 0 if there is none or there are others too
   */
  int createNotice(const mesh::Identity& self, uint8_t* dest);
  static const int NOTICE_SIZE = 8;

private:
  struct Heard { uint8_t id[3]; uint8_t id_len; uint16_t count; int16_t margin_x16; } _heard[8] = {};
};
