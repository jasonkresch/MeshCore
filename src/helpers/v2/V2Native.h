// Version 2 packets as such, not carried inside version 1: what a repeater has to know about them.  No cryptography.
// Specification: https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/v2-spec.md#2-packet-layout
//
//   | hop field | fixed part |          after the header, region codes and path, which are as in version 1
//
// The fixed part never changes on the way, and its last 8 bytes identify the packet.  The hop field does change:
//   flood          route cost: the expected number of transmissions so far, in eighths
//   local flood    route cost, relays still allowed
//   along a route  number of hops passed (bits 0-5, bit 7: somebody has changed the route), and their IDs
#pragma once
#include "V2Carrier.h"

namespace mcv2 {

const int ID_SIZE = 2;                        // of repeaters in paths
const uint8_t PATH_SIZE_BITS = 1 << 6;        // the path length byte says so in bits 6-7
const uint8_t ROUTE_CHANGED = 0x80;
const int MAX_HOPS = 32;                      // 64 bytes of path
const int LOCAL_RELAYS = 2;                   // how far a local flood goes, on top of the repeater that starts it
const int TAG_AT_END = 8;
const int HOP_RECEIPT_SIZE = 5, BROKEN_SIZE = 8;
const uint8_t LOWEST_COST = 8;

struct Native {
  Kind kind;
  bool flood;
  const uint8_t* hops;        // the hop field
  size_t hops_len;
  const uint8_t* fixed;
  size_t fixed_len;

  bool parse(uint8_t type, bool is_flood, const uint8_t* payload, size_t len) {
    kind = (Kind)type;
    flood = is_flood;
    hops = payload;
    if (len < 1) return false;
    hops_len = !flood ? 1 + ID_SIZE * passed() : kind == LOCAL ? 2 : 1;
    if (passed() > MAX_HOPS || len <= hops_len) return false;
    fixed = payload + hops_len;
    fixed_len = len - hops_len;
    switch (kind) {
      case MESSAGE: case GROUP: case ROUTE: return fixed_len > 16;
      case LOCAL: return flood && fixed_len > 16;
      case RECEIPT: return fixed_len == 8;
      case BROKEN: return !flood && fixed_len == BROKEN_SIZE;
      case HOP_RECEIPT: return !flood && fixed_len == HOP_RECEIPT_SIZE;
      default: return fixed_len >= TAG_AT_END;       // something newer.  Pass it on, so that not every repeater has to be updated for it
    }
  }
  uint8_t cost() const { return hops[0]; }                          // flood
  int passed() const { return flood ? 0 : hops[0] & 0x3F; }         // along a route
  bool isRouteChanged() const { return !flood && (hops[0] & ROUTE_CHANGED); }
  const uint8_t* passedIds() const { return &hops[1]; }
  const uint8_t* tag() const { return &fixed[fixed_len - TAG_AT_END]; }
};

// Expected number of transmissions to get a packet across a link, in eighths.  'margin' is in dB above the weakest signal that can be
// decoded.  Fading of 3.9 dB, and one in ten is lost in collisions.
inline uint8_t linkCost(int margin) {
  static const uint8_t cost[] = {160, 160, 143, 89, 58, 40, 29, 22, 18, 15, 13, 11, 10, 10, 9, 9, 9};      // -8..8 dB
  return cost[margin < -8 ? 0 : margin > 8 ? 16 : margin + 8];
}
inline uint8_t addCost(uint8_t a, uint8_t b) { return a > 255 - b ? 255 : a + b; }

}  // namespace mcv2
