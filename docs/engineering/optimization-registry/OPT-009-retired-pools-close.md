# OPT-009: Freed pools close after a grace wait (retired_give_back.h)

## ID

OPT-009

## Source location

- Shared rule: `gpu/vk/retired_give_back.h:1` (why), `gpu/vk/retired_give_back.h:24` (`mode`: the wait on Windows
  where the vendor is not NVIDIA)
- D3D12: `gpu/d3d12/d3d_memory.cpp:236` (comment: 30 s, or 2 s under memory pressure), `gpu/d3d12/d3d_memory.cpp:301`
  (`keep_mode`, `RX_D3D12_KEEP_RETIRED`), `gpu/d3d12/d3d_memory.cpp:744` (`pools_present`)
- Commits: `e8ab1e393` (Vulkan, #1906, 2026-11-11), `cff7bc11b` (D3D12, 2026-11-25)

## Original problem

- Vulkan: on Windows AMD and Intel, retired pool imports were kept for the session because the device was lost right after
  a give-back there (an Arc B390 entering Kokiri, issue 17; the Ally X, 309; an RX 6600, 571), so those leaked every
  retired pool, multi-GB in a long session (`gpu/vk/retired_give_back.h:1`).
- D3D12: pools were never closed. In a 21-minute run of 40 teleports (B580), 33,644 pools were held at the end; the page
  table's 8,192 views were all taken by present ~25,800, after which a new pool's pages read 0; opening one took 0.45 to
  6.31 ms, a market load 3.2 to 11.2 s, and system memory as DXGI counts it went 8.5 to 28.5 GB (`docs/d3d12.md:909`).

## Explanation

A pool gone from the game's table at a present, or opened again larger at its start, is retired. After the wait
(30 s, or 2 s while system memory is past 85 % of its budget, until 75 %) and once the GPU passed the list open when it was
retired, its page table entries go; once the GPU passed the list open then, its buffer and heap go and its page views are
given back. A pool made again at its start, no larger, before it closes takes it back. Not while a bounce live copy or home
holds it, or its VRAM mirror is not given up yet.

## Rationale

The wait is the Vulkan back end's rule for retired imports on Windows AMD and Intel, where an immediate give-back lost the
device; D3D12 applies it on every card (`cff7bc11b`).

## Hardware dependency

The Vulkan rule is vendor- and OS-specific (Windows, not NVIDIA). On D3D12 the wait applies on every card
(`gpu/d3d12/d3d_memory.cpp:304` passes `windows = true, nvidia = false`).

## Limitations

- `RX_D3D12_KEEP_RETIRED=1` keeps them for the session; `=0` closes them without the wait.
- Whether 30 s is the right wait on D3D12, and on non-Intel GPUs: to verify.

## Evidence

- The failure without it: `docs/d3d12.md:909` (numbers above).
- Measured effect after the change on D3D12: to verify (the commit and docs give the log counts that would show it, not a
  before/after measurement).
- Vulkan: issue numbers only in the header; no numbers stated there.

## D3D12 equivalent

Adopted, sharing the header: `gpu/d3d12/d3d_memory.cpp:9` includes `gpu/vk/retired_give_back.h`.

## Class

B (adopted in D3D12; its effect after the change is not measured there yet)

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §5 (Freed pools close), §5.2
- Vulkan PR #1906 (commit `e8ab1e393`)
- Tests: `tests/test_d3d12_pool_views_free.py`, `tests/test_d3d12_pools_open_all.py`
- Related: OPT-008, OPT-010
