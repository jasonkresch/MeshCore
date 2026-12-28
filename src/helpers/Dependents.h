#pragma once

#include <Mesh.h>

#define CTL_TYPE_HOME_REPEATER   0xB0     // sub-type of control packets, which nodes that do not know it ignore

/**
 * \brief  People who hear only a few repeaters.  One of those must not leave out relays just because other repeaters have the packet.
 *
 *  Neighbour maps show repeaters, not people.  So a companion that hears few repeaters tells the best of them that it is its home
 *  repeater, with a small packet that nobody relays.  Older companions cannot do that.  But when they send something, and hardly any
 *  other repeater picks it up at first hand, they probably depend on this one.  To find out, some packets are a roll call: everybody
 *  who hears them at first hand relays them.
 *
 *  Times are in seconds since start.
 */
class Dependents {        // for repeaters
public:
  static const int FEW = 3;               // who hears more repeaters than this depends on none of them
  // Notices come twice a day and are not kept in flash, so after a start it takes this long to know everybody
  static const uint32_t WARM_UP_SECS = 15*60*60;

  void onNotice(const uint8_t* payload, size_t len, const mesh::Identity& self, uint32_t now);

  /**
   * \brief  Call for every flood packet received, also for repeats, before anything is added to its path.
   */
  void onFloodRecv(const mesh::Packet* packet, const mesh::Identity& self, uint32_t now);

  /**
   * \param  packet  heard straight from the person who made it
   * \returns  true if this packet is a roll call.  All repeaters come to the same answer.
   */
  static bool isRollCall(const mesh::Packet* packet);

  /**
   * \returns  number of people who depend on this repeater
   */
  int count(uint32_t now) const;

private:
  static const uint32_t NOTICE_VALID_SECS = 36*60*60;
  static const uint32_t LEARNED_VALID_SECS = 7*24*60*60;
  static const uint32_t WAIT_SECS = 60;                     // for other repeaters to relay what we heard at first hand

  struct Person {
    uint8_t id[2];
    bool notified;            // else learned
    uint32_t at;              // 0 = unused
  } _people[16] = {};
  struct Pending {
    uint8_t hash[4], id[2];
    uint8_t others;           // repeaters that heard the person at first hand too
    uint32_t at;              // 0 = unused
  } _pending[8] = {};

  void note(const uint8_t* id, bool notified, uint32_t now);
  void settle(uint32_t now);
};

/**
 * \brief  Which repeaters does this node hear, and do they run new firmware?  For all nodes that are not repeaters.
 *
 *  Margins are in dB above the weakest signal that the radio can decode.  Times are in seconds since start.
 */
class RepeaterCensus {
public:
  static const int NOTICE_SIZE = 8;
  static const int GOOD_MARGIN = 3;

  /**
   * \brief  Call for every packet received, also for repeats.
   */
  void onRecv(const mesh::Packet* packet, int margin, uint32_t now);

  /**
   * \brief  Call regularly.  About twice a day, at random times, this returns a notice to be sent to nodes in range.
   * \returns  its length, or 0 if there is nothing to send now
   */
  int poll(mesh::RNG& rng, uint8_t* dest, uint32_t now);

  /**
   * \brief  A notice to our home repeater: the one we hear best, if we hear no more than Dependents::FEW of them well.
   * \param  random_id  the same until the next start, and does not tell who we are
   * \returns  its length, or 0 if we do not need one, or cannot tell yet
   */
  int createNotice(const uint8_t random_id[2], uint8_t* dest, uint32_t now) const;

  /**
   * \returns  true if at least half of the repeaters that we hear send neighbour maps, so they repeat what gets lost on the way
   */
  bool areMostRepeatersNew(uint32_t now) const;

  int count(uint32_t now) const;
  int countNew(uint32_t now) const;      // of those, the ones that send maps

private:
  static const uint32_t VALID_SECS = 24*60*60;
  uint8_t _random_id[2] = {};
  uint32_t _next = 0;         // notice.  0 = not started
  struct Heard {
    uint8_t id[3], id_len;    // 0 = unused
    int16_t margin_x16;       // average
    uint16_t times;
    uint32_t at, map_at;      // 0 = never
  } _heard[16] = {};
  bool isValid(const Heard& h, uint32_t now) const { return h.id_len && now + 1 - h.at < VALID_SECS; }
};
