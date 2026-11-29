# OPT-020: Memory priority: render targets kept in VRAM, textures first to go

## ID

OPT-020

## Source location

- `gpu/vk/memory_priority.h:1` (the rule and its evidence), `gpu/vk/memory_priority.h:49` (`parse`: unset off; `1` gives
  render targets 1, textures 0.25)
- `gpu/vk/switches.def:678` (`RX_VK_MEMORY_PRIORITY`, an attempt, off)
- Commit: `ff013db9d` (#560, 2026-11-17)

## Original problem

When the card runs short of memory (other programs hold VRAM, or the card is small for what is loaded) the system moves part
of the game's device memory out of VRAM, and it chooses what goes (`gpu/vk/memory_priority.h:1`). In the test for the
change, the frame rate fell from 85 to 90 fps to 27, then under 9, in the same scene (`ff013db9d`).

## Explanation

With `VK_EXT_memory_priority`, each allocation gets a priority from 0 to 1 ("may be more likely to stay in device-local
memory", the extension's words; a driver may ignore it). The rule: render targets highest, sampled textures lowest, the
rest at the default 0.5.

## Rationale

Render targets are written and read every frame; textures are the largest part and the one the texture cache already lets
go of first (`gpu/vk/memory_priority.h:1`).

## Hardware dependency

Measured only on an RTX 4090 on NVIDIA 621.24, Windows 11 (`gpu/vk/memory_priority.h:1`, `ff013db9d`). Whether Intel's or
AMD's drivers honour the priority: to verify.

## Limitations

- Off by default because no small card has run it yet (`gpu/vk/memory_priority.h:1`).
- From one run each: 0.5,0.25 did as well as 1,0.25, and raising the render targets alone (1,0.5) lost its gain within 90 s
  and ended slower than unset.
- Memory allocated outside VMA (sparse texture chunks, guest imports) keeps the driver's 0.5 (`ff013db9d`).

## Evidence

From `ff013db9d` (RTX 4090, Hyrule Field, other processes filling VRAM): with about 0.5 GiB out, a frame took 16.5 to
21.6 ms with the switch on against 30.6 and 33.6 ms unset; with about 1.3 GiB out, 24 to 29 ms against 109 ms and more;
nothing short, 7.2 to 7.9 ms either way. The commit notes these are from an earlier build, not the merged head.

## D3D12 equivalent

Nothing yet: no residency priority call in `gpu/d3d12/` (searched for `SetResidencyPriority`, `MakeResident`, "residency").
D3D12's own texture budget (OPT-015) and the B580's 12 GB are the current guard. Whether a D3D12 residency priority would
help on the B580: to verify.

## Class

C

## Lifecycle status

Prototyped

## Links

- Vulkan PR #560; issues named there: #586, #130, #441
- Test: `tests/test_memory_priority.py`
- Related: OPT-015
