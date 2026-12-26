// Stand-in for the Crypto library's helpers, for tests on a PC
#pragma once
#include <stddef.h>
#include <stdint.h>
inline void clean(void* p, size_t len) { volatile uint8_t* b = (volatile uint8_t *)p; while (len--) *b++ = 0; }
inline bool secure_compare(const void* a, const void* b, size_t len) {
  const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
  uint8_t diff = 0;
  while (len--) diff |= *x++ ^ *y++;
  return diff == 0;
}
