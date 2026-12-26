// Checks the cryptography of version 2 on the device itself, with the compiler, library and AES hardware that it will really use.
// Runs once at start.  If anything is wrong, version 2 stays off.  The vectors are published ones, except for the last.
// test/v2_crypto runs many more on a PC.
#pragma once
#include "V2Frame.h"

namespace mcv2 {

namespace detail {
// RFC 4493, section 4, examples 1 to 3
inline __attribute__((noinline)) bool testCmac() {
  static const uint8_t key[16] = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c};
  static const uint8_t msg[40] = {0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
                                  0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51,
                                  0x30, 0xc8, 0x1c, 0x46, 0xa3, 0x5c, 0xe4, 0x11};
  static const uint8_t tag[3][16] = {
    {0xbb, 0x1d, 0x69, 0x29, 0xe9, 0x59, 0x37, 0x28, 0x7f, 0xa3, 0x7d, 0x12, 0x9b, 0x75, 0x67, 0x46},
    {0x07, 0x0a, 0x16, 0xb4, 0x6b, 0x4d, 0x41, 0x44, 0xf7, 0x9b, 0xdd, 0x9d, 0xd0, 0x4a, 0x28, 0x7c},
    {0xdf, 0xa6, 0x67, 0x47, 0xde, 0x9a, 0xe6, 0x30, 0x30, 0xca, 0x32, 0x61, 0x14, 0x97, 0xc8, 0x27}};
  static const uint8_t len[3] = {0, 16, 40};
  AES128 aes;
  aes.setKey(key, 16);
  for (int i = 0; i < 3; i++) {
    uint8_t out[16];
    cmac(aes, out, msg, len[i]);
    if (memcmp(out, tag[i], 16) != 0) return false;
  }
  return true;
}

// RFC 5297, appendix A.1: S2V gives the first 16 bytes of the output.  The rest is AES-CTR, starting from them with 2 bits cleared.
inline __attribute__((noinline)) bool testSiv() {
  uint8_t mac[16], enc[16], assoc[24], out[16], text[14];
  static const uint8_t plain[14] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee};
  static const uint8_t expected[30] = {0x85, 0x63, 0x2d, 0x07, 0xc6, 0xe8, 0xf3, 0x7f, 0x95, 0x0a, 0xcd, 0x32, 0x0a, 0x2e, 0xcc, 0x93,
                                       0x40, 0xc0, 0x2b, 0x96, 0x90, 0xc4, 0xdc, 0x04, 0xda, 0xef, 0x7f, 0x6a, 0xfe, 0x5c};
  for (int i = 0; i < 16; i++) { mac[i] = 0xff - i; enc[i] = 0xf0 + i; }
  for (int i = 0; i < 24; i++) assoc[i] = 0x10 + i;
  s2v(mac, out, assoc, sizeof(assoc), plain, sizeof(plain));
  if (memcmp(out, expected, 16) != 0) return false;
  out[8] &= 0x7f;
  out[12] &= 0x7f;
  CTR<AES128> cipher;
  cipher.setKey(enc, 16);
  cipher.setIV(out, 16);
  cipher.encrypt(text, plain, sizeof(plain));
  return memcmp(text, &expected[16], sizeof(text)) == 0;
}

// RFC 5869, appendix A.1
inline __attribute__((noinline)) bool testHkdf() {
  uint8_t secret[22], salt[13], info[10], out[42];
  static const uint8_t expected[42] = {0x3c, 0xb2, 0x5f, 0x25, 0xfa, 0xac, 0xd5, 0x7a, 0x90, 0x43, 0x4f, 0x64, 0xd0, 0x36,
                                       0x2f, 0x2a, 0x2d, 0x2d, 0x0a, 0x90, 0xcf, 0x1a, 0x5a, 0x4c, 0x5d, 0xb0, 0x2d, 0x56,
                                       0xec, 0xc4, 0xc5, 0xbf, 0x34, 0x00, 0x72, 0x08, 0xd5, 0xb8, 0x87, 0x18, 0x58, 0x65};
  memset(secret, 0x0b, sizeof(secret));
  for (int i = 0; i < 13; i++) salt[i] = i;
  for (int i = 0; i < 10; i++) info[i] = 0xf0 + i;
  HKDF<SHA256> kdf;
  kdf.setKey(secret, sizeof(secret), salt, sizeof(salt));
  kdf.extract(out, sizeof(out), info, sizeof(info));
  return memcmp(out, expected, sizeof(out)) == 0;
}

// Everything together, against the Python version in the proposal: secret 00..1f, sender 20..3f, recipient 40..5f, counter 7, "hello"
inline __attribute__((noinline)) bool testSealed() {
  static const uint8_t expected[OVERHEAD + 6] = {0x40, 0x41, 0x20, 0x21, 0x07, 0x00, 0x00, 0x00, 0x5a, 0x8a, 0x85, 0x10, 0x82, 0x79,
                                                 0xfa, 0x0f, 0xf9, 0x7d, 0x6b, 0x46, 0xcb, 0x87};
  uint8_t secret[32], a[32], b[32], sealed[OVERHEAD + 6], text[6];
  uint32_t counter;
  for (int i = 0; i < 32; i++) { secret[i] = i; a[i] = 0x20 + i; b[i] = 0x40 + i; }
  Keys keys;
  if (!messageKeys(keys, secret, a, b)) return false;
  int len = seal(keys, MESSAGE, b, a, 7, (const uint8_t*)"\0hello", 6, sealed);
  if (len != sizeof(sealed) || memcmp(sealed, expected, len) != 0) return false;
  if (open(keys, MESSAGE, sealed, len, counter, text) != 6 || counter != 7 || memcmp(text, "\0hello", 6) != 0) return false;
  sealed[len - 1] ^= 1;
  if (open(keys, MESSAGE, sealed, len, counter, text) != 0) return false;     // a forgery has to be refused
  memset(secret, 0, sizeof(secret));
  return !messageKeys(keys, secret, a, b);
}
}  // namespace detail

inline bool selfTest() { return detail::testCmac() && detail::testSiv() && detail::testHkdf() && detail::testSealed(); }

}  // namespace mcv2
