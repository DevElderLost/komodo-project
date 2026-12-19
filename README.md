# Komodo project (native Android, work in progress)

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
3. Copy the report text and send it. `Android/data/com.elder.durango/files/imports.txt` has the import list.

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
