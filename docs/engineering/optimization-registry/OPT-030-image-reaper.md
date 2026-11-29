# OPT-030: Images destroyed on a thread of their own, the queue bounded and given back near the allowance

## ID

OPT-030

## Source location

- `gpu/vk/vk_vma.cpp:336` (why, the cap, the pressure path), `gpu/vk/vk_vma.cpp:427` (`destroy_image_later`),
  `gpu/vk/vk_vma.cpp:477` (`reap_now`: frees on the asking thread, counts only what goes back to the driver)
- `gpu/vk/mem_account.h:25` (the budget arbiter; the queue is its pool `reaper`)
- `gpu/vk/switches.def:810` (`RX_VK_REAPER`, kill switch, on)
- Commits: `afc4d1ad0` (#792, the reaper thread, 2026-11-20), `2c107e73b` (#1914, the cap and the pressure path, 2026-11-20)

## Original problem

On NVIDIA's Windows driver a `vmaDestroyImage` is a kernel call of a millisecond and more, and `texture_frame` made them on the
render thread, many in one present when the camera turned: 2.4 ms of each frame over 25 ms there, against 0.1 ms of the
others (`gpu/vk/vk_vma.cpp:336`). Moved to a thread, the queue then had no bound and no answer to VRAM pressure (`2c107e73b`).

## Explanation

Images the renderer lets go of (dead textures, trimmed render-target pool images), with their views, buffer and memory, are
handed to a reaper thread and destroyed there, never while the textures' compaction has a pass open. Past an 8th of the
driver's VRAM allowance (128 MB to 1 GB) an image is destroyed where it was handed over. Near the allowance the memory arbiter
asks the queue first, and `reap_now` frees it on the asking thread, counting only dedicated allocations (a share of a VMA
block freed gives nothing back to the driver).

## Rationale

Take kernel-call frees off the render thread; keep the queue from holding VRAM the card needs (`2c107e73b`). The first cap (a
32nd of the allowance) was reached at every arrival in Hyrule Field on an RTX 3080 and sent 199 to 657 frees back to the
render thread, hence the 8th (`2c107e73b`).

## Hardware dependency

The cost is NVIDIA's Windows driver's (`gpu/vk/vk_vma.cpp:336`); tested on an RTX 3080, NVIDIA 621.14 (evidence: RTX 3080,
not Intel). What an image destroy costs on Intel's driver: to verify.

## Limitations

- In the game runs no compaction pass ran, even at a simulated 3 GB card; the pressure path and the rule around passes are
  checked by `tests/test_image_reaper_threads.py`, not by runs (`2c107e73b`).
- The in-game runs were on the first cap, not the merged one (`2c107e73b`).

## Evidence

- `gpu/vk/vk_vma.cpp:336` (from #792's measurement as cited there, NVIDIA Windows, not Intel): image destroys 2.4 ms of
  each frame over 25 ms when the camera turned, against 0.1 ms of the others.
- `2c107e73b` (RTX 3080, 6 runs interleaved against `RX_VK_REAPER=0`): no device loss; at the arrival in Hyrule Field the
  queue held 436-444 images and 255 MB (361 at a simulated 3 GB).

## D3D12 equivalent

Open, partly by other means. The D3D12 back end places sampled textures of 8 MB or less in 64 MB heaps, so a texture made or
let go is no kernel allocation; a range let go is given back once the GPU passed the list (`gpu/d3d12/d3d_texture.cpp:1021`
`tex_place`, `gpu/d3d12/d3d_texture.cpp:1047` `tex_heaps_trim`; `docs/d3d12.md:1603`). Its retire thread runs work once the
GPU passed a fence value (`gpu/d3d12/d3d_replay.cpp:960` `retirer`, `gpu/d3d12/d3d_replay.cpp:1184` `retire_add`). Which
thread releases committed resources (larger textures, render targets), and what a release costs on the B580: to verify.

## Class

C

## Lifecycle status

Adopted (Vulkan)

## Links

- `docs/dev/reference/architecture.md` Memory budget (the pool `reaper`)
- Vulkan PRs #792, #1914
- Tests: `tests/test_image_reaper.py`, `tests/test_image_reaper_threads.py`
- Related: OPT-021 (a refused submit frees the reaper's queue), OPT-009 (D3D12's freed pools close after a grace wait)
