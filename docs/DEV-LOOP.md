# Development loop on a PC (no phone needed)

`tools/dev.sh <game folder> <dxvk x64 folder> [options]` does three things:
1. translates the game on the PC with `recomp` (4 s) and writes `build/dev.cache`,
2. builds the runtime (`runtime/`) for **aarch64 Linux** with `g++-aarch64-linux-gnu`,
3. runs it under `qemu-aarch64` (qemu-user). The translated ARM64 code runs for real; only the CPU is emulated.

Needs: `qemu-user`, `g++-aarch64-linux-gnu`, `libc6-dev-arm64-cross`, `cmake`, `ninja`.

Options for the runtime: `--trace` (log every call into the Windows layer), `--strict` (stop at the first missing function; the default logs it once and returns 0),
`--verbose`. Every name that `GetProcAddress` could not find is added to `runtime/dynamic_imports.txt` (it gets a thunk, see `Recomp::dyn`).

The translation cache uses the fixed build id `dev` here, so delete `build/dev.cache` after every change of the translator.

## Where it gets (20 December 2026, with the data files of `DurangoV2_Data`: `app.info`, `boot.config`, `globalgamemanagers*`, `Managed/`)
All ten modules start, `WinMain` runs, and UnityPlayer
- reads `app.info` and `boot.config`, creates `AppData\\NEXON Korea\\Durango_ Wild Lands` and its crash folder,
- starts Mono (`Mono path[0] = ...\\Managed`), whose JIT output is translated while the game runs (`rt_dbt.cpp`) and runs the first managed methods,
- reaches `RegisterClassExW` / `CreateWindowExW`, and creates a Direct3D 11 device through DXVK 2.4.1 (the log says `DXVK: v2.4.1`).

It stops at `LoadLibraryA(vulkan-1.dll)`: the sandbox has no Vulkan driver, so this is where the loop on a PC ends. The next step is the Vulkan bridge (see ROADMAP, M3) and it can only be tested on a phone.
Not in the sandbox either: `Mono/etc` (its config), `level0`, `resources.assets`, `Resources/unity default resources`.

## What was needed to get here
- thunks for names that are looked up with `GetProcAddress` (`dyn`), fake module handles for the system DLLs,
- about 220 functions of kernel32, msvcrt, shlwapi, shell32 and ws2_32 (`rt_win.cpp`, `rt_crt.cpp`, `rt_shell.cpp`),
- `cpuid`, `pushfq`, `popfq` through the runtime (`rt_emu.cpp`; the CPU reports SSE2 only),
- `cmpxchg16b` in the translator (tested against the x86 behaviour with Unicorn),
- the indirect jump range check for images above 32 MB.
- run-time translation of Mono's JIT code (`rt_dbt.cpp`): one block at a time, every exit goes through a dispatch stub, blocks are checked against their bytes on entry,
  `ret` follows the host call frames {lr, guest return address} so that Mono's trampolines (they replace the return address) work,
- `repe/repne cmps/scas`, `fnstcw`, atomic operations on addresses that are not aligned (plain copy), file mappings, `LoadLibrary` of managed assemblies,
- user32 (windows, messages, displays), registry and COM stubs (`rt_user.cpp`).

## First run on a phone (21 December 2026, SD 6s Gen 1, Adreno 610, DXVK 1.10.3 + stock driver)
Everything starts, Mono and Unity run, DXVK creates Vulkan instances on the phone's own driver (`vulkan: instance created`).
Then Unity checks the Windows version (`VerifyVersionInfoW`, was missing) and shows a dialog (`DialogBoxParamW`), exit code 1.
Added after that: the version check, the output of the game to stdout/stderr in the log (`[out]`/`[err]`), threads that start suspended, Winsock on BSD sockets (`rt_net.cpp`),
the three `vk*DebugReport*` names. DXVK writes `DurangoV2_d3d11.log` and `DurangoV2_dxgi.log` into the game folder, Unity writes `DurangoV2_Data/output_log.txt`: send them with `run_<mode>.log`.

### Second phone run
`run_1.log`: DXVK 1.10.3 runs and prints its own log; the Adreno 610 stock driver (Vulkan 1.1.128, driver 512.615.98) does not support the feature levels
(`D3D11CoreCreateDevice: Requested feature level not supported`, 11_1 down to 10_0), Unity shows a dialog and ends. Next step: a custom Turnip driver through libadrenotools (update 9).
