// MeshCore version 2: keys, sealing and receipts.
// Specification: https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/v2-spec.md
// Review notes:  https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/crypto-review.md
//
// DRAFT.  Not reviewed by anybody but its author.  For study, not for protecting real messages.
//
// AES, CTR mode, SHA-256, HKDF, field arithmetic, constant-time comparison and wiping come from the Crypto library that MeshCore already links.  Only
// CMAC (RFC 4493) and S2V (RFC 5297) are written out here, because that library has neither.  V2SelfTest.h checks all of them against
// published vectors, on the device.  Allocates nothing on the heap.
//
// Sending:    messageKeys() once per contact and direction, then seal(), then a native frame or wrapCarrier().
// Receiving:  unwrapCarrier() if it came inside version 1, then open(), then ReplayWindow in V2Replay.h, then receipt().
#pragma once
#include "V2Carrier.h"
#include <AES.h>
#include <CTR.h>
#include <Crypto.h>
#include <GF128.h>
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

// Low half of the first plaintext byte: what follows it
enum Content : uint8_t { TEXT = 0, TIMED_TEXT = 1, REQUEST = 2, RESPONSE = 3, ROUTES = 4, SIGNED_TEXT = 5 };

// The first plaintext byte. 'back' is 0 for a first attempt; for a repeat, how many counters ago the first attempt was made.
//
// Every attempt needs a new counter. Repeaters recognise a packet by its tag, so one sealed again under the same counter would
// be byte for byte the same, and every repeater that saw the first would drop it.
inline uint8_t firstByte(Content content, uint8_t back = 0) { return back << 4 | content; }
inline Content contentOf(uint8_t first_byte) { return (Content)(first_byte & 0x0F); }
inline uint8_t attemptsBack(uint8_t first_byte) { return first_byte >> 4; }

struct Keys {
  uint8_t mac[16];      // integrity tag
  uint8_t enc[16];      // encryption
  uint8_t third[16];    // receipts between two people, or the channel hint in a group
  ~Keys() { clean(this, sizeof(*this)); }
};

namespace detail {

// The doubling that CMAC and S2V need.  It is the one of EAX, which is built on CMAC too.
inline void doubleBlock(uint8_t b[16]) {
  uint32_t words[4];
  memcpy(words, b, 16);
  GF128::dblEAX(words);
  memcpy(b, words, 16);
}

inline void xorInto(uint8_t* dest, const uint8_t* src, size_t len) { while (len--) *dest++ ^= *src++; }

// AES-CMAC (RFC 4493) of 'data', with 'tail_mask' XORed into its last 16 bytes when given (len must then be 16 or more).
// S2V needs that XOR, and doing it here saves a second copy of the message.
inline void cmac(AES128& aes, uint8_t out[16], const uint8_t* data, size_t len, const uint8_t* tail_mask = NULL) {
  uint8_t subkey[16] = {0}, last[16] = {0};
  aes.encryptBlock(subkey, subkey);
  doubleBlock(subkey);

  size_t blocks = len == 0 ? 1 : (len + 15) / 16;
  memset(out, 0, 16);
  for (size_t b = 0; b < blocks; b++) {
    size_t at = 16 * b, n = len - at < 16 ? len - at : 16;
    memset(last, 0, 16);
    memcpy(last, data + at, n);
    if (tail_mask) {
      for (size_t i = 0; i < n; i++) if (at + i >= len - 16) last[i] ^= tail_mask[at + i - (len - 16)];
    }
    if (b == blocks - 1) {
      if (n < 16) { last[n] ^= 0x80; doubleBlock(subkey); }
      xorInto(last, subkey, 16);
    }
    xorInto(out, last, 16);
    aes.encryptBlock(out, out);
  }
  clean(subkey, sizeof(subkey));
  clean(last, sizeof(last));
}

// S2V of RFC 5297, for one associated string and the plaintext
inline void s2v(const uint8_t key[16], uint8_t out[16], const uint8_t* assoc, size_t assoc_len, const uint8_t* text, size_t len) {
  AES128 aes;
  aes.setKey(key, 16);
  uint8_t d[16], zero[16] = {0}, a[16];
  cmac(aes, d, zero, 16);
  doubleBlock(d);
  cmac(aes, a, assoc, assoc_len);
  xorInto(d, a, 16);
  if (len >= 16) {
    cmac(aes, out, text, len, d);
  } else {
    doubleBlock(d);
    xorInto(d, text, len);
    d[len] ^= 0x80;
    cmac(aes, out, d, 16);
  }
  clean(d, sizeof(d));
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

inline void tagFor(const Keys& keys, uint8_t kind, const uint8_t* head, const uint8_t* text, size_t len, uint8_t tag[16]) {
  uint8_t assoc[1 + HEAD_SIZE] = {(uint8_t)(VERSION_BITS | kind << 2)};
  memcpy(&assoc[1], head, HEAD_SIZE);
  s2v(keys.mac, tag, assoc, sizeof(assoc), text, len);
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
  uint8_t tag[16];
  detail::tagFor(keys, kind, dest, text, len, tag);
  detail::ctr(keys.enc, tag, dest, &dest[HEAD_SIZE], text, len);
  memcpy(&dest[HEAD_SIZE + len], tag, TAG_SIZE);
  return len + OVERHEAD;
}

// Returns the length of the text, or 0 if the frame was forged, damaged or meant for other keys. 'text' needs room for MAX_TEXT
// bytes. SIV has to decrypt before it can check, so nothing may look at 'text' unless this returns more than 0.
inline int open(const Keys& keys, Kind kind, const uint8_t* sealed, size_t sealed_len, uint32_t& counter, uint8_t* text) {
  if (sealed_len <= (size_t)OVERHEAD || sealed_len > (size_t)(OVERHEAD + MAX_TEXT)) return 0;
  size_t len = sealed_len - OVERHEAD;
  const uint8_t* sent_tag = &sealed[HEAD_SIZE + len];
  uint8_t tag[16];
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
  AES128 aes;
  aes.setKey(keys.third, 16);
  uint8_t mac[16];
  for (int i = 0; i < 4; i++) dest[i] = counter >> 8*i;
  detail::cmac(aes, mac, dest, 4);
  memcpy(&dest[4], mac, 4);
}

}  // namespace mcv2
