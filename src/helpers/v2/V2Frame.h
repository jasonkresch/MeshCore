// MeshCore version 2: keys, sealing and receipts.
// Specification: https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/v2-spec.md
// Review notes:  https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/crypto-review.md
//
// DRAFT.  Not reviewed by anybody but its author.  For study, not for protecting real messages.
//
// AES, CTR mode, SHA-256, HMAC, HKDF, constant-time comparison and wiping all come from the Crypto library that MeshCore already links.
// The tag is HMAC-SHA256 cut to 8 bytes, and AES-CTR starts from it: the SIV method of Rogaway and Shrimpton, built from standard parts.
// Only the order of the inputs is ours.  V2SelfTest.h checks the parts against published vectors, on the device.  Allocates nothing on
// the heap.
//
// Sending:    messageKeys() once per contact and direction, then seal(), then a native frame or wrapCarrier().
// Receiving:  unwrapCarrier() if it came inside version 1, then open(), then ReplayWindow in V2Replay.h, then receipt().
#pragma once
#include "V2Carrier.h"
#include <AES.h>
#include <CTR.h>
#include <Crypto.h>
#include <HKDF.h>
#include <SHA256.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace mcv2 {

const int TAG_SIZE = 8;
const int HEAD_SIZE = 8;                   // to (2), from (2), counter (4)
const int OVERHEAD = HEAD_SIZE + TAG_SIZE;
const int RECEIPT_SIZE = 8;
const int MAX_TEXT = 166;                  // plaintext, including its first type byte. Fills version 1's largest payload (184 bytes)

// The first plaintext byte: what follows it, in the low half.  Of the high half, bits 5-7 are reserved.  Send 0, and ignore them.
const uint8_t NEW_AROUND = 0x10;       // most repeaters around the sender pass on version 2
enum Content : uint8_t { TEXT = 0, TIMED_TEXT = 1, REQUEST = 2, RESPONSE = 3, ROUTES = 4, SIGNED_TEXT = 5, RENEWAL = 6 };

struct Keys {
  uint8_t mac[16];      // integrity tag
  uint8_t enc[16];      // encryption
  uint8_t third[16];    // receipts between two people, or the channel hint in a group
  ~Keys() { clean(this, sizeof(*this)); }
};

namespace detail {

// HMAC-SHA256 (RFC 2104) of 'first' followed by 'second', cut to 'out_len' bytes
inline void hmac(const uint8_t key[16], const uint8_t* first, size_t first_len, const uint8_t* second, size_t second_len, uint8_t* out,
                 size_t out_len) {
  SHA256 sha;
  sha.resetHMAC(key, 16);
  sha.update(first, first_len);
  if (second_len > 0) sha.update(second, second_len);
  sha.finalizeHMAC(key, 16, out, out_len);
}

// AES-CTR.  The first block is tag, counter, sender, and a block number that starts at 0.  The tag alone nearly always differs between
// messages; counter and sender make sure of it, because 8 bytes are too few to rule out a chance match over the life of a channel.
inline void ctr(const uint8_t key[16], const uint8_t tag[TAG_SIZE], const uint8_t* head, uint8_t* out, const uint8_t* in, size_t len) {
  uint8_t start[16] = {0};
  memcpy(start, tag, TAG_SIZE);
  memcpy(&start[8], &head[4], 4);     // counter
  memcpy(&start[12], &head[2], 2);    // from
  CTR<AES128> cipher;
  cipher.setKey(key, 16);
  cipher.setIV(start, 16);
  cipher.encrypt(out, in, len);
}

// The tag: HMAC over the header byte, to, from, counter and the text.  The part before the text always has 9 bytes, so the input can
// only be split one way.
inline void tagFor(const Keys& keys, uint8_t kind, const uint8_t* head, const uint8_t* text, size_t len, uint8_t tag[TAG_SIZE]) {
  uint8_t assoc[1 + HEAD_SIZE] = {(uint8_t)(VERSION_BITS | kind << 2)};
  memcpy(&assoc[1], head, HEAD_SIZE);
  hmac(keys.mac, assoc, sizeof(assoc), text, len, tag, TAG_SIZE);
}

inline void deriveKeys(Keys& out, const uint8_t salt[32], const uint8_t* secret, size_t secret_len, const uint8_t* info, size_t info_len) {
  HKDF<SHA256> kdf;
  kdf.setKey(secret, secret_len, salt, 32);
  static_assert(sizeof(Keys) == 48, "the three keys must follow each other");
  kdf.extract(&out, sizeof(out), info, info_len);
}

}  // namespace detail

