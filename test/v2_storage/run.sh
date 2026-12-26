#!/usr/bin/env bash
# Usage: test/v2_storage/run.sh       Needs g++.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
out="$(mktemp)"
trap 'rm -f "${out:?}"' EXIT
g++ -std=c++17 -O1 -w -fpermissive -include stdio.h -include math.h -DRP2040_PLATFORM -DENABLE_V2 -DMAX_GROUP_CHANNELS=2 \
  -I"$here" -I"$root/test/v2_network/host" -I"$root/src" \
  "$here/test.cpp" "$root"/examples/companion_radio/DataStore.cpp "$root"/src/helpers/{ConfigSerializer,DynamicConfigSerializer}.cpp \
  "$root"/src/Utils.cpp -o "$out"
"$out"
