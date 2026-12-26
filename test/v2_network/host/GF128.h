// Stand-in for the Crypto library's field arithmetic, for tests on a PC
#pragma once
#include <stdint.h>
struct GF128 {
  static void dblEAX(uint32_t v[4]) {
    uint8_t* b = (uint8_t *)v;
    uint8_t carry = b[0] >> 7;
    for (int i = 0; i < 15; i++) b[i] = b[i] << 1 | b[i + 1] >> 7;
    b[15] = b[15] << 1 ^ carry * 0x87;
  }
};
