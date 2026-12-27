#!/usr/bin/env bash
# Usage: test/v2_crypto/run.sh [folder of the Crypto library]
# Without the folder it uses the small stand-ins in ../v2_network/host.  With it, the very code that goes into the firmware:
#   pio pkg install -e RAK_4631_repeater && test/v2_crypto/run.sh .pio/libdeps/RAK_4631_repeater/Crypto
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
out="$(mktemp)"
trap 'rm -f "${out:?}"' EXIT
include=(-I"$here/../v2_network/host") sources=() link=()
if [[ $# -gt 0 ]]; then
  lib="$(dirname "$(find "$1" -name AES128.cpp | head -1)")"
  include=(-I"$lib") sources=("$lib"/{AES128,AESCommon,BlockCipher,CTR,Cipher,Crypto,GF128,HKDF,Hash,SHA256,Curve25519,BigNumberUtil}.cpp)
  # its random number generator needs hardware.  Only functions that we do not call use it
  link=(-Wl,--unresolved-symbols=ignore-all)
  echo "with the Crypto library"
else
  echo "with the stand-ins"
fi
g++ -std=c++17 -O2 -w "${include[@]}" -I"$root/src" "$here/test.cpp" "${sources[@]}" "${link[@]}" -o "$out"
"$out" "$here/wycheproof.txt" "$here/meshcore_v2.txt"
