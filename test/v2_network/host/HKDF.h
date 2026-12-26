// Stand-in for the Crypto library's HKDF (RFC 5869), for tests on a PC
#pragma once
#include <SHA256.h>
template <typename T> class HKDF {
  uint8_t prk[32], block[32];
  uint8_t n = 0;
  size_t used = 32;
public:
  void setKey(const void* key, size_t len, const void* salt = NULL, size_t salt_len = 0) {
    uint8_t zero[32] = {0};
    if (salt_len == 0) { salt = zero; salt_len = 32; }
    T hash;
    hash.resetHMAC(salt, salt_len);
    hash.update(key, len);
    hash.finalizeHMAC(salt, salt_len, prk, 32);
    n = 0; used = 32;
  }
  void extract(void* dest, size_t len, const void* info = NULL, size_t info_len = 0) {
    uint8_t* out = (uint8_t *)dest;
    while (len--) {
      if (used == 32) {
        T hash;
        hash.resetHMAC(prk, 32);
        if (n) hash.update(block, 32);
        hash.update(info, info_len);
        n++;
        hash.update(&n, 1);
        hash.finalizeHMAC(prk, 32, block, 32);
        used = 0;
      }
      *out++ = block[used++];
    }
  }
};
