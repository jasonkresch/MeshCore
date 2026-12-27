// MeshCore version 2: how it is recognised inside a version 1 packet.  No cryptography, so that repeaters need nothing else.
// Specification: https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/v2-spec.md
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace mcv2 {

enum Kind : uint8_t { MESSAGE = 0, GROUP = 1, RECEIPT = 2, ROUTE = 3, BROKEN = 4, ADVERT = 5, HOP_RECEIPT = 6, LOCAL = 7 };

const uint8_t VERSION_BITS = 1 << 6;       // header bits 6-7
const uint8_t CARRIER_MARKER = 0xF2;       // proposed; to be agreed

// Payload of a version 1 group data packet that carries a version 2 frame. Returns its length. 'fixed' may already be in place.
inline int wrapCarrier(Kind kind, const uint8_t* fixed, size_t len, uint8_t* v1_payload) {
  v1_payload[0] = CARRIER_MARKER;
  v1_payload[1] = VERSION_BITS | kind << 2;
  if (fixed != &v1_payload[2]) memcpy(&v1_payload[2], fixed, len);
  return len + 2;
}

// Returns the part after the inner header, or NULL if this is ordinary group data.
inline const uint8_t* unwrapCarrier(const uint8_t* v1_payload, size_t len, Kind& kind, size_t& fixed_len) {
  if (len < 2 + 8 || v1_payload[0] != CARRIER_MARKER || v1_payload[1] >> 6 != 1) return NULL;
  kind = (Kind)(v1_payload[1] >> 2 & 0x0F);
  fixed_len = len - 2;
  return &v1_payload[2];
}

}  // namespace mcv2
