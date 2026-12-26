// Stand-in for the Crypto library's class, for tests on a PC
#pragma once
#include <ed_25519.h>
struct Ed25519 {
  static bool verify(const uint8_t* sig, const uint8_t* pub, const void* msg, size_t len) {
    return ed25519_verify(sig, (const uint8_t *)msg, len, pub);
  }
};
