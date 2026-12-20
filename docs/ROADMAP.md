# Roadmap

Honest size: milestones 1 to 4 are a lot of work and milestone 4 (Mono JIT) can still fail. The Winlator route stays as the fallback.

## M0 - this repository (done)
- Translator builds for Linux (`tools/analyze.sh`) and for Android (`android/build.sh`, GitHub Actions).
- App that finds the PC modules in a folder, translates them on the phone, and reports time, memory and what is missing.
- Needed from the first run: the report text (copy it from the app) so that the real memory and time on a phone are known.

## M1 - start UnityPlayer
Done so far: translation cache (see `docs/device-report.md`), the indirect jump range bug for images above 32 MB, `pshufb`, `psadbw` (fuzzed against Unicorn, 0 differences), `rcpps`/`rsqrtps` (ARM estimate, about 0.1% off, NaN sign differs).
MMX forms are refused on purpose (they go to the trap).
Still open: `rep cmpsb/scasb`, x87, `pushfq/popfq`, `cmpxchg16b`, 894 indirect jumps without table, and the run-time address table
(now 4 bytes per image byte, about 180 MB touched; a bitmap with rank counts would need about 30 MB).
- Take `runtime/rt_core.cpp`, `rt_crt.cpp`, `rt_win.cpp` from aziib's repo as the base (GPLv3) and cut out the Rune Factory parts.
- Emitters: `rep cmpsb/scasb`, `pshufb`, `rcpps/rsqrtps`, `psadbw`, x87 subset, `pushfq/popfq`, `cmpxchg16b`. Check each with `recomp/fuzz.py` (Unicorn).
- CPUID that reports SSE2 only (no SSE4/AVX/AES/SHA/BMI).
- Stubs for the imports in `docs/imports-m0.txt`, starting with kernel32 and the CRT. Run until `UnityMain` asks for a window.

## M2 - window, input, files
- user32 window/message loop on SDL or `ANativeWindow`. Keyboard/mouse/gamepad from touch and HID.
- Game data from the folder on storage (`Durango_Data`), saves in app storage.

## M3 - Vulkan through DXVK
- Load DXVK's `d3d11.dll` and `dxgi.dll` as extra modules (they translate to ~99.96%). Use the **x64** DLLs of the version that works in Winlator (2.4.1; the gplasync build avoids shader-compile stutter).
  The arm64ec DLLs are ARM64 code and are not usable here. DXVK 1.10.3 (needs only Vulkan 1.1) is the fallback if the stock driver is enough.
- Quick test for the owner: Winlator with DXVK 1.10.3 and the stock driver. If it runs, the first native build can skip loading Turnip.
- `LoadLibrary("vulkan-1.dll")` returns a fake handle; `GetProcAddress("vk...")` and `vkGetInstanceProcAddr` return thunks that call the phone's `libvulkan.so`
  (one generic shim: first four arguments from RCX, RDX, R8, R9, the rest from the guest stack). Reserve thunk slots for every `vk*` name.
- Replace `VK_KHR_win32_surface` / `vkCreateWin32SurfaceKHR` by the Android surface versions.
- DXVK 2.x wants Vulkan 1.3 features. Stock Adreno or Mali drivers may lack some. Winlator uses Turnip for that; loading a custom driver
  (for example with libadrenotools, check its licence first) would be a separate step.
- Improve jump table detection (848 left).

## M4 - Mono
Choose after M1 shows how Unity behaves:
- **A. Unicorn fallback in `rt_trap`**: run JIT code in an emulator. Quickest, slow.
- **B. Dynamic translation in `rt_trap`**: translate blocks when Mono creates them; needs invalidation when Mono patches its code.
- **C. Full-AOT**: precompile the C# on a PC to x86-64 and translate that statically. Unknown whether this old Mono supports it on Windows.
- Mono turns access violations into `NullReferenceException`; this must be rebuilt on `SIGSEGV`.

## M5 - sound, video, network
- Wwise (`AkSoundEngine`) -> AAudio/OpenSL. `EasyMovieTexture` (Media Foundation) and ffmpeg -> MediaCodec.
- `ws2_32` (52 imports) -> BSD sockets; `winhttp`/`dnsapi`. The embedded offline server then works as on Winlator.

## M6 - touch controls, settings, saves, releases
