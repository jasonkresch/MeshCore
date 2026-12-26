#pragma once

#include <MeshCore.h>
#include "V2Frame.h"
#include "V2Replay.h"

#define V2_CONFIRMS_NOTHING   0xFFFFFFFF    // in a route return that does not answer a message.  Never used as a counter
#define V2_REPLY_DELAY        200           // millis

#define V2_FLAG_USED   0x01   // has sent us a valid version 2 packet

/**
 * \brief  What we remember about version 2 for one contact.  Part of ContactInfo, so that it moves and goes with the contact.
 */
struct V2State {
  uint32_t send_next = 0;     // next counter to use
  uint32_t send_limit = 0;    // counters from here on need another save first.  Both 0 = nothing sent yet
  mcv2::ReplayWindow window;  // counters received
  uint16_t caps = 0;          // ADV_CAP_* bits from the contact's latest signed advert
  uint8_t flags = 0;          // V2_FLAG_*

  bool isUsed() const { return flags & V2_FLAG_USED; }
  bool isWorthSaving() const { return caps || flags || send_limit || window.highest(); }
};

/**
 * \brief  V2State as kept in flash.  Only what must survive a restart.
 */
struct V2SavedState {
  uint8_t pub_key[PUB_KEY_SIZE];
  uint32_t send_limit;
  uint32_t recv_highest;
  uint16_t caps;
  uint8_t flags;

  void from(const uint8_t* key, const V2State& s) {
    memcpy(pub_key, key, PUB_KEY_SIZE);
    send_limit = s.send_limit;
    recv_highest = s.window.highest();
    caps = s.caps;
    flags = s.flags;
  }
  void to(V2State& s) const {
    s.send_next = s.send_limit = send_limit;    // skips counters that may have been used before the restart
    s.window = mcv2::ReplayWindow(recv_highest);
    s.caps = caps;
    s.flags = flags;
  }
};

struct V2Stats {
  uint32_t sent, confirmed, received;
  uint32_t repeats;       // further attempts at a message that we already had
  uint32_t refused_v1;    // version 1 messages in the name of a contact that uses version 2
};
