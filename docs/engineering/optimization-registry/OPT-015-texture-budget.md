# OPT-015: Sampled textures held to a VRAM budget by the card (texture_budget.h)

## ID

OPT-015

## Source location

- Shared rule: `gpu/vk/texture_budget.h:1`, `gpu/vk/texture_budget.h:27` (`dedicated_bytes`)
- D3D12: `gpu/d3d12/d3d_texture.cpp:27` (includes the header), `gpu/d3d12/d3d_texture.cpp:2437` (the rule's comment),
  `gpu/d3d12/d3d_texture.cpp:2475` (`RX_D3D12_TEXTURE_BUDGET_MB`)
- Commits: `511e9b03a` (Vulkan, #735, budgets by card), `a2d345f43` (Vulkan, #1559), `ac5059a5a` (D3D12, 2026-11-18)
- Added 2026-11-29: `gpu/vk/texture_budget.h:28` (under 12 GB of RAM on a card past 6.75 GB: 45 % or 70 % of the allowance,
  at most 6 GB), `gpu/vk/texture_budget.h:42` (`integrated_bytes`: an integrated GPU's share, 8 GB cap when ASTC is decoded on
  the CPU); `gpu/vk/vram_compact.h:119` (`floor_within`: the texture floors give way past the allowance), commit
  `8941d01b4` (Vulkan, #2082, 2026-11-21)

## Original problem

- D3D12: sampled textures were never let go. After the teleport to Zora's River the process held 17 GB of VRAM on the
  12 GB B580 (the driver allowed 10.8 GB): the driver paged and the game ran at 12-15 fps (`docs/d3d12.md:1443`). The code
  comment adds that the device was lost in a draw (`gpu/d3d12/d3d_texture.cpp:2437`).
- Vulkan: a share of the allowance alone could not fit every card; for example 5.1 GB on an 8 GB card had the driver page
  VRAM out (an RTX 3060 Ti at 14 fps) (`gpu/vk/texture_budget.h:1` onward).

## Explanation

The budget is set by the card's memory: 7/12 of it, or all but 5 GB where that is more, at most 11 GB, at most 2.2 GB on
small cards, at most 75 % of the driver's allowance at first look (7 GB on a 12 GB card). Past the budget, or past 90 % of
what the driver allows, the textures unused longest go, down to 15/16 of the budget, once the GPU has run the frame that
last took them. Textures the GPU copied into, and render targets, stay.

## Rationale

The same rule for every card, by card size rather than allowance, so the size is the same on Windows and Linux
(`gpu/vk/texture_budget.h:1` onward). D3D12 reuses it as is (`docs/d3d12.md:1446`).

## Hardware dependency

By card size. The D3D12 measurement is on the 12 GB Arc B580 (`docs/d3d12.md:1443`).

## Limitations

- Unused-time thresholds disagree between the doc and the code comment: the doc says 120 presents (30 past 95 % of the
  allowance) (`docs/d3d12.md:1448`); the comment says 4 s (1 s past 95 %) (`gpu/d3d12/d3d_texture.cpp:2437`). Which is
  current: to verify.
- A texture let go is made and uploaded again when a draw takes it (24 were made again on the measured route).
- (added 2026-11-29) D3D12 calls only `dedicated_bytes` (`gpu/d3d12/d3d_texture.cpp:2476`), so the integrated-GPU rule
  (`gpu/vk/texture_budget.h:42`) applies on Vulkan only.
- (added 2026-11-29) On Vulkan, cards allowed under 8 GB keep a texture floor (1800 MB, up to half the allowance with the
  dynamic floor) that no rule cut below; past the allowance that left the driver paging (a GTX 1060 6 GB at 6128 of 5231 MB
  allowed, Hyrule Field 31 to 14 fps until a restart). Since `8941d01b4` the floors hold only within the allowance
  (`gpu/vk/vram_compact.h:119`). D3D12 has no such floor (no `texture_min_floor` or `floor_within` in `gpu/d3d12/`).

## Evidence

`docs/d3d12.md:1443` and `ac5059a5a`: unbounded, Zora's River took 17 GB and ran at 12-15 fps; with the budget about
9.3 GB and 21-31 fps (3 GB of textures let go, 24 of them made again).

Added 2026-11-29, Vulkan only:
- `511e9b03a` (#735) introduced the rule with "Tested on: none (not run)"; it gave each card the size its Auto preset tier
  had given it (for example 8 GB: 4.8 GB before, 4.67 GB after; 12 GB: 7.5 GB before, 7 GB after; 24 GB: 6 GB before, 11 GB
  after), and gave 8 GB cards 2 GB of mirrors instead of 1 GB.
- `a2d345f43` (#1559, Radeon 860M, 32 GB RAM, ASTC decoded on the CPU; evidence: AMD iGPU, not Intel): with the 4,096 MB
  integrated budget about 3,060 textures were evicted across 20 events and the Kokiri revisit ran at 18.39 fps; with the
  8,192 MB cap 0 evictions, +43.9 % Kokiri first-visit fps and +91.4 % on the revisit (35.20 fps).
- `8941d01b4` (#2082): the GTX 1060 6 GB case above, from issue #939's logs (evidence: NVIDIA, not Intel).

## D3D12 equivalent

Adopted, sharing the header: `gpu/d3d12/d3d_texture.cpp:27`.

## Class

A

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §8.1 (Texture budget)
- Vulkan PRs #735, #1559, #2082; issues #939, #1040 (named in those commits)
- Test: `tests/test_texture_budget.py`; `tests/test_vram_compact.py` (the floors)
- Related: OPT-020 (memory priority, another way to keep VRAM for what matters), OPT-023 (what is really allocated, the
  90 % line's measure), OPT-029 (GPU ASTC decode, whose CPU fallback overflowed the integrated budget)
