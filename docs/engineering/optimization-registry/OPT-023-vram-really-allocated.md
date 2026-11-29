# OPT-023: VRAM pressure read as what is really allocated, not the driver's count (vram_pressure.h)

## ID

OPT-023

## Source location

- Shared rule: `gpu/vk/vram_pressure.h:1`, `gpu/vk/vram_pressure.h:12` (`allocated`: the driver's count less the free space
  inside VMA's blocks), `gpu/vk/vram_pressure.h:23` (`shadows_go`: past 95 % really allocated or a 99 % count),
  `gpu/vk/vram_pressure.h:35` (`shadow_fits`: under 90 % really allocated and a 97 % count with the new shadow)
- Vulkan: `gpu/vk/vk_memory.cpp:6935` (`shadow_fits` asked), `gpu/vk/vk_memory.cpp:6966` (`shadows_go` asked)
- `gpu/vk/switches.def:1055` (`RX_VK_SHADOW_RAW`, the count alone, gone since 2026-11-16)
- Commits: `23738b623` (2026-11-10, the rule), `ecb6e9ad2` (2026-11-10, review of #1637: the textures' own lines)

## Original problem

The write-back diff's shadows (272-448 MB, a second copy that lets a write-back copy only what changed) were given back when
the driver's count passed 95 % of the allowance and made again only under 85 %. On a 12 GB card the texture cache fills VRAM
to 93-98 % within minutes, much of it free space inside VMA's blocks that evicting textures does not give back. So the
shadows went and never returned, and every write-back was a whole copy for the rest of the session (`23738b623`).

## Explanation

Both rules read "really allocated": the driver's count less the free bytes inside VMA's blocks (a destroyed resource's memory
stays in its block, and the driver counts the block whole). Shadows go past 95 % really allocated, or past a 99 % count. One
is made only where, with it, really allocated stays at or under 90 % and the count at or under 97 %: the texture budget's own
lines, so a shadow (over 32 MB, an allocation of its own) is never what starts textures being evicted
(`gpu/vk/vram_pressure.h:16`, `gpu/vk/vram_pressure.h:28`).

## Rationale

The count alone passes 95 % whenever the texture cache is full; the texture budget's 90 % rule already read what is really
allocated (`23738b623`). The make-again lines are a few points under the give-back lines so a shadow that goes at 99 % does
not come straight back at 98 % and go again (five to seven times in a five-minute run with the first lines, `ecb6e9ad2`).
A step lower (96 %/89 %) left the shadows missing (`ecb6e9ad2`).

## Hardware dependency

Vendor-neutral rule. Measured on an RTX 4070 SUPER with the allowance held to 9.8 GB, and 10.2-10.5 GB allowed with other
programs open (evidence: RTX 4070 SUPER, not Intel).

## Limitations

- In all runs the 97 % rule squeezed the texture budget; with a full cache the count sits at 95-98 % for minutes and the
  shadows' lines "decide little in that state" (`ecb6e9ad2`).
- A test cap on the allowance stood for other programs (`23738b623`).

## Evidence

- `23738b623` (RTX 4070 SUPER, Hyrule Field walk, 2560x1440 DLAA, 9.8 GB allowed, two runs each, not Intel): by the count,
  59.5 and 59.3 fps, 3 and 7 windows under 55 fps, replay 8.20 and 8.61 ms a frame, GPU 11.24 and 11.47 ms, 0 MB of shadows
  at the end; this change 59.8 and 59.9 fps, 1 and 2 windows, 7.44 and 7.41 ms, 10.14 and 10.06 ms, 384 MB.
- `23738b623`: losing the shadows in a repeating scene (older code) took the replay's frame from 8.15 to 10.64 ms and the
  GPU's from 9.99 to 12.49 ms.
- `ecb6e9ad2` (10.2-10.5 GB allowed): 97/90 lines, 50.1 and 57.1 fps, shadows missing in 7 of 105 and 10 of 120 windows;
  96/89, 48.1 and 54.5 fps, 27 of 101 and 9 of 114.

## D3D12 equivalent

Open (the principle, not the shadows). The D3D12 back end has no write-back and so no shadows, but its texture budget reads
the same thing: against the driver's allowance it leaves out the free bytes the texture heaps' compaction gives back
(`gpu/d3d12/d3d_texture.cpp:1072` `tex_heaps_returnable`, `gpu/d3d12/d3d_texture.cpp:2493`; `docs/d3d12.md:1629`). Measured
on the B580 for the compaction as a whole, not for the accounting alone (`docs/d3d12.md:1617`, OPT-015).

## Class

B

## Lifecycle status

Adopted (Vulkan)

## Links

- Vulkan PR #1637 (named in `ecb6e9ad2`)
- Test: `tests/test_vram_pressure.py`
- Related: OPT-015 (texture budget, whose 90 % and 97 % lines these follow), OPT-020 (memory priority)
