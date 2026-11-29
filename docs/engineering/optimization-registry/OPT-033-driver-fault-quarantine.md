# OPT-033: A program the driver's compiler faults on is left out, this run and later ones (driver_faults.h)

## ID

OPT-033

## Source location

- `gpu/vk/driver_faults.h:1` (the rule and why), `gpu/vk/vk_shader.cpp:826` (a shader module's fault noted:
  `driver_faulted_module`), `gpu/vk/vk_draw.cpp:5403` (`driver_faulted_module`)
- `gpu/vk/prepare_journal.h:1` (the preparation's journal: which driver call a dying run was in)
- `gpu/vk/vk_internal.h:235` (`IntelDriverGate`, one thread at a time into Intel's Windows compiler unless OPT-017's rule
  says otherwise)
- `gpu/vk/switches.def:503` (`RX_VK_DRIVER_FAULTS`, kill switch)
- Commits: `aab7daf2a` (#1823, the quarantine, 2026-11-11), `57f4eaec1` (#252, a fault in Intel's Windows compiler leaves
  that shader out, 2026-11-14), `1f8454a8e` (#2323, the preparation's journal and supervisor, 2026-11-23)

## Original problem

- On an Intel UHD laptop (driver 101.7088) the game closed in Intel's driver (`igvk64.dll`, an access violation) in 5 of 7
  runs, all in Kokiri Forest; the build's shader preparation had stopped with "the GPU driver stopped responding", so every
  start compiled shaders at first draw: 312 pipelines took 203 s (`57f4eaec1`).
- On AMD's Windows driver a fault left a program's compile unfinished inside the driver, and every later create of that
  program waited forever: the game froze with an idle GPU (`gpu/vk/driver_faults.h:1`).
- A preparation run that died or hung on one shader lost the whole run (`1f8454a8e`).

## Explanation

Pipeline and shader-module creates are guarded (`__try`/`__except` on Windows); a fault loses that program, not the game. The
program is not asked of the driver again in this run, nor in later runs on the same driver (`longshot_driver_faults.txt`:
vendor, driver version, program key; a driver update tries them again). A preparation run can keep a journal of each driver
call, so a supervisor names the program a run died or hung in and the next run skips it (a 240 s limit an entry).

## Rationale

One draw lost is better than the game; asking a faulted program again can hang the driver on itself
(`gpu/vk/driver_faults.h:1`). The fault in #252 itself was traced to the pipeline cache's data being fetched while other
threads built into it, now kept apart by a fetch lock (OPT-017).

## Hardware dependency

The compiler faults were seen on Intel's Windows driver (UHD, 101.7088) and AMD's Windows driver (amdvlk64, 0x800161).
The journal and supervisor were measured with forced faults on an RTX 3090 (evidence: RTX 3090, not Intel).

## Limitations

- A slow but finite compile past the 240 s limit is left out, and a program can be blamed wrongly; a UHD compile was measured
  at 389 s (`1f8454a8e`).
- The in-process guard does not catch a driver that ends the process another way or never returns: that is what the journal
  is for (`gpu/vk/prepare_journal.h:3`).

## Evidence

- `1f8454a8e` (forced faults, RTX 3090, NVIDIA 620.70, not Intel): five programs forced to crash were each named over 11 runs
  and quarantined; a forced hang was stopped at its 20 s limit, and the game then played.
- `57f4eaec1` (Intel UHD, 101.7088): the crash signature and the skipped preparation, from the reporter's logs.

## D3D12 equivalent

Nothing yet: no guard around `CreateGraphicsPipelineState` or `CreateComputePipelineState` and no fault file in
`gpu/d3d12/` (searched for `__try`, `__except`, "driver_faults"): nothing in the back end catches a fault inside the
driver's compile, and nothing keeps a faulted program from being asked again at the next start.
The D3D12 back end makes pipelines on workers side by side (OPT-017's D3D12 field), which is where a guard would matter
first. Whether Intel's D3D12 compiler on the B580 has faulted on any of the game's programs: to verify.

## Class

C

## Lifecycle status

Adopted (Vulkan)

## Links

- `docs/dev/reference/shader-preparation.md` (named in `gpu/vk/prepare_journal.h`)
- Vulkan PRs #1823, #252, #2323; #996, #190
- Tests: `tests/test_driver_faults.py`, `tests/test_prepare_journal.py`
- Related: OPT-017 (Intel's compiler side by side), OPT-004 (D3D12 pipeline store)
