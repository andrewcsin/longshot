# host/: the standalone runtime

A fork of the Horizon OS layer of NotRexed's a64-kit (`hos/`, TOTKPort commit `e88744a`, 2026-10-31), the runtime
that runs Tears of the Kingdom natively. It replaces the Nintendo SDK at the `nn::` boundary: an
`HLE(<mangled name>)` function here stands in for that SDK function wherever the game calls it
(`nx2/standalone.py` picks them up at lift time). The rest of the SDK runs as lifted code.

Taken unmodified except as noted:
`hos.h`, `hos_main.c`, `hos_mem.c`, `hos_thread.c`, `hos_svc.c`, `hos_hostcall.c`, `nn_os_sync.c`, `nn_fs.c`,
`nn_hid.c`, `nn_libc.c`, `nn_diag.c`, `nn_applet.c`, `nn_audio.c`, `nvdrv.c`.

mkw-recomp's changes:
- **The guest window.** It is 64-bit, 512 GB, reserved whole. The image sits at Eden's `0x80000000`, the address the
  code was lifted for. The heap starts at 64 GB, and address regions grow down from 512 GB (`hos.h`). The runtime
  commits what it hands out (`hos_commit`), and `mkw_glue.c` commits anything else on first touch. TOTK's whole
  4 GB window was committed up front.
- `hos_main.c`: the image base comes from `gen/hos_image.c`.
- `hos_mem.c`: the default memory size is a Switch 2 application's 9809 MB.
- `hos_svc.c`: MKW's program id, and the code region at the image base.
- **Graphics.** `nvn_native.c` is TOTKPort's native NVN layer for NVN2: the Switch 2 driver's device limits (read by
  running its nvnDeviceGetInteger under Unicorn), GPU addresses over the 64-bit window (identity below 1 TB, virtual
  pools above), program builders, native images, sparse tile layouts; procs it lacks log their first call and answer
  0 (`HOS_NVN_STRICT=1`: stop, as in TOTKPort). `display.c` is TOTKPort's window without its emulated-GPU fallback.
  The replay was `gpu/render` (see `gpu/PROVENANCE.md`); it is the Vulkan back end in `gpu/vk` now, with `gpu/render`
  as the fallback (`host/rx_backend.c`). `nn_vi.c` is MKW's own, with the window's frame pacing.
- **Virtual cores** (`hos_thread.c`): on by default with six cores; a waiter's request reaches a holder at its next
  loop header too (`mkw_glue.c` `a64_poll`), and equal-priority holders yield after a 2 ms slice.
- **Left out:** files bound to TOTK or its Maxwell GPU: `gpu.c`, `nvn_trace.c`, `hos_prof.c`, `mods.c`, `movie*.c`,
  `nn_image_debug.c`, `totk_*.c`. `mkw_glue.c` stands in for the hooks the taken files call into them. `mods.c`
  came back later as Hookshot's `host/mods.c`: the RomFS part of Skybound's loader (`NotRexed/SkyboundTotk`, MIT).
  Its list, order and switches, the resource size table's merge (`restbl.c`, `restbl.h`) and the cheat VM (`cheats.c`)
  are after valentderah/totk-pc-recomp's `runtime/mods.c`, `romfs.c`, `restbl.c` and `cheats.c` (MIT, Copyright (c) 2026
  Valiantsin Dzerakh; its notice is in `restbl.h`), and `nx2/exefs_patches.py` after its `tools/exefs_patches.py`.
  `zs.c` reads the game's zstd files with third_party/zstd's decoder.

Later additions taken from other projects:
- `hos_math.c`, `hos_math_kernels.c`, `hos_math_kernels.h`: the maths units of Hookshot's native engine (Hookshot commit
  `60a53da7`, "A fork's native engine", committed by NotRexed; the engine comes from HeyListen, a GPL-3.0-or-later fork
  of Hookshot): its `host/hl_math.c`, `native/include/hl/math/Exact.h`, `Bounds.h`, `BodyBox.h`,
  `native/src/math/Bounds.cpp`, `BodyBox.cpp`, `native/src/c/hl_math.cpp` and `native/include/hl/bridge/MathBridge.h`,
  ported from C++20 to C operation for operation. Changed: Longshot's gates (`nx2/oot_patches.py`), page marks on every
  native write, the switches read at the first call, the subIntegrateLastStep check left out (each file's header says
  so). GPL-3.0-or-later, as Hookshot and Longshot.
- `hos_math_kernels.c` / `.h` (`hos_math_relative_transform`, `HosMathRelXf`, `hm_mul64`) and `hos_math.c` (the `relxf`
  unit, `run_n`): HeyListen's relxf unit for 0x817036a0, written by Sacrappy (HeyListen commit `7412a10f`, "the support
  point 0x817472e0 and the relative placement 0x817036a0 native"; validated there in `064d5ba2`), as merged into Hookshot
  by NotRexed (`732c2bd1`, "two native narrow-phase math units"): `native/src/math/Support.cpp` `relative_transform`,
  `native/include/hl/math/Support.h`, `Exact.h`'s binary64 multiply and `host/hl_math.c`'s `relxf_*`, ported from C++20
  to C operation for operation. Changed: a result whose zero word (stored first by the game) lands on an input is left to
  the lifted function; marks and switches as above. GPL-3.0-or-later.
- `hos_math_kernels.c` / `.h` (`hos_math_support_point`, `HosMathSupportTables`) and `hos_math.c` (the unit `support`,
  `support_native`, `run_support`, `compare_n`): the support point 0x817472e0 from HeyListen's native engine
  (github.com/Sacrappy/HeyListen, GPL-3.0-or-later, `engine/native/src/math/Support.cpp`, `include/hl/math/Support.h`,
  `engine/host/hl_math.c`; written by Sacrappy in commit `7412a10f`, fixed in `1bc4239a` and `4bb9c91d`, read at
  `62b2cb69`), as merged into Hookshot by NotRexed (commit `732c2bd1`, the same code at Hookshot's `upstream/main`
  `29619a1c`), ported from C++20 to C operation for operation. Changed: Longshot's gate, the 16-byte answer marked
  (`A64_MARK`, with the lifted store's watched-page filter), the float gate `FP_OPEN`, an answer only while the lanes'
  pointer holds the block the function's starts read directly.

Licensing follows a64-kit: GPL, through suyu's translator in the lifted code (see
`third_party/a64-kit/NOTICE.TOTKPort.md`).
