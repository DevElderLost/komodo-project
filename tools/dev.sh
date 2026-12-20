#!/bin/bash
# Development loop on a PC: translate on this machine (fast), build the runtime for aarch64, run the game under qemu-user.
# Needs: qemu-user, g++-aarch64-linux-gnu, cmake, ninja.   usage: tools/dev.sh <game folder> <dxvk x64 folder> [komodo_host options]
set -e
cd "$(dirname "$0")/.."
G=${1:?game folder}; D=${2:?dxvk x64 folder}; shift 2
find_one() { find "$G" -iname "$1" | head -1; }
M=()
for n in DurangoV2.exe UnityPlayer.dll mono.dll AkSoundEngine.dll Dwarf.dll DwarfUnityPlugin.dll EasyMovieTexture.dll snappy.dll; do f=$(find_one $n); [ -n "$f" ] && M+=("$f"); done
M+=("$D/d3d11.dll" "$D/dxgi.dll")
cmake -S recomp -B build/dev-x86 -G Ninja -DCMAKE_BUILD_TYPE=Release -DRC_BUILD_ID=dev >/dev/null
cmake --build build/dev-x86 --target recomp >/dev/null
./build/dev-x86/recomp --dynamic=runtime/dynamic_imports.txt --cache=build/dev.cache "${M[@]}" | grep -E "^cache|^instructions"
cmake -S runtime -B build/dev-arm -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
  -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ >/dev/null
cmake --build build/dev-arm
ARGS=(); for m in "${M[@]}"; do ARGS+=("--module=$m"); done
exec qemu-aarch64 build/dev-arm/komodo_host --game="$G" --dynamic=runtime/dynamic_imports.txt --cache=build/dev.cache "${ARGS[@]}" "$@"
