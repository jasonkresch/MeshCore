#pragma once

#include <Mesh.h>

#define CTL_TYPE_NEIGHBOUR_MAP   0xA0     // sub-type of control packets, which nodes that do not know it ignore

/**
 * \brief  What a repeater knows about the repeaters around it: how well it hears them, how well they hear it, and whom they can reach.
 *
 *  Links are often lopsided. A repeater on a tower with a strong transmitter is heard far away, but may not hear the answer.  So each
 *  repeater tells those in range, about twice an hour, how well it hears its neighbours and what they have reported back.  Such a map
 *  is never relayed.  The maps serve three purposes:
 *    - when a repeater on a packet's route stays silent, they show whether another one can take its place
 *    - when a flood arrives, they show whose relay would reach the most others, so that it can go first
 *    - when others have relayed a flood already, they show whether everybody around has probably heard it
 *
 *  Repeaters with older firmware send no map.  They are listed too, because they must not be forgotten when a relay is left out.
 *
 *  Margins are in dB above the weakest signal that the radio can decode.
 *  See https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/stage-1.md#neighbour-map
 */
class NeighbourMaps {
public:
#ifdef MAX_NEIGHBOUR_MAPS
  static const int MAX_ENTRIES = MAX_NEIGHBOUR_MAPS;
#else
  static const int MAX_ENTRIES = 40;
#endif
  static const int MAX_LINKS = 24;               // so that a map with its signature fits in a packet
  static const int LINK_SIZE = 4, HEAD_SIZE = 8;
  static const int MAX_SIZE = HEAD_SIZE + MAX_LINKS*LINK_SIZE + SIGNATURE_SIZE;
  static const int NOT_REPORTED = -128;
  static const int MIN_MARGIN = 3;               // below this, a link fails too often to be worth a detour
  static const int ONE_WAY_ALLOWANCE = 3;        // for links of which we know only the opposite direction
  static const uint32_t MAX_AGE_SECS = 100*60;   // a map comes about twice an hour, so this forgives two lost ones
  static const uint32_t GONE_SECS = 5*60*60;     // one that sent maps and has been silent for this long is not there any more
  static const uint32_t GONE_OLD_SECS = 3*24*60*60;    // an older repeater may send nothing but an advert every 47 hours
  static const int ODD_SIGNAL = 10;              // a signal that differs by more than this from what is usual may be from somebody else
  static const int MAX_TURN = 8;
  static const int TURNS_FROM = 80;              // percent: with fewer new repeaters around, waiting in turn costs time and saves nothing
  static const int MAX_OLD_MISSED = 15;          // percent: a relay is left out if an older neighbour has missed the packet with at most this chance
  static const int TRUST_IN_1_BYTE = 60;         // percent: that an ID of 1 byte in a path belongs to the neighbour that it fits

  // Times ('now') are in seconds since start.

  /**
   * \brief  A repeater was heard directly, and proved who it is by a signature.
   */
  void heard(const uint8_t* pub_key, float snr, uint8_t sf, uint32_t now);

  /**
   * \brief  A relayed flood arrived, from the last repeater in its path.  This is one more reading of its signal, or the first
   *         sign of a repeater that we do not know yet.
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
   * \param  mayUse  if given, decides which repeaters are candidates.  'arg' is passed on to it
   * \returns  false if there is none
   */
  bool findDetour(const mesh::Identity& self, mesh::Packet* packet, uint32_t now,
                  bool (*mayUse)(const uint8_t* pub_key, const void* arg) = NULL, const void* arg = NULL);

  /**
   * \brief  Note who has sent a copy of a flood that waits to be relayed by us: everybody in the path of that copy.  Call this before
   *         our own ID is added to the path.
   * \param  relay  what waits to be relayed.  The first time, this is the same as 'copy'
   */
  void noteSenders(mesh::Packet* relay, const mesh::Packet* copy, uint8_t sf) const;

  /**
   * \returns  true if every repeater that hears us has probably received the packet from one of those who have sent it.  In doubt, false.
   */
  bool isEverybodyCovered(const mesh::Packet* relay, uint32_t now) const;

  /**
   * \returns  true if most repeaters around us send maps, so that it pays to relay floods in turn.  Older ones do not wait for others.
   */
  bool isTakingTurns(uint32_t now) const;

  /**
   * \brief  How many of our neighbours should relay this before us, because theirs would reach more repeaters that lack it?
   * \returns  the time to leave to them, in halves of the packet's airtime: 0..2*MAX_TURN, or -1 if we cannot tell: too few send maps, or it is not clear which neighbour sent the first copy
   */
  int getTurn(const mesh::Identity& self, const mesh::Packet* relay, uint32_t now) const;

  /**
   * \returns  number of repeaters around us, and how many of those send maps
   */
  int count(uint32_t now, int& with_map) const;

  /**
   * \brief  Forget all maps, but not who is there.  For when this node stops sending its own.
   */
  void forgetMaps() { for (int i = 0; i < _num; i++) _entries[i].map_at = 0; }

  /**
   * \brief  One line of text for each neighbour, for the CLI: ID, margin in, margin out, number of links in its map
   */
  void format(char* dest, int max_len, uint32_t now) const;

private:
  struct Link { uint8_t id[2]; int8_t in, out; };       // of a map: how its sender hears 'id', and how 'id' hears its sender
  struct Entry {
    uint8_t pub_key[PUB_KEY_SIZE];    // only the first 'key_len' bytes are known
    uint8_t key_len;                  // less than PUB_KEY_SIZE if this one is only known from the paths of floods
    uint32_t heard_at;
    uint32_t map_at, map_timestamp;   // by our clock, and by THEIRS.  map_at 0 = none
    int16_t in_x16;                   // average
    int8_t out;
    uint8_t num_links;
    Link links[MAX_LINKS];
  } _entries[MAX_ENTRIES] = {};
  int _num = 0;
  struct Copy { uint8_t hash[2], id, way; } _copies[8] = {};     // of floods with IDs of 1 byte, by the last repeater
  uint8_t _next_copy = 0;
  uint32_t _dropped_at = 0;           // when a repeater that is still around had to make room for another one.  0 = never

  Entry* findRoom(uint32_t now);
  int findLastHop(const mesh::Packet* packet) const;
  bool isFromNamesake(const mesh::Packet* packet);
  static bool isReached(const Entry& from, const uint8_t* id);
  static bool hearsUs(const Entry& e, bool has_map);
  bool isThere(const Entry& e, uint32_t now) const { return now - e.heard_at < (e.map_timestamp ? GONE_SECS : GONE_OLD_SECS); }
  static void read(Entry& e, float snr, uint8_t sf, uint32_t now);
  static int marginThrough(const Entry& via, const mesh::Identity& self, const uint8_t* next, int id_len);
  bool isCurrent(const Entry& e, uint32_t now) const { return e.map_at != 0 && now - e.map_at < MAX_AGE_SECS; }
};
