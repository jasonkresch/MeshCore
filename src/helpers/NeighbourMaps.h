#pragma once

#include <Mesh.h>

#define CTL_TYPE_NEIGHBOUR_MAP   0xA0     // sub-type of control packets, which nodes that do not know it ignore

/**
 * \brief  What a repeater knows about the repeaters around it: how well it hears them, how well they hear it, and whom they can reach.
 *
 *  Links are often lopsided. A repeater on a tower with a strong transmitter is heard far away, but may not hear the answer.  So each
 *  repeater tells those in range, about twice an hour, how well it hears its neighbours and what they have reported back.  Such a map
 *  is never relayed.  When a repeater on a packet's route stays silent, the maps show whether another one can take its place.
 *
 *  Margins are in dB above the weakest signal that the radio can decode.
 *  See https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/stage-1.md#neighbour-map
 */
class NeighbourMaps {
public:
  static const int MAX_ENTRIES = 32;
  static const int MAX_LINKS = 24;               // so that a map with its signature fits in a packet
  static const int LINK_SIZE = 4, HEAD_SIZE = 8;
  static const int MAX_SIZE = HEAD_SIZE + MAX_LINKS*LINK_SIZE + SIGNATURE_SIZE;
  static const int NOT_REPORTED = -128;
  static const int MIN_MARGIN = 3;               // below this, a link fails too often to be worth a detour
  static const int ONE_WAY_ALLOWANCE = 3;        // for links of which we know only the opposite direction
  static const uint32_t MAX_AGE_SECS = 100*60;   // a map comes about twice an hour, so this forgives two lost ones

  // Times ('now') are in seconds since start.

  /**
   * \brief  A repeater was heard directly, and proved who it is by a signature.
   */
  void heard(const uint8_t* pub_key, float snr, uint8_t sf, uint32_t now);

  /**
   * \brief  A relayed flood arrived.  If its last hop is a repeater that we know, this is one more reading of its signal.
   */
  void heardFlood(const mesh::Packet* packet, uint8_t sf, uint32_t now);

  /**
   * \brief  Write our own map, signed.
   * \param  dest  room for MAX_SIZE bytes
   * \returns  length, or 0 if there are no neighbours to tell about
   */
  int createMap(const mesh::LocalIdentity& self, uint32_t timestamp, uint32_t now, uint8_t* dest) const;

  enum Result { ACCEPTED, UNKNOWN_SENDER, REFUSED };
  /**
   * \brief  A map arrived.  It is used only if signed by a repeater that we know, and newer than its last one.
   */
  Result onMapRecv(const mesh::Identity& self, const uint8_t* data, size_t len, float snr, uint8_t sf, uint32_t now);

  /**
   * \brief  The next hop of a direct packet did not pass it on.  Put another repeater in its place, that hears us and is heard by the
   *         hop after it.  Repeaters recognise repeats by the payload, so changing the path is allowed, also for older firmware.
   * \returns  false if there is none
   */
  bool findDetour(const mesh::Identity& self, mesh::Packet* packet, uint32_t now);

  /**
   * \brief  One line of text for each neighbour, for the CLI: ID, margin in, margin out, number of links in its map
   */
  void format(char* dest, int max_len, uint32_t now) const;

private:
  struct Link { uint8_t id[2]; int8_t in, out; };       // of a map: how its sender hears 'id', and how 'id' hears its sender
  struct Entry {
    uint8_t pub_key[PUB_KEY_SIZE];
    uint32_t heard_at;
    uint32_t map_at, map_timestamp;   // by our clock, and by THEIRS.  map_at 0 = none
    int16_t in_x16;                   // average
    int8_t out;
    uint8_t num_links;
    Link links[MAX_LINKS];
  } _entries[MAX_ENTRIES] = {};
  int _num = 0;

  static void read(Entry& e, float snr, uint8_t sf, uint32_t now);
  static int marginThrough(const Entry& via, const mesh::Identity& self, const uint8_t* next, int id_len);
  bool isCurrent(const Entry& e, uint32_t now) const { return e.map_at != 0 && now - e.map_at < MAX_AGE_SECS; }
};
