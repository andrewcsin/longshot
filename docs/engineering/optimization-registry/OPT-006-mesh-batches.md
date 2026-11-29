# OPT-006: Mesh fallback draws recorded in batches

## ID

OPT-006

## Source location

- `gpu/d3d12/d3d_draw.cpp:5829` (mesh batches section), `gpu/d3d12/d3d_draw.cpp:5874` (`RX_D3D12_MESH_BATCH`, 4 unset)
- Commits: `ee8ac210b` (batches, off, 2026-11-21), `df5804f08` (on by default, up to 4), `0d29b5f64` (headers written
  as words, 2026-11-24), `8f5e9f63f`

## Original problem

A fallback mesh draw on its own is six steps, each waiting for the one before (header, task stage, counts copied, mesh
stage, draw arguments copied, draw). On the B580 that costs about 30 µs a draw however little it draws
(`docs/d3d12.md:1336`).

## Explanation

Up to `RX_D3D12_MESH_BATCH` consecutive mesh draws (4 by default; 2 to 16) are recorded together: all headers and
indirect counts, all task stages, one UAV barrier, all mesh dispatches' counts, all mesh stages, all draw arguments,
then the draws in stream order, one `ResourceBarrier` call between steps. A draw joins only if no stage writes memory,
its targets are already in the right states, and it draws into the same views. Headers and indirect 1s are written with
`WriteBufferImmediate` instead of copied.

## Rationale

Amortize the per-step waits across draws. 4 is the default because 8 drew no faster and 4 holds half the records
(4 x 128 MB) (`docs/d3d12.md:1389`).

## Hardware dependency

Measured on Intel Arc B580 (`docs/d3d12.md:1376`). Driver version for the batch measurements: to verify (not stated
there).

## Limitations

- Batches are short when other work ends them: about 1.5 draws a batch in the first measurement, 97 % ended by other work
  (`docs/d3d12.md:1376`).
- Off with the draw log, `RX_D3D12_MARKERS=2` and `RX_D3D12_SERIAL`.
- A member that must search the storage buffers makes the whole batch search (OPT-002).

## Evidence

From `docs/d3d12.md:1336` to `docs/d3d12.md:1392`:

- Header step 20.9 to 8.6 µs a batch (0.32 to 0.13 ms a frame at the market, 2026-11-24) with words instead of copies.
- Save spot, 2026-11-21, batches of 8 against none: frame time -1.71 % (24.93 to 24.50 ms; 95 % interval -2.21 to -1.18 %).
- Batches of 8 against none, after `live_prepare` stopped asking for the list for clean homes: 3.7 draws a batch, frame time -4.04 % (26.21 to
  25.16 ms; 95 % interval -8.14 to -0.21 %).
- 8 against 4: -0.12 % (95 % interval -0.82 to +0.54 %), 41.1 fps both.

## D3D12 equivalent

Adopted, on by default at 4: `gpu/d3d12/d3d_draw.cpp:5874`. D3D12-specific (Vulkan draws these with native mesh shaders
where available).

## Class

A

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §7.2 (Mesh batches)
- Test: `tests/test_d3d12_mesh_batch.py`, `tests/test_d3d12_live_clean_back.py`
- Related: OPT-005
