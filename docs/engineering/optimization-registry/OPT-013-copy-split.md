# OPT-013: A draw after a copy begins a command list of its own

## ID

OPT-013

## Source location

- `gpu/d3d12/d3d_draw.cpp:3029` (`copy_split_due`, with the reason in the comment above it)
- Commit: `9557083c4` (2026-11-18)

## Original problem

On the Intel Arc B580 (driver 32.0.101.9175, OS build 29704) a draw recorded after a copy or a resolve in the same command
list faulted now and then and the device was lost. DRED gave a page fault in the first draw after the copy, at an address
no resource holds. In Zora's River it happened in some runs 190 s into the walk route; with a 256-byte copy before each draw
with global memory, in 12 runs of 12 (`9557083c4`, `docs/d3d12.md:1187`).

## Explanation

Each copy and resolve marks the open list. A draw's take sends the open list first when it holds a copy since its last
draw. The mesh fallback's draws (a copy of arguments between dispatches and the draw) never faulted and are not split; a
waiting mesh batch counts as a copy.

## Rationale

None of these helped: a UAV or aliasing barrier after the copy, unbinding and rebinding the targets, setting the heaps and
root signature again before each draw, or sending the bounce's copies back after each dispatch (`9557083c4`). Sending the
list after the copy did.

## Hardware dependency

Intel Arc B580, driver 32.0.101.9175, OS build 29704. Applied on every adapter; whether other vendors or newer Intel
drivers need it: to verify.

## Limitations

- About 16 extra lists a frame at the save, 12 of them before draws with no global memory (`docs/d3d12.md:1202`).
- Root cause in the driver not identified; this is a workaround.
- `RX_D3D12_NO_COPY_SPLIT=1` records the draw on the copy's list.

## Evidence

From `9557083c4` and `docs/d3d12.md:1187` to `docs/d3d12.md:1204`:

- Stress repro lost the device in 12 runs of 12 before; with the split it ran its 240 s, twice.
- Walk route with no switches ran its 240 s, past the point it was lost, twice.
- Cost at the save: 31.2-32.4 fps with the split, 31.2-31.4 fps without (`RX_D3D12_MARKERS=2` both).

## D3D12 equivalent

Adopted (D3D12-specific stability rule): `gpu/d3d12/d3d_draw.cpp:3029`.

## Class

A (stability: failure reproduced before, gone after; no measured cost)

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §6 (A draw after a copy), §7.2 (The copy split)
- Test: `tests/test_d3d12_copy_split.py`
- Related: OPT-012, OPT-006
