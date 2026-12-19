#!/bin/bash
# Run the translator on the PC game's x64 modules and list what is missing. Works in Codespaces (Linux).
# usage: tools/analyze.sh <game folder> [dxvk x64 folder]
set -e
cd "$(dirname "$0")/.."
G=${1:?game folder (contains DurangoV2.exe)}; D=${2:-}
pip install -q cmake ninja 2>/dev/null || true
cmake -S recomp -B build/host -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build/host --target recomp >/dev/null
find_one() { find "$G" -iname "$1" | head -1; }
M=()
for n in DurangoV2.exe UnityPlayer.dll mono.dll AkSoundEngine.dll Dwarf.dll DwarfUnityPlugin.dll EasyMovieTexture.dll snappy.dll; do f=$(find_one $n); [ -n "$f" ] && M+=("$f"); done
[ -n "$D" ] && M+=("$D/d3d11.dll" "$D/dxgi.dll")
mkdir -p out
./build/host/recomp --imports=out/imports.txt "${M[@]}" | tee out/report.txt
echo; echo "report: out/report.txt   import list: out/imports.txt"
