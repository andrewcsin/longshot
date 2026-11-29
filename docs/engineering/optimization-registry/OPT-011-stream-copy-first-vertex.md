# OPT-011: Vertex streams copied from the first vertex a draw reads (and geometry read in place)

## ID

OPT-011

## Source location

- `gpu/d3d12/d3d_draw.cpp:3732` (`stream_copy`), `gpu/d3d12/d3d_draw.cpp:3747` (`upload_vertices`, comment with the 7.5x
  figure)
- Geometry in place: `gpu/d3d12/d3d_draw.cpp:388` (the read state of a pool a draw reads in place, `geometry_in_place`)
- Commits: `aef863aaa` (from the first vertex, 2026-11-17), `0b6b6ee53` (indices copied as the game's buffer has them,
  2026-11-18), `9c030b692` (indices and vertex streams read in place, 2026-11-18)

## Original problem

Each per-vertex stream was copied into the upload ring from its start to the last vertex the draw reads, and the game draws
from large buffers by their base vertex: 9.3 GB in 5 s copied for 1.2 GB the draws read; a quarter of the replay thread's
time was one `memcpy` (`aef863aaa`, `docs/d3d12.md:1823`).

## Explanation

A per-vertex stream is copied from the first vertex the draw reads (its base plus its least index, found in the same pass
that finds the largest) to its last; per-instance streams from their start. The draw's base is moved back by that first
vertex (`BaseVertexLocation`, `StartVertexLocation`) so each index reads its element. Later, a draw whose index buffer and
vertex streams all lie in pools opened in place, under no live bounce copy, reads them there and copies nothing
(`docs/d3d12.md:743`).

## Rationale

Copy only what the draw reads; then copy nothing when the GPU can read the pool where it is, as the Vulkan back end does
(`docs/d3d12.md:743`).

## Hardware dependency

None stated; measured on Intel Arc B580 (`docs/d3d12.md:1823`, `docs/d3d12.md:751`). Driver version: to verify.

## Limitations

- In-place indices only where D3D12's restart value needs no change (16-bit with restart off or at 0xFFFF, 32-bit off or
  at 0xFFFFFFFF, `docs/d3d12.md:746`); 8-bit and generated indices are still widened (`docs/d3d12.md:725`).
- `RX_D3D12_COPY_GEOMETRY=1` copies every draw's geometry, as before.

## Evidence

- `aef863aaa` (the save): 16.4 to 18.6 fps; replay 3313 ms to 2653-2698 ms in 5 s; upload ring 14.5 GB to 7.2 GB in 5 s.
- Geometry in place (`docs/d3d12.md:751`, market, 20 windows of 5 s): 26.4-29.6 fps, 28.4 on average, against 22.6-25.5
  and 24.2 with `RX_D3D12_COPY_GEOMETRY=1`; upload ring 4.8 GB in 5 s (10.2); 97.5 % of draws read their geometry in place.

## D3D12 equivalent

Adopted: `gpu/d3d12/d3d_draw.cpp:3732` (copy path), geometry in place on by default.

## Class

A

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §4.1 (What a draw copies), §10.1 (Performance at the save)
- Test: `tests/test_d3d12_vertex_copy.py`
- Related: OPT-010 (mirrors move those in-place reads to VRAM), OPT-012
