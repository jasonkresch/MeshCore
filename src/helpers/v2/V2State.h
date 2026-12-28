#pragma once

#include <MeshCore.h>
#include "V2Frame.h"
#include "V2Renewal.h"
#include "V2Replay.h"
#include "V2Repeaters.h"

#define V2_CONFIRMS_NOTHING   0xFFFFFFFF    // in a route return that does not answer a message.  Never used as a counter
#define V2_REPLY_DELAY        200           // millis

#define V2_FLAG_USED         0x01   // has sent us a valid version 2 packet
#define V2_FLAG_NEW_AROUND   0x02   // ... and most repeaters around it pass on version 2

#ifndef MAX_V2_RENEWALS
  #define MAX_V2_RENEWALS   32    // contacts with whom keys are renewed.  With any others, the long-term keys stay in use
#endif

/**
 * \brief  What we remember about version 2 for one contact.  Part of ContactInfo, so that it moves and goes with the contact.
 */
struct V2State {
  mcv2::SendCounter sent;     // counters used
  mcv2::ReplayWindow window;  // counters received
  uint16_t caps = 0;          // ADV_CAP_* bits from the contact's latest signed advert
  uint8_t flags = 0;          // V2_FLAG_*
  mcv2::FloodChoice floods;

  bool isUsed() const { return flags & V2_FLAG_USED; }
  bool isWorthSaving() const { return caps || flags || sent.limit() || window.highest(); }
};

/**
 * \brief  V2State as kept in flash.  Only what must survive a restart.
 */
struct V2SavedState {
  uint8_t pub_key[PUB_KEY_SIZE];
  uint32_t send_limit;
  uint32_t recv_highest;
  uint16_t caps;
  uint8_t flags;              // V2_FLAG_*, and in the high half what 'floods' has learnt

  void from(const uint8_t* key, const V2State& s) {
    memcpy(pub_key, key, PUB_KEY_SIZE);
    send_limit = s.sent.limit();
    recv_highest = s.window.highest();
    caps = s.caps;
    flags = s.flags | s.floods.save() << 4;
  }
  void to(V2State& s) const {
    s.sent = mcv2::SendCounter(send_limit);     // skips counters that may have been used before the restart
    s.window = mcv2::ReplayWindow(recv_highest);
    s.caps = caps;
    s.flags = flags & 0x0F;
    s.floods.load(flags >> 4);
  }
};

/**
 * \brief  The renewed keys of one contact.  In a table of their own, as they are large and most contacts are never written to.
 *         Kept in flash as they are.
 */
struct V2Keyring {
  uint8_t contact[8];       // start of its public key
  mcv2::Renewal renewal;

  bool isFree() const { return !renewal.isInUse(); }
};

struct V2Stats {
  uint32_t sent, confirmed, received;
  uint32_t repeats;       // further attempts at a message that we already had
  uint32_t refused_v1;    // version 1 messages in the name of a contact that uses version 2
  uint32_t unreadable;    // version 2 messages that seem to be for us, but open with none of our keys
  uint32_t sent_native;   // subset of sent: not inside version 1
  uint32_t native_floods, native_floods_ok;      // subset of sent_native, and how many of those were confirmed
  uint32_t renewals, started_over, routes_broken;
};
