# Durango port (native Android, work in progress)

Experiment: run the PC client of **Durango: Wild Lands** on Android by translating its x86-64 code (UnityPlayer, Mono, plugins and DXVK) to ARM64,
the way [aziib's Rune Factory 4 Special port](https://github.com/aziib/runefactory4special-androidport) does it. No Wine, Box64 or FEX.

> **Status: milestone 0.** Nothing of the game runs yet. The app only translates the files on your phone and shows a report
> (time, memory, missing instructions, imports). Read `docs/ANALYSIS.md` and `docs/ROADMAP.md` before expecting more.
> The big open problem is Mono's JIT (it creates x86 code while the game runs).

You need your own copy of the game. Nothing of it is included.

## Build the APK (GitHub Actions)
1. Push this repository to GitHub. The `build` workflow runs by itself (or run it from the Actions tab).
2. Download the artifact `durango-port-apk`, install `durango-port.apk` (Android 10+, ARM64).
   Every build uses the same committed debug key, so a new build installs over the old one.

Local build: `ANDROID_HOME=... bash android/build.sh` (JDK 11+, CMake, Ninja, NDK 28.2.13676358).

## Use the app
1. Copy the PC game folder (the one with `DurangoV2.exe`) to the phone. For the Vulkan part, also put DXVK's `d3d11.dll` and `dxgi.dll` (x64, release 2.7.1) into that folder.
2. Open the app, tap **Beri akses semua file**, then **Analisis**.
3. Copy the report text and send it. `imports.txt` in the game folder has the import list.

## Run the game (test)
The app has a button **Jalankan game (uji)**. It starts the translated game on a surface, with the Vulkan bridge to the phone's `libvulkan.so`.
The log is written to `run_<mode>.log` (`run_dxvk_1.10.3.log`, `run_dxvk_2.4.1.log`, `run_opengles.log`) **in the game folder** (reachable from any file manager on Android 11 and later) and its end is shown on the screen; send a screenshot of it or the whole file.
The first start translates for about 15 seconds and stores `game_<mode>.cache`. Needs the game folder with `DurangoV2_Data` (data files, `Managed/`) and `d3d11.dll` and `dxgi.dll` of DXVK x64 next to the exe.

### Vulkan driver (needed on Adreno)
The stock driver of an Adreno 610 (Vulkan 1.1) is refused by DXVK ("Requested feature level not supported"). Put a **Turnip** driver in the folder `turnip` inside the game folder:
the files of a Winlator driver package (`meta.json` and the `.so` it names). The app copies them to its private folder (Android only loads libraries from there) and loads them with libadrenotools.
The log says `custom Vulkan driver ... loaded` or `FAILED, using the driver of the phone`.

### Environment (DXVK / Turnip)
The button **Environment DXVK / Turnip** edits `env.txt` in the game folder (one `KEY=VALUE` per line). Works without Wine, Box64 or FEX: `DXVK_*` is read by DXVK, `TU_DEBUG`, `IR3_SHADER_DEBUG`, `FD_DEV_FEATURES` and `MESA_SHADER_CACHE_*` by Turnip. `WINE*`, `BOX64_*`, `FEX_*`, `WRAPPER_*` have no effect here. It takes effect at the next start of the game; the log lists what was set (`env: ...`).

### OpenGL ES renderer (experimental, without DXVK)
Turn on the OpenGL ES switch in the app (it creates an empty file named `gles.txt` in the game folder). The game's `d3d11.dll`, `dxgi.dll` and the Turnip driver are then not used. Turn the switch off (or delete the file) to go back to DXVK.

## Analyse on a PC or in Codespaces
```bash
tools/analyze.sh /path/to/game /path/to/dxvk/x64
```

## Layout
- `recomp/` x86-64 to ARM64 translator (from aziib's repo, changed; see `NOTICE.md`), `fuzz.py` tests single instructions with Unicorn
- `native/` JNI part of the M0 app
- `android/` app and `build.sh` (no Gradle)
- `docs/` analysis, roadmap, and the reports from the analysed files

Licence: GPL v3.
