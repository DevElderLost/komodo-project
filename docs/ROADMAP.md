# Roadmap

Honest size: milestones 1 to 4 are a lot of work and milestone 4 (Mono JIT) can still fail. The Winlator route stays as the fallback.

## M0 - this repository (done)
- Translator builds for Linux (`tools/analyze.sh`) and for Android (`android/build.sh`, GitHub Actions).
- App that finds the PC modules in a folder, translates them on the phone, and reports time, memory and what is missing.
- Needed from the first run: the report text (copy it from the app) so that the real memory and time on a phone are known.

## M1 - start UnityPlayer
- Take `runtime/rt_core.cpp`, `rt_crt.cpp`, `rt_win.cpp` from aziib's repo as the base (GPLv3) and cut out the Rune Factory parts.
- Emitters: `rep cmpsb/scasb`, `pshufb`, `rcpps/rsqrtps`, `psadbw`, x87 subset, `pushfq/popfq`, `cmpxchg16b`. Check each with `recomp/fuzz.py` (Unicorn).
- CPUID that reports SSE2 only (no SSE4/AVX/AES/SHA/BMI).
- Stubs for the imports in `docs/imports-m0.txt`, starting with kernel32 and the CRT. Run until `UnityMain` asks for a window.

### M3 status
Written, not yet run on a phone: `runtime/rt_vulkan.cpp` (forwarders for the 267 names, Win32 surface -> Android surface, extension names), `runtime/host_android.cpp` (game thread, log file, memfd double mapping when the phone refuses writable+executable memory), `GameActivity`.
Known gap: C++ exceptions of DXVK (`RaiseException 0x20474343`) are not unwound; they only matter when Vulkan or a feature is missing.

### M1 status
Reached: all modules start, Mono runs through the run-time translator, Unity creates its window class and a D3D11 device through DXVK. See `docs/DEV-LOOP.md`. Next: the game data folder, then window and graphics (M2, M3).

## M2 - window, input, files
- user32 window/message loop on SDL or `ANativeWindow`. Keyboard/mouse/gamepad from touch and HID.
- Game data from the folder on storage (`Durango_Data`), saves in app storage.

## M3 - Vulkan through DXVK
First thing to do: `LoadLibrary("vulkan-1.dll")` and `GetProcAddress("vkGetInstanceProcAddr")` (DXVK 2.4.1 asks for exactly these). The names that DXVK uses are in
`runtime/vulkan_names.txt` (add them to `runtime/dynamic_imports.txt` so that each gets a thunk). One forwarder per name: the first arguments from RCX, RDX, R8, R9 and the stack,
floating point arguments (`vkCmdSetLineWidth`, `vkCmdSetDepthBias`, `vkCmdSetDepthBounds`) from XMM registers, call the pointer from the phone's `libvulkan.so`.
- Load DXVK's `d3d11.dll` and `dxgi.dll` as extra modules (they translate to ~99.97%).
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
