#!/bin/sh
# Record a PGO profile for the macOS arm64 build from a deterministic offline render.
#   tools/pgo/generate.sh /path/to/motopod_2.54.mpf [seconds=30]
# Writes tools/pgo/macos-arm64.profdata. Rebuild with
#   cmake --preset macos -DTHEKBEAN_PGO_PROFILE=$PWD/tools/pgo/macos-arm64.profdata
# Regenerate after changing the engine or emulator sources.
set -eu
firmware=${1:?usage: generate.sh firmware.mpf [seconds]}
seconds=${2:-30}
root=$(cd "$(dirname "$0")/../.." && pwd)
build="$root/build/pgo-gen"
raw=$(mktemp -d)
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 -DBUILD_TESTING=OFF -DTHEKBEAN_PGO_GENERATE=ON
cmake --build "$build" --target kbean_render --parallel
LLVM_PROFILE_FILE="$raw/k-%p.profraw" "$build/plugin/kbean_render" "$firmware" "$seconds" 1
"$(xcrun -f llvm-profdata)" merge -o "$root/tools/pgo/macos-arm64.profdata" "$raw"/*.profraw
rm -rf "$raw"
echo "Wrote $root/tools/pgo/macos-arm64.profdata"
