# OPT-028: Occlusion counts copied by the GPU into host memory, not asked of the driver one by one (Arc)

## ID

OPT-028

## Source location

- `gpu/vk/vk_replay.cpp:636` (the rule, the cost and the numbers), `gpu/vk/vk_replay.cpp:647` (`occ_copy_wanted`),
  `gpu/vk/vk_replay.cpp:836` (`occ_collect` reads the copies), `gpu/vk/vk_replay.cpp:931` (`occ_copy_part`)
- `gpu/vk/device_policy.h:512` (`occ_copy`), `gpu/vk/device_policy.h:710` (Intel's Windows driver on a discrete GPU)
- `gpu/vk/switches.def:742` (`RX_VK_OCC_COPY`)
- Commit: `aa95d35f3` (#761, 2026-11-15)

## Original problem

In Castle Town's market the game waits on the CPU, not the GPU. On an Arc B580 about a quarter of the render thread's time
went into reading the occlusion counts (the GPU's real counts the game uses to leave out hidden objects): Intel's Windows
driver took about 3.4 µs for each count asked with `vkGetQueryPoolResults`, and the replay asked about 2,000 a frame: 7.4 ms
of a 28.8 ms frame (`aa95d35f3`). The time grew with the queries read, not with the calls (`gpu/vk/vk_replay.cpp:636`).

## Explanation

At the end of each recording the GPU copies the results of the occlusion queries that recording ran into a host-cached,
coherent buffer (`vkCmdCopyQueryPoolResults`, after the recording's end barrier, through the recorder). The harvest reads
them as plain memory; a count is taken only once both its availability word and its value are written. A query the copy
found not done is read from the pool once its submission is done, as before.

## Rationale

Plain memory reads cost next to nothing against a driver call per query. The copies cost GPU time, so they are on by default
only where measured: Intel's Windows driver on a discrete GPU. An iGPU, mostly held back by the GPU, or a driver whose pool
reads cost less, may lose by them (`gpu/vk/vk_replay.cpp:636`).

## Hardware dependency

Intel Arc discrete on Windows, measured on the B580 with driver 32.0.101.9154 (`aa95d35f3`). Off without coherent host
memory.

## Limitations

- About 2 ms more GPU time a frame in the market (about 1,400 queries) (`gpu/vk/vk_replay.cpp:636`).
- The render thread's submits take 4 ms more a frame with the copies while its other jobs drop (`aa95d35f3`).
- A count is written after its report 2.2 recordings late on average, against 0.6 (`aa95d35f3`).

## Evidence

`aa95d35f3` (Arc B580, 101.9154, Windows 11, Castle Town's market at its entrance, 1280x720, three interleaved pairs):
34.8 fps to 45.8 (+32 %), 1 % low 22.7 to 25.3 fps, median frame time 27.59 to 20.41 ms, the render thread 28.80 to
21.86 ms a frame, the counts' reads 7.43 to 0.11 ms a frame, GPU time 10.2 to 12.2 ms. The picture is the same.

## D3D12 equivalent

Nothing yet, because the D3D12 back end runs no occlusion queries: every samples-passed count is written as 4096,
everything visible (`gpu/d3d12/d3d_replay.cpp:206`, `gpu/d3d12/d3d_replay.cpp:213`). If real counts are added, the D3D12
counterpart of this copy is `ResolveQueryData` into a readback buffer at a list's end (the recorder already packs that call:
`gpu/d3d12/d3d_recorder.cpp:510`), and per-query reads from the CPU are what to avoid. What the game loses with every
object counted visible (GPU time on hidden objects): to verify.

## Class

B

## Lifecycle status

Adopted (Vulkan, on Intel discrete)

## Links

- `docs/development.md`'s `RX_VK_OCC_COPY` (named in `aa95d35f3`)
- Vulkan PR #761; issue #122 (the GPU's real counts)
- Test: `tests/test_vk_occlusion_queries.py`
- Related: OPT-019 (readbacks)
