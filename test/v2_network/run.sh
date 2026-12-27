#!/usr/bin/env bash
# Usage: test/v2_network/run.sh [release]     Runs this source tree together with a release, repeater-v1.19.0 unless given.
# Needs gcc, python3 and the release's tag in this clone.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
build="$(mktemp -d)"
trap 'rm -rf "${build:?}"' EXIT
mkdir "$build/old"
git -C "$root" archive "${1:-repeater-v1.19.0}" src lib/ed25519 | tar x -C "$build/old"
"$here/build.sh" "$build/old" "$build/old.so"
"$here/build.sh" "$root" "$build/new.so" -DENABLE_V2 -DV2_NATIVE -DRELAY_NEWER_VERSIONS -DADV_CAPABILITIES=0x0062 -DADAPTIVE_RETRY -DADAPTIVE_RELAY -DNEIGHBOUR_MAPS -DCHANNEL_BACKOFF
python3 "$here/network.py" "$build/new.so" "$build/old.so"
