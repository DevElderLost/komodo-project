# First run on a phone (milestone 0 app)

Device: 4 GB RAM, Snapdragon 6s Gen 1, Adreno 610. DXVK in the folder: 1.10.3 x64 (`d3d11.dll` 3124 KB, `dxgi.dll` 2064 KB).
`mono.dll` was found in `DurangoV2_Data/Mono/EmbedRuntime/`.

| | |
| --- | --- |
| load / translate | 0.3 s / 11.4 s |
| memory | 112 MB before, **750 MB peak**, 750 MB after (not given back) |
| instructions | 6,056,969 -> 41 MB ARM64 |
| jump tables | 906 (24,832 targets), 23 flag conflicts |
| not translated | 29,957 (0.49%) |
| imports | 732 (kernel32 290, user32 133, msvcrt 75, ws2_32 52, advapi32 43, winmm 25, hid 16, oleaut32 14, opengl32 14, ole32 12, gdi32 9, imm32 8, mfplat 7, setupapi 6, shell32 6, version 6, psapi 5, shlwapi 3, dnsapi 2, mfreadwrite 2, iphlpapi 1, mswsock 1, vulkan-1 1, winhttp 1) |

Top missing: int3 8,482 (padding), vpxor 2,592, vpaddd 1,630, vpsrld 1,190, rorx 1,088, vpslld 919, vmovdqu 913,
indirect jump without table 905, vmovdqa 622, cmpsb 617, vpor 576, aesenc 495, vpand 444, rsqrtps 380, vmovups 372, psadbw 369,
rcpps 333, pshufb 252, adcx 260, mulx 240, adox 203 ...

## What it means
- The translator behaves the same on the phone as on the PC (same instruction mix, 11 s).
- 750 MB at peak is more than the estimate (500-700 MB) and it is not released. M1 must keep the translation result in a cache file
  (translate once, map it on later starts), free the temporary tables, and shrink the run-time address table (now 4 bytes per image byte).
- DXVK 1.10.3 imports `vulkan-1.dll` statically (1 import: `vkGetInstanceProcAddr`); DXVK 2.x loads it with LoadLibrary.

## Winlator on the same device (from the owner)
DXVK 2.4.1 gplasync arm64ec and Turnip 27.x (or the version before) both work.
The arm64ec DLLs hold ARM64 code and cannot be translated; the x64 DLLs of the same DXVK version are needed.
Official DXVK 2.4.1 x64 translates fine: d3d11 652,578 instructions (250 not translated), dxgi 445,197 (245), 744 imports for the whole set.

## Run 2 (with pshufb, psadbw, rcpps, rsqrtps)
load 0.5 s, translate 11.8 s, memory 112 MB before and **743 MB peak**, 6,056,969 instructions, 41 MB ARM64,
untranslated **28,816 (0.48%)** (was 29,957). `pshufb`, `rcpps` and `rsqrtps` are gone from the list; `psadbw` fell from 369 to 193
(the rest are MMX forms, refused on purpose). This confirms on the phone what the PC fuzz test showed.

## Translation cache (added after run 2)
`recomp --cache=file` and the app now store the result of the translation (code, address map, statistics; 91 MB for all modules)
and read it back on the next start if the module bytes and the translator build are the same.
PC test with all 10 modules: first run 3.6 s and 640 MB peak, second run **0.2 s and 160 MB peak**, identical result checksum.
The app has a second button, "Analisis ulang (tanpa cache)", and the report prints memory after `mallopt(M_PURGE)` so the real working set is visible.

## Bug found while doing this
The generated indirect jump/call check shifted by 25 bits (image of at most 32 MB). With the image enlarged to 64 MB, every indirect call into a module above
32 MB (DXVK sits there) would have gone to the trap. It now follows `SPAN` (shift 26, with a `static_assert`).
