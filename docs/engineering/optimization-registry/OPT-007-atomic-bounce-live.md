# OPT-007: Atomics on a VRAM copy (the bounce), kept live

## ID

OPT-007

## Source location

- `gpu/d3d12/d3d_draw.cpp:1419` (the live copy: when it goes back), `gpu/d3d12/d3d_draw.cpp:1642`
  (`RX_D3D12_LIVE_BOUNCE`: 1 live, 0 back after each dispatch, 2 to measure), `gpu/d3d12/d3d_draw.cpp:1865` (`live_prepare`)
- Commits: `04feb6be6` (the bounce and `RX_D3D12_NO_ATOMIC_BOUNCE`, M3, 2026-11-17), `64c4587eb` (256 MB bounce ring),
  `cb2fbec35` (live copies, 16 MB cap, 2026-11-17), `7462e83ee` (a draw's atomics bounce too, 2026-11-21)

## Original problem

Guest pools are opened in place in system memory. A dispatch whose atomics write a storage buffer there runs its atomics
across PCIe: at the save, 2 to 3 fps in place (`docs/d3d12.md:915`). Once bounced, each copy went back after its
dispatch: the same ranges were bounced up to 9 times in a row, about 38 MB each way a frame, 12.4 ms of the GPU's 45
(`cb2fbec35`).

## Explanation

A dispatch whose atomics write a storage buffer of a pool opened in place (16 MB at most, `RX_D3D12_BOUNCE_CAP_MB`) runs on
a copy in VRAM from a 256 MB ring. The copy stays live after its dispatch: the next dispatches that bounce the range, and
storage buffers and indirect arguments inside it, use the copy. It goes back when something could reach the pool instead
(a view or indirect arguments over part of it, a stage with global memory that binds no buffer holding all of it, the
watches) and at the end of the command list. A draw's atomics bounce too, into a home only (OPT-008).

## Rationale

Keep atomics in VRAM and avoid round trips of the same range (`cb2fbec35`, `docs/d3d12.md:915`).

## Hardware dependency

Measured on Intel Arc B580 at the save (`docs/d3d12.md:1830`). Driver version: to verify (not stated in §10.1's
performance notes or in `cb2fbec35`). Applies on any adapter where pools are opened in place.

## Limitations

- A word the CPU writes in a live range is lost when the copy goes back over it (`docs/d3d12.md:925`).
- With a 32 MB ring the replay waited for the GPU twice a frame; the ring is 256 MB (`64c4587eb`).
- `RX_D3D12_LIVE_BOUNCE=2` (no copies sent back for global memory) saved 1 ms only; the same ranges were bounced again
  frame after frame, which led to homes (OPT-008) (`docs/d3d12.md:1835`).

## Evidence

From `docs/d3d12.md:1830` to `docs/d3d12.md:1835` and commit `cb2fbec35` (the save):

- Live: copies 23 MB, GPU 42 ms, 19.7 fps (18.5 with `RX_D3D12_LIVE_BOUNCE=0` in the same build).
- Cap 4 to 16 MB: dispatches writing 6 to 15 MB took 15 ms in place and under 1 on copies; 37 to 38 ms GPU, 20.4 to
  21.9 fps.
- Draw bounce (market, `docs/d3d12.md:939`): a 480x270 pass's 1.1 ms a frame falls under 0.15 ms; GPU lists 23.5 to
  22.5 ms a frame; 38.6 to 40.1 fps.

## D3D12 equivalent

Adopted (D3D12-specific; Vulkan uses VRAM mirrors and write-back instead): `gpu/d3d12/d3d_draw.cpp:1642`.

## Class

A

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §5 (Atomics), §10.1 (Performance at the save)
- Test: `tests/test_d3d12_live_bounce.py`
- Related: OPT-008, OPT-012
