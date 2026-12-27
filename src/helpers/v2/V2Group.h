// Group channels in version 2.
// Specification: https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/v2-spec.md#10-groups
//
// The name of a channel says what it is, because it travels with the key when a channel is shared as a link or QR code.  So this works
// with apps that know nothing of version 2.
#pragma once
#include "V2Frame.h"
#include <Identity.h>

namespace mcv2 {

enum ChannelType { CHANNEL_V1, CHANNEL_SECURE, CHANNEL_SIGNED };

inline ChannelType channelType(const char* name) {
  if ((name[0] | 0x20) != 'v' || name[1] != '2') return CHANNEL_V1;
  if (name[2] == ':') return CHANNEL_SECURE;
  return (name[2] | 0x20) == 's' && name[3] == ':' ? CHANNEL_SIGNED : CHANNEL_V1;
}

const Content GROUP_DATA = (Content)7;      // data type (2), data

__attribute__((noinline)) inline void groupHint(uint8_t dest[2], const uint8_t secret[16]) {
  Keys keys;
  groupKeys(keys, secret);
  memcpy(dest, keys.third, 2);
}

// Everybody in a channel has its key, so the key does not prove who has written something.  A signature does.  It covers
// "MeshCore v2 signed" | associated data | text.
//
// A signed text is: first byte, signature (64), text.  To save stack, what comes before the text in the signed part is written into the
// place of the signature.
class GroupSignature {
  static const int HEAD = 18 + 1 + HEAD_SIZE, TEXT_AT = 1 + SIGNATURE_SIZE;
  uint8_t signature_[SIGNATURE_SIZE];

  static void writeHead(uint8_t* plain, const uint8_t hint[2], const uint8_t from[2], uint32_t counter) {
    uint8_t* h = &plain[TEXT_AT - HEAD];
    memcpy(h, "MeshCore v2 signed", 18);
    h[18] = VERSION_BITS | GROUP << 2;
    memcpy(&h[19], hint, 2);
    memcpy(&h[21], from, 2);
    for (int i = 0; i < 4; i++) h[23 + i] = counter >> 8*i;
  }

public:
  // Fills in the signature of 'plain', which has 'len' bytes
  static __attribute__((noinline)) void sign(const mesh::LocalIdentity& self, const uint8_t hint[2], uint32_t counter, uint8_t* plain, size_t len) {
    uint8_t signature[SIGNATURE_SIZE];
    writeHead(plain, hint, self.pub_key, counter);
    self.sign(signature, &plain[TEXT_AT - HEAD], HEAD + len - TEXT_AT);
    memcpy(&plain[1], signature, SIGNATURE_SIZE);
  }

  // Takes the signature out of 'plain'.  'fixed' begins with the hint and the author's ID.
  void take(const uint8_t* fixed, uint32_t counter, uint8_t* plain) {
    memcpy(signature_, &plain[1], SIGNATURE_SIZE);
    writeHead(plain, fixed, &fixed[2], counter);
  }
  bool isBy(const mesh::Identity& author, const uint8_t* plain, size_t len) const {
    return author.verify(signature_, &plain[TEXT_AT - HEAD], HEAD + len - TEXT_AT);
  }
};

}  // namespace mcv2
