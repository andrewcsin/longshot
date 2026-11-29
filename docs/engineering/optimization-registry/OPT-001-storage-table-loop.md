# OPT-001: Storage buffer tables searched in a loop

## ID

OPT-001

## Source location

- `gpu/d3d12/d3d_shader.cpp:445` (`translator_init` sets `global_table_loop` from `RX_D3D12_GM_LOOP`, default 1)
- `gpu/vk/eden/shader_recompiler/backend/spirv/mma_layout.h:86` (the shared `global_table_loop` flag)
- Vulkan origin: `gpu/vk/vk_coopmat.cpp:763` (`table_loop_wanted`: Intel's Mesa driver only) and `gpu/vk/vk_coopmat.cpp:845`
- Commits: `bd37da773` (Vulkan, #2513), `0010b337c` (D3D12, 2026-11-22)

## Original problem

A global memory access that the storage buffer pass cannot tie to one bound buffer searches the program's storage buffer
tables (16 entries a table). Eden wrote that search out entry by entry in a helper function, and Mesa inlines every
function, so each access carried every entry. On Vulkan with Intel's Mesa driver the game's culling programs never
finished compiling (`bd37da773`). On D3D12, `spirv_to_dxil` inlined the same search: the largest compute stage came out
as 934 KB of DXIL, and the save's first load held one frame for 22.9 s (`docs/d3d12.md:506`).

## Explanation

Each storage buffer table is searched in a loop over its entries, the loop counter a function variable and the compiler
asked not to unroll it (`DontUnroll`). The entry is the same in every invocation, so the table is indexed dynamically,
not non-uniformly. Compare-exchange callers keep the written-out form.

## Rationale

Smaller DXIL means faster Mesa translation, faster driver pipeline creation and smaller blobs; the B580 driver keeps the
loop rather than unrolling it (`docs/d3d12.md:520`). The setting is part of the program cache stamp
(`translator_stamp`, `gpu/d3d12/d3d_shader.cpp:2241`), so programs cached in one form are not used in the other.

## Hardware dependency

- D3D12: on for every GPU vendor (`tests/test_d3d12_table_loop.py`, per `docs/d3d12.md`). Measured on Intel Arc B580,
  driver 32.0.101.9175.
- Vulkan: on only for Intel's Mesa driver (`VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA`) and only where dynamic indexing of
  storage buffer arrays is supported (`gpu/vk/vk_coopmat.cpp:766`). The comment there says "Windows not tried".

## Limitations

- Changing the setting retranslates every program once (stamp).
- After the change, the save's first load still had a 15.9 s frame, mostly translations that draws wait for, run one
  after another (`docs/d3d12.md:525`).
- The single storage buffers (not the tables) are a separate loop, `RX_D3D12_SSBO_LOOP`, which is off by default
  (`gpu/d3d12/d3d_shader.cpp:450`, `docs/d3d12.md` §3.9).

## Evidence

From `docs/d3d12.md:520` and commit `0010b337c` (B580, driver 32.0.101.9175):

- Offline, a compute stage with 49 accesses: written out 1,003 to 1,046 KB of DXIL (153,017 instructions), Mesa 2.0 to
  2.2 s, compute pipeline 12.0 to 12.6 s, blob 1.8 MB. In loops: 120 to 125 KB (19,273 instructions), 0.14 s, 2.4 to
  2.5 s, 0.44 MB.
- Save's first load, program cache cold (`docs/d3d12.md:525`): compute DXIL 8.2 MB in all, largest 430 KB (11.1 MB and
  934 KB before); slowest compute pipelines 11.4, 9.7 and 9.5 s (28.9, 16.6 and 8.7 s before); longest frame 15.9 s
  (22.9 s before).

## D3D12 equivalent

Adopted, on by default: `gpu/d3d12/d3d_shader.cpp:445`. `RX_D3D12_GM_LOOP=0` writes the entries out.

## Class

A

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §3.8 (The storage buffer tables in a loop), §3.9 (the single storage buffers' loop)
- Vulkan PR #2513 (commit `bd37da773`)
- Tests: `tests/test_d3d12_table_loop.py`, `tests/test_d3d12_program_cache.py`, `tests/test_global_table_loop.py`
- Related: OPT-002 (the page table alone avoids the search for most loads)
