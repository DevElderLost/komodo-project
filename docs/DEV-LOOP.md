# Development loop on a PC (no phone needed)

`tools/dev.sh <game folder> <dxvk x64 folder> [options]` does three things:
1. translates the game on the PC with `recomp` (4 s) and writes `build/dev.cache`,
2. builds the runtime (`runtime/`) for **aarch64 Linux** with `g++-aarch64-linux-gnu`,
3. runs it under `qemu-aarch64` (qemu-user). The translated ARM64 code runs for real; only the CPU is emulated.

Needs: `qemu-user`, `g++-aarch64-linux-gnu`, `libc6-dev-arm64-cross`, `cmake`, `ninja`.

Options for the runtime: `--trace` (log every call into the Windows layer), `--strict` (stop at the first missing function; the default logs it once and returns 0),
`--verbose`. Every name that `GetProcAddress` could not find is added to `runtime/dynamic_imports.txt` (it gets a thunk, see `Recomp::dyn`).

The translation cache uses the fixed build id `dev` here, so delete `build/dev.cache` after every change of the translator.

## Where it gets (December 2026)
All ten modules start (`DllMain` of DXVK, Wwise, Mono, the plugins and UnityPlayer), then `DurangoV2.exe` runs `WinMain`, UnityPlayer parses the
command line and prints `no boot config - using default values` itself. It then wants `app.info`, `boot.config` and the rest of `DurangoV2_Data`
(`globalgamemanagers`, levels, `Managed/`), which are not in the sandbox. From here on the loop needs the game data folder.

## What was needed to get here
- thunks for names that are looked up with `GetProcAddress` (`dyn`), fake module handles for the system DLLs,
- about 220 functions of kernel32, msvcrt, shlwapi, shell32 and ws2_32 (`rt_win.cpp`, `rt_crt.cpp`, `rt_shell.cpp`),
- `cpuid`, `pushfq`, `popfq` through the runtime (`rt_emu.cpp`; the CPU reports SSE2 only),
- `cmpxchg16b` in the translator (tested against the x86 behaviour with Unicorn),
- the indirect jump range check for images above 32 MB.
