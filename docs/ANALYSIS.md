# Analysis of the PC client (Unity 2017.4.34f1, Mono)

Measured with `tools/analyze.sh` (this repo's `recomp`) on the files from the PC build and DXVK 2.7.1 (x64).
The numbers are the translator's own; nothing has been run yet.

## Per module

| Module | Instructions | Not translated | Note |
| --- | ---: | ---: | --- |
| UnityPlayer.dll | 4,204,779 | 26,504 | 7,447 of them are `int3` padding; the rest is AVX/AES/SHA/BMI paths and some SSE |
| mono.dll | 424,352 | 1,185 | 617 `cmpsb` and 153 `scasb`, 377 `int3`; classic **JIT** Mono, no interpreter, only `--full-aot` |
| AkSoundEngine.dll (Wwise) | 375,332 | 904 | |
| Dwarf.dll / DwarfUnityPlugin.dll | 58,450 / 20,110 | 340 / 245 | |
| EasyMovieTexture.dll | 49,569 | 203 | uses Media Foundation (`mfplat`, `mfreadwrite`) |
| snappy.dll | 47,214 | 151 | |
| DXVK d3d11.dll | 704,690 | 211 | after GCC jump tables were added |
| DXVK dxgi.dll | 481,454 | 173 | |
| ffmpeg (avcodec 32 MB, avfilter 23 MB, avformat 9 MB ...) | not translated | | too big and should become MediaCodec |

All modules together (`docs/report-m0.txt`): **6,365,932 instructions, 45.6 MB of ARM64, 1,186 jump tables, 745 imports**, 29,916 not translated (0.47%).
848 indirect jumps still have no table and 12 branches go to undecoded bytes; these end in the translator's trap at run time.

## What is not translated, and why it may not matter

- **AVX, AVX2, FMA, AES-NI, SHA, PCLMUL, BMI2, ADX**: most of the list. Libraries pick these through CPUID with an SSE fallback, so a CPUID that reports none of them should avoid them. *This is an assumption until it runs.*
- **SSE that has no fallback**: `pshufb`, `psadbw`, `rcpps`/`rsqrtps`, `pmaddubsw`, `mpsadbw`, `pcmpistri`. These need emitters.
- **x87** (`fld`, `fstp`, `fdiv`, `fptan` ...), `pushfq`/`popfq`, `cmpxchg16b`, `rep cmpsb/scasb`: need emitters.

## Imports (745)

kernel32 290, user32 136, ws2_32 52, advapi32 43, winmm 25, hid 16, oleaut32 14, opengl32 14, ole32 12, gdi32 9, imm32 8, ... see `docs/imports-m0.txt`.
Vulkan is **not** an import: DXVK loads `vulkan-1.dll` with `LoadLibrary` and `vkGetInstanceProcAddr` at run time.

## Facts that decide the design

1. Mono compiles C# to x86-64 when the game runs. A static translator cannot see that code (see ROADMAP, milestone 4).
2. Unity 2017.4 has no Mono for Android ARM64 (that came in 2018.2), so rebuilding the game as a normal Unity Android app is not possible with this version.
3. UnityPlayer contains the `-force-vulkan` and `-force-glcore` switches, but they only work when the game's shaders include that API. Winlator shows D3D11 works, so the plan is **D3D11 -> DXVK -> Vulkan**.
