// Stand-in for the Crypto library's CTR mode, for tests on a PC: a 128-bit big-endian counter
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
template <typename T> class CTR {
  T cipher;
  uint8_t counter[16], stream[16];
  size_t used = 16;
public:
  bool setKey(const uint8_t* key, size_t len) { cipher.setKey(key, len); return true; }
  bool setIV(const uint8_t* iv, size_t) { memcpy(counter, iv, 16); used = 16; return true; }
  void encrypt(uint8_t* out, const uint8_t* in, size_t len) {
    while (len--) {
      if (used == 16) {
        cipher.encryptBlock(stream, counter);
        for (int i = 15; i >= 0 && ++counter[i] == 0; i--) {}
        used = 0;
      }
      *out++ = *in++ ^ stream[used++];
    }
  }
};
