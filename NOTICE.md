# Credits and licences

This project is licensed under the **GNU GPL v3** (see `LICENSE`).

- `recomp/` (the x86-64 to ARM64 translator) and the idea of translating the PC game's own code instead of emulating Windows come from
  **[aziib/runefactory4special-androidport](https://github.com/aziib/runefactory4special-androidport)** (GPLv3). The files were copied and then changed here:
  loader for any number of modules, a bigger image, delay-load imports, GCC/MinGW jump tables, and a different command line tool.
- `third_party/zydis`: [Zydis](https://github.com/zyantific/zydis) (MIT).
- Not included in this repository: the game (Durango: Wild Lands), Unity, Mono, Wwise and **DXVK**
  ([doitsujin/dxvk](https://github.com/doitsujin/dxvk), zlib licence). You bring your own copy of the game files.

This is a fan project. It is not made, approved or supported by the makers of Durango or by Unity.

`runtime/rt_core.cpp` and `runtime/rt.h` also come from aziib's repository (GPLv3): the guest memory layout, thread state, the host call dispatcher and the
`DEF` helpers. The Windows and C library functions in `runtime/rt_win.cpp`, `rt_crt.cpp`, `rt_shell.cpp` and the emulation of `cpuid`/`pushfq`/`popfq` are new.

`third_party/adrenotools` is [libadrenotools](https://github.com/bylaws/libadrenotools) and its `linkernsbypass` by Billy Laws (BSD 2-Clause, the licence files are in the folders).
It loads a custom Vulkan driver (Turnip) into the app without root. The driver itself is not part of this repository.

`runtime/d3d.cpp`, `d3d_draw.cpp`, `d3d_int.h`, `d3d_gl.h`, `dxbc.cpp`, `dxbc.h` and the EGL code in `gles_host.cpp` (Direct3D 11 on OpenGL ES)
come from [aziib/runefactory3special-androidport](https://github.com/aziib/runefactory3special-androidport) (GPLv3).
`third_party/bcdec` is [bcdec](https://github.com/iOrange/bcdec) (MIT or Unlicense, see its licence file).
