#!/usr/bin/env bash
# Usage: build.sh <source tree> <output.so> [extra compiler flags]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
tree="$1"; out="$2"; shift 2
v2=()
if [[ -f "$tree/src/helpers/BaseChatMeshV2.cpp" ]]; then v2=("$tree"/src/helpers/{BaseChatMeshV2,Dependents,NeighbourMaps}.cpp); fi
objects="$(mktemp -d)"
trap 'rm -rf "${objects:?}"' EXIT
(cd "$objects" && gcc -O1 -g -w -fPIC -fvisibility=hidden -c "$tree"/lib/ed25519/*.c)
g++ -std=c++17 -O1 -g -w -fpermissive -fPIC -shared -fvisibility=hidden -Wl,-Bsymbolic -include stdio.h -include math.h \
  -DMAX_CONTACTS=20 -DMAX_GROUP_CHANNELS=2 "$@" \
  -I"$here/host" -I"$tree/src" -I"$tree/lib/ed25519" \
  "$here/node.cpp" "$tree"/src/{Mesh,Dispatcher,Packet,Utils,Identity}.cpp "${v2[@]}" \
  "$tree"/src/helpers/{BaseChatMesh,StaticPoolPacketManager,AdvertDataHelpers,TxtDataHelpers}.cpp "$objects"/*.o -o "$out"
