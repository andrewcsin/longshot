# OPT-026: On Intel, a submission's part ends only right before a plain draw (Arc B580 white shards)

## ID

OPT-026

## Source location

- `gpu/vk/vk_replay.cpp:2299` (the cause and the numbers), `gpu/vk/vk_replay.cpp:2313` (`part_ends_before_draw`),
  `gpu/vk/vk_replay.cpp:2350` (`maybe_split` asks for the end), `gpu/vk/vk_replay.cpp:1762` (`replay` makes it at the next
  plain draw)
- `gpu/vk/device_policy.h:682` (`split_before_draw` on Intel); switch `RX_VK_SPLIT_BEFORE_DRAW`
- Where a part ends otherwise: `gpu/vk/vk_replay.cpp:2317` (at the game's own pass ends from 120 draws, 512 at most)
- Commits: `82cee56ee` (#443, 2026-11-15), `a3565ac5b` (#1763, parts at the game's pass ends)

## Original problem

On an Arc B580 (Windows, driver 32.0.101.9154) Kokiri Forest and Hyrule Field showed white shards (exploded triangles) for
single frames while walking, in about 2 to 4 % of the frames. They appeared exactly when a command buffer began with mesh
draws: every plain draw after them in that command buffer was drawn wrong. With 120-draw parts the cut fell among the depth
pre-pass's mesh draws, or on the culling dispatch before them, in about 2 % of frames (`82cee56ee`).

## Explanation

When a long submission is cut into parts, the cut is deferred to just before the next plain draw (one with a vertex stage),
so no part begins with a mesh draw or a dispatch. A submission's own first recording still begins as the game began it.

## Rationale

The fault looks like the driver's, not the calls': a forced cut after the pass's first mesh draw showed it in 333 of 335
frames; leaving out only the new part's leading mesh draws, 0 of 324. Ruled out: a race with the part before (the GPU waited
for after each part: 317 of 319), state the replay keeps (all state sent again before every draw: 319 of 328), the uniform
data, the stream, and the validation layer named nothing (`82cee56ee`, `gpu/vk/vk_replay.cpp:2299`). The change avoids the
pattern; it does not fix a cause.

## Hardware dependency

Intel Arc B580, Windows, driver 32.0.101.9154, native mesh shaders. On by default on every Intel GPU. An Arc iGPU (Core
Ultra 9 185H, 101.9175) never showed the fault and showed no difference (`82cee56ee`). Arc A-series and Mesa not tested.

## Limitations

- A part can run past its count until a plain draw comes; a run of mesh draws or dispatches with no plain draw is not cut.
- A plain draw that `draw()` then leaves out still begins the part (`gpu/vk/vk_replay.cpp:2310`).
- Whether issue #397 (missing faces on an Arc A750) is the same fault is not known (`82cee56ee`).

## Evidence

`82cee56ee` (Arc B580, 101.9154, Windows 11, Kokiri Forest, a recorded 30 s walk, three alternated runs each): frames with
shards 40 of 1,121 with the switch off, 0 of 1,101 on; fps medians 51.7 and 48.2 off, 54.6 and 49.9 on (same both ways).
`RX_VK_CHUNK=100000` (no parts) was also clean, at 26-41 fps against 54-59.

## D3D12 equivalent

Nothing yet, and the pattern may not arise: the D3D12 back end has no native mesh draws (OPT-005: the compute fallback, its
dispatches, a copy of the arguments, then the draw), and it sends the open list after an op once it holds 256 draws and
dispatches (`gpu/d3d12/d3d_draw.cpp:4494` `send_if_long`), so a list can begin with dispatches. A related B580 driver fault
was found on D3D12: a draw recorded after a copy in the same list faulted, so such a draw begins a list of its own
(`gpu/d3d12/d3d_draw.cpp:3040` `copy_split`, OPT-013); the mesh fallback's draws after their copy never faulted
(`docs/d3d12.md:1200`). Whether a D3D12 list that begins with dispatches draws wrong on the B580: to verify.

## Class

B

## Lifecycle status

Adopted (Vulkan, on Intel)

## Links

- Vulkan PRs #443, #1763; issue #397
- Test: `tests/test_split_before_draw.py`
- Related: OPT-012 (D3D12's list sent every N draws), OPT-013 (copy split, the D3D12 B580 fault), OPT-005 (native mesh
  removed on D3D12)
