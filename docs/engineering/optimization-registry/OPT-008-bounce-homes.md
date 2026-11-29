# OPT-008: Bounce homes in VRAM, and the way back compared on the GPU

## ID

OPT-008

## Source location

- `gpu/d3d12/d3d_draw.cpp:1494` (homes, `RX_D3D12_BOUNCE_HOMES`, 256 MB), `gpu/d3d12/d3d_draw.cpp:1618` (its size),
  `gpu/d3d12/d3d_draw.cpp:5352` (the compared way back, `RX_D3D12_WHOLE_BACK`)
- `gpu/d3d12/shaders/back_diff.comp` (the compare pass)
- Commits: `f447acda3` (homes, 2026-11-17), `b6483caf1` (compared way back, 2026-11-18), `706b9bcc8` (a tile of 16 KB a
  group, 2026-11-21), `51941c2cd` (homes go back at every list's end unless `RX_D3D12_KEEP_LIVE=1`, 2026-11-26)

## Original problem

- At the save the game turns between 2 or 3 sets of the buffers its atomics write: 55 ranges, 60 MB a frame; of the 69 MB
  copied into VRAM a frame the CPU had written 0.12 MB since the range's copy before (`f447acda3`).
- In Zora's River the homes went back whole: 68 MB a frame across PCIe, 7 ms of the GPU's 31.5; the views had changed
  1.4 MB of it (`b6483caf1`, `docs/d3d12.md:999`).

## Explanation

- **Homes:** a bounced range's copy stays in VRAM after it goes back, as the range's home. The next draw or dispatch with
  a storage buffer inside the range makes it live again, copying in only the pages the CPU wrote since (page stamps taken
  at each submit's start). A home no view wrote goes back with no copy. Homes unused for 120 frames, or least recently
  used when room runs out, are given up.
- **Compared way back:** a shadow beside the homes holds each home as its pool has it. As a home goes back, a compute pass
  compares it with its shadow and writes only 256-byte blocks that differ to the pool and the shadow.

## Rationale

Most bounced ranges come back within a few frames and barely change on the CPU; most of a home is unchanged when it goes
back. Blocks, not words, because the pool is system memory across PCIe and a block is one run of writes
(`docs/d3d12.md:975`).

## Hardware dependency

Intel Arc B580, driver 32.0.101.9175, OS build 29704 (`docs/d3d12.md:999`).

## Limitations

- The shadows take 256 MB more VRAM (`docs/d3d12.md:1008`).
- The compare's cost is its reads: in the market 67.7 MB a frame were compared and 0.88 MB had changed
  (`docs/d3d12.md:987`).
- Keeping homes live past a list sent mid-submit (`RX_D3D12_KEEP_LIVE=1`) was turned off: a home could stay live past a
  submit's end and the game could read its pool's older bytes; 548 such homes were counted over 12 teleports
  (`docs/d3d12.md:1023`, `51941c2cd`). Off, there are none, at no measurable cost.

## Evidence

- Homes, at the save (`f447acda3`, `docs/d3d12.md:1838`): copies into VRAM 9.7 to 0.27 ms a frame, GPU 38 to 28.4 ms a
  frame, 24.4 to 26.8 fps between compile stalls (the Vulkan back end: 27.3).
- Compared way back, walk route, 5 s windows, against `RX_D3D12_WHOLE_BACK=1` (`docs/d3d12.md:999`, `b6483caf1`): save in
  Kokiri Forest 43.3-43.5 fps (33.2-33.9); Zora's River 32.1-32.8 (28.0-29.0), GPU 26.6 ms a frame (31.5), the pass 2.1 ms
  (7.0).
- Tile of 16 KB a group against 256 words (market, 2026-11-21): pass 1.17 ms against 2.04, fps 44.1 against 42.6.
- Reads issued before compares (2026-11-23, ABBA): copies back 1.21 to 1.07 ms, frame 13.98 to 13.87 ms (-0.8 %).

## D3D12 equivalent

Adopted (D3D12-specific): `gpu/d3d12/d3d_draw.cpp:1494`, `gpu/d3d12/d3d_draw.cpp:5352`.

## Class

A

## Lifecycle status

Adopted (the `KEEP_LIVE` extension: Rejected)

## Links

- `docs/d3d12.md` §5 (Atomics, homes), §5.1 (The way back)
- Tests: `tests/test_d3d12_bounce_homes.py`, `tests/test_d3d12_back_diff.py`, `tests/test_d3d12_keep_live.py`
- Related: OPT-007, OPT-009 (a pool held by a home does not close)
