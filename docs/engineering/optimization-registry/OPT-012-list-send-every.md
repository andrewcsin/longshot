# OPT-012: The open command list sent every N draws (128, now 256)

## ID

OPT-012

## Source location

- `gpu/d3d12/d3d_draw.cpp:4494` (`send_if_long`), `gpu/d3d12/d3d_draw.cpp:297` (`RX_D3D12_SEND_EVERY`, 256 unset)
- `gpu/d3d12/d3d_internal.h:649` (declaration comment)
- Commits: `64c4587eb` (every 128 draws and a 256 MB bounce ring, 2026-11-17), `34a1d1880` (256, 2026-11-21),
  `97f6ae1b1` (a queue that stops at a wait sends the open list, 2026-11-21), `10e801091` (HOS_AB may flip it)

## Original problem

At the save, each submit's command list went to the GPU only at the submit's end, and the game submits most of a frame at
once: the replay recorded, then the GPU worked, in turn. 41 ms of recording, then 45 ms of GPU work
(`docs/d3d12.md:1161`, `64c4587eb`).

## Explanation

After each op the replay records, the open list goes to the GPU once it holds `RX_D3D12_SEND_EVERY` draws and dispatches,
so the GPU runs a long submit's first part while the rest is recorded. Related rules in §6: the list is also sent at a stop
(a queue waiting for an event), and, with the recorder on, once it holds 12 draws while the GPU is idle
(`RX_D3D12_SEND_IDLE`).

## Rationale

Overlap recording and GPU work. 256 rather than 128 because each list's start was 0.02 to 0.03 ms of GPU idle
(`34a1d1880`).

## Hardware dependency

Measured on Intel Arc B580 (`64c4587eb`, `34a1d1880`). Driver version: to verify for these two commits.

## Limitations

- Each list's end sends the bounce's live copies back (OPT-007, OPT-008), so more lists can cost GPU time: sending for an
  idle GPU without the recorder lost 0.56 % (`docs/d3d12.md:1165`).
- 512 against 256 showed no difference (`34a1d1880`).

## Evidence

- `64c4587eb` (the save): before 11.3 fps; 256 MB ring 11.8; every 128 16.4; every 32 16.3; every 256 16.0. Every 32's
  longest replay run 151 ms (128: 31 ms).
- `34a1d1880` (market, HOS_AB 20 s periods): 256 against 128 frame time -1.3 % (-2.0 to -0.7 %), 27.8 lists a frame against
  38.7, GPU idle between lists 2.53 ms against 2.85.
- Sent at a stop (`docs/d3d12.md:1179`): frame time 26.70 to 26.42 ms (-1.0 %).

## D3D12 equivalent

Adopted: `gpu/d3d12/d3d_draw.cpp:4494`. On Vulkan, commit subjects name "parts of 240 draws" (`347aa6e82`, #1484) and,
later, "parts that end at the game's own pass ends" (`a3565ac5b`, #1763); which rule holds there today, and where: to
verify.

## Class

A

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §6 (Sending, Not sent for an idle GPU, Sent at a stop), §10.1
- Related: OPT-007, OPT-013, OPT-014
