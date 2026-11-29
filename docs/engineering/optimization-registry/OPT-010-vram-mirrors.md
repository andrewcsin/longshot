# OPT-010: VRAM mirrors of the pools draws read

## ID

OPT-010

## Source location

- `gpu/d3d12/d3d_draw.cpp:1945` (VRAM mirrors section), `gpu/d3d12/d3d_draw.cpp:2285` (`mirror_read`),
  `gpu/d3d12/d3d_draw.cpp:298` (`RX_D3D12_MIRRORS`, on unless `=0`; `RX_D3D12_POINTER_MARKS`, off)
- Vulkan counterpart: `gpu/vk/mirror_budget.h:1` (the mirrors' VRAM by the card), `RX_VK_MIRROR`
- Commits: `6dc170808` (D3D12 mirrors, off, 2026-11-21), `d0cf43e02` (on by default, 2026-11-21), `773db8be9` (pointer
  tables' pools and unbound pointers read the mirrors, 2026-11-22), `5cdf3b206`; Vulkan: `d9d1c3423` (#237), `511e9b03a`
  (#735)

## Original problem

A draw's indices and vertices, and storage buffers no stage writes, were read in the pools opened in place: system memory
across PCIe on every draw (`docs/d3d12.md:1040`). Beside Vulkan (2026-11-19), D3D12's draw passes took 13.3 ms a frame
against 6.7 (`docs/d3d12.md:1875`); with Vulkan's mirrors off, Vulkan's draw passes took 11.6 ms: "D3D12's draws are slow mostly for the memory
they read" (`docs/d3d12.md:1880`).

## Explanation

Each pool those reads reach gets a copy in the GPU upload heap (resizable BAR). The CPU keeps it in step itself: the copy
is made at a present (128 MB a present at most, `RX_D3D12_MIRROR_MB` 1536 held), and the pages the CPU wrote are copied
in as each submit's writes are collected, before that submit is recorded. GPU writes stay in place: the pages GPU work
writes are marked as it is recorded, and a read over a marked page stays in place. A freed pool's copy is given up within
8 presents. Pointers no bound buffer holds go through a twin page table that points into the mirrors.

## Rationale

Move reads to VRAM without GPU copies or barriers (the Vulkan back end copies its mirrors on the GPU at each submission's
start; here a GPU copy before a draw would start a new command list, `docs/d3d12.md:1048`). A probe that never kept the
copies in step was -9.3 % but drew stale data; kept in step, the gain is about half and the picture is right
(`docs/d3d12.md:1077`).

## Hardware dependency

Needs GPU upload heaps (resizable BAR); none are made without them. Measured on Intel Arc B580, driver 32.0.101.9175, OS
build 29704 (`docs/d3d12.md:1140`).

## Limitations

- Reads over pages GPU work writes stay in place: about a fifth of them (`docs/d3d12.md:1885`).
- Fixed cap (`RX_D3D12_MIRROR_MB`, 1536), not the Vulkan back end's rule by card size (`gpu/vk/mirror_budget.h`).
- The mesh fallback's global reads are marked whole and stay in place (`docs/d3d12.md:1140` onward).
- A crash with the recorder on (a mirror's view slot reused before its new view was written) was fixed by waiting for
  lists in flight (`12a921b12`, `docs/d3d12.md` §6, "The crash it had").

## Evidence

- `d0cf43e02` and `docs/d3d12.md:1044` (market, A/Bs within one run): on while off by default -4.8 % frame time (95 %
  interval -5.3 to -4.4 %); off once on by default +3.5 % (+2.0 to +5.0 %), 38.6 fps against 40.0.
- `docs/d3d12.md:1140` (market, 2026-11-21): frame time 27.27 to 25.95 ms (-4.8 %), GPU 23.5 to 20.6 ms in command
  lists, draws to the 1920x1080 target 10.1 to 7.8 ms; 547 MB of copies held.
- Marks (save spot, 2026-11-22): pointer marks off -2.44 % frame time; mirror pages on -0.61 % (`docs/d3d12.md` §5.2,
  "The marks measured").

## D3D12 equivalent

Adopted, on by default: `gpu/d3d12/d3d_draw.cpp:1945`. CPU-maintained rather than GPU-copied as on Vulkan.

## Class

A

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §5.2 (VRAM mirrors), §10.1 (beside the Vulkan back end)
- Vulkan PRs #237, #735
- Test: `tests/test_d3d12_mirrors.py`, `tests/test_d3d12_ab_switches.py`
- Related: OPT-009, OPT-011
