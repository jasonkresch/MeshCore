#!/usr/bin/env bash
# Usage: test/v2_network/run.sh [release]     Runs this source tree together with a release, repeater-v1.19.0 unless given.
# Needs gcc, python3 and the tags of that release and of repeater-v1.13.0 in this clone.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
build="$(mktemp -d)"
trap 'rm -rf "${build:?}"' EXIT
mkdir "$build/old" "$build/oldest"
git -C "$root" archive "${1:-repeater-v1.19.0}" src lib/ed25519 | tar x -C "$build/old"
git -C "$root" archive repeater-v1.13.0 src lib/ed25519 | tar x -C "$build/oldest"
"$here/build.sh" "$build/old" "$build/old.so"
"$here/build.sh" "$build/oldest" "$build/oldest.so" -DBEFORE_1_14
"$here/build.sh" "$root" "$build/new.so" -DENABLE_V2 -DV2_NATIVE -DRELAY_NEWER_VERSIONS -DADV_CAPABILITIES=0x0062 -DADAPTIVE_RETRY -DADAPTIVE_RELAY -DNEIGHBOUR_MAPS -DCHANNEL_SENSING -DPRIVATE_FIRST -DFLOOD_RESEND -DAUTO_FLOOD_LIMIT
python3 "$here/network.py" "$build/new.so" "$build/old.so" "$build/oldest.so"