// Keys for one direction. 'shared_secret' is the X25519 result that version 1 already keeps per contact. Returns false if that is all
// zeros, which happens only when the other side's public key is one of a few invalid ones (RFC 7748, section 6.1).
inline bool messageKeys(Keys& out, const uint8_t shared_secret[32], const uint8_t sender_pub[32], const uint8_t recipient_pub[32]) {
  uint8_t any = 0;
  for (int i = 0; i < 32; i++) any |= shared_secret[i];
  if (any == 0) return false;

  bool sender_low = memcmp(sender_pub, recipient_pub, 32) < 0;
  uint8_t salt[32], info[7 + 32];
  {
    SHA256 sha;
    sha.update("MeshCore v2", 11);
    sha.update(sender_low ? sender_pub : recipient_pub, 32);
    sha.update(sender_low ? recipient_pub : sender_pub, 32);
    sha.finalize(salt, 32);
  }
  memcpy(info, "message", 7);
  memcpy(&info[7], sender_pub, 32);
  detail::deriveKeys(out, salt, shared_secret, 32, info, sizeof(info));
  return true;
}

inline void groupKeys(Keys& out, const uint8_t channel_secret[16]) {
  uint8_t salt[32];
  SHA256 sha;
  sha.update("MeshCore v2 group", 17);
  sha.finalize(salt, 32);
  detail::deriveKeys(out, salt, channel_secret, 16, (const uint8_t*)"group", 5);
}

// Writes to, from, counter, ciphertext and tag. Returns the length, or 0 if the text does not fit.
inline int seal(const Keys& keys, Kind kind, const uint8_t to[2], const uint8_t from[2], uint32_t counter, const uint8_t* text, size_t len,
                uint8_t* dest) {
  if (len == 0 || len > MAX_TEXT) return 0;
  memcpy(dest, to, 2);
  memcpy(&dest[2], from, 2);
  for (int i = 0; i < 4; i++) dest[4 + i] = counter >> 8*i;
  uint8_t tag[TAG_SIZE];
  detail::tagFor(keys, kind, dest, text, len, tag);
  detail::ctr(keys.enc, tag, dest, &dest[HEAD_SIZE], text, len);
  memcpy(&dest[HEAD_SIZE + len], tag, TAG_SIZE);
  return len + OVERHEAD;
}

// Returns the length of the text, or 0 if the frame was forged, damaged or meant for other keys. 'text' needs room for MAX_TEXT
// bytes.  The tag covers the text, so this has to decrypt before it can check: nothing may look at 'text' unless this returns more than 0.
inline int open(const Keys& keys, Kind kind, const uint8_t* sealed, size_t sealed_len, uint32_t& counter, uint8_t* text) {
  if (sealed_len <= (size_t)OVERHEAD || sealed_len > (size_t)(OVERHEAD + MAX_TEXT)) return 0;
  size_t len = sealed_len - OVERHEAD;
  const uint8_t* sent_tag = &sealed[HEAD_SIZE + len];
  uint8_t tag[TAG_SIZE];
  detail::ctr(keys.enc, sent_tag, sealed, text, &sealed[HEAD_SIZE], len);
  detail::tagFor(keys, kind, sealed, text, len, tag);
  if (!secure_compare(tag, sent_tag, TAG_SIZE)) {     // takes the same time whatever differs
    clean(text, len);
    return 0;
  }
  counter = 0;
  for (int i = 0; i < 4; i++) counter |= (uint32_t)sealed[4 + i] << 8*i;
  return len;
}

// 'keys' are those the message was sent with, so sender and recipient can both compute this. The sender keeps the counters of
// all its attempts at a message, and takes a receipt for any of them.
inline void receipt(const Keys& keys, uint32_t counter, uint8_t dest[RECEIPT_SIZE]) {
  for (int i = 0; i < 4; i++) dest[i] = counter >> 8*i;
  detail::hmac(keys.third, dest, 4, NULL, 0, &dest[4], 4);
}

}  // namespace mcv2
