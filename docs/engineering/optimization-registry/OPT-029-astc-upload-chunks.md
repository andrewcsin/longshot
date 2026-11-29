# OPT-029: GPU ASTC uploads split into bounded submissions, under Windows' 2 s GPU timeout

## ID

OPT-029

## Source location

- `gpu/vk/vk_texture.cpp:747` (why), `gpu/vk/vk_texture.cpp:1421` (`astc_chunk_texels`: 16 million decoded texels by
  default), `gpu/vk/vk_texture.cpp:1489` (`upload_astc_gpu` reads it)
- `gpu/vk/vk_replay.cpp:8616` (`replay_flush_upload`: end, submit, wait on the fence, reset, begin again)
- `gpu/vk/switches.def:407` (`RX_VK_ASTC_CHUNK_MPX`), `gpu/vk/switches.def:408` (`RX_VK_ASTC_CPU`, now a kill switch)
- Commit: `d12ddf69b` (#1833, 2026-11-20; fixes #1040)

## Original problem

Large GPU ASTC texture-array uploads packed nearly 2,000 compute dispatches into one queue submission (Kokiri Forest's two
1365x1365 x90 terrain arrays: about 223 million decoded texels), past Windows' ~2 s WDDM timeout, and the device was lost on
many integrated GPUs and handheld APUs. The earlier answer, routing listed chips to CPU decode, traded the resets for ~15 s
area-entry freezes and about four times the texture memory (`d12ddf69b`).

## Explanation

`upload_astc_gpu` counts the decoded texels it records (with a 64K-texel floor a dispatch for mip tails) and, before passing
`RX_VK_ASTC_CHUNK_MPX` million, flushes the upload command buffer: submits it, waits for its fence, resets the pool and
begins again, rebinding the decoder's pipeline and descriptors. The per-chip CPU-decode list was dropped.

## Rationale

16 million texels a chunk is about 125 ms a submit on a Radeon 860M, well under the ~2 s limit without too many fence round
trips: 18 submits and 2.23 s in all for Kokiri (`d12ddf69b`).

## Hardware dependency

Windows' TDR (2 s by default) on slow GPUs: measured on a Radeon 860M (AMD iGPU, Adrenalin 26.10.1) (evidence: Radeon 860M,
not Intel). The same TDR mechanism is the likely one in the Intel Meteor Lake float-add device losses (OPT-025, `7ec25fd1c`).

## Limitations

- Each chunk waits for the GPU on the CPU (a fence round trip a chunk).
- Other AMD iGPUs and discrete cards were Test Farm requests at merge (`d12ddf69b`).

## Evidence

`d12ddf69b` (Radeon 860M, 6 GB UMA, Windows 11, three interleaved pairs, not Intel): Kokiri terrain upload 15,239 ms to
2,228 ms; Zora's Domain load 11.33 s to 5.16 s; peak VRAM 7,888 MB to 3,702 MB; peak decoded ASTC 5,416 MB to 1,474 MB;
Kokiri first-visit fps 28.16 to 44.35; steady fps elsewhere within the spread; 0 device losses.

## D3D12 equivalent

Partly, by other means. The D3D12 back end decodes ASTC on the GPU too (`gpu/d3d12/d3d_texture.cpp:1427` `upload_astc`):
a texture's storage goes through the upload ring a run of layers at a time (`kAstcRunBytes`, 32 MB:
`gpu/d3d12/d3d_internal.h:170`) and is decoded level by level on the open list (`gpu/d3d12/d3d_texture.cpp:1475`,
`docs/d3d12.md:1470`). It has no texel budget a list. Whether its decode dispatches count toward `RX_D3D12_SEND_EVERY` (so a
load's decodes are spread over lists), and how long the longest list runs on the GPU at an area's load on the B580: to
verify. What is measured there is the replay thread's longest hold in a 5 s window, 0.39 s after the save loaded with GPU
decode (`docs/d3d12.md:1483`), not GPU time.

## Class

C

## Lifecycle status

Adopted (Vulkan)

## Links

- Vulkan PR #1833; issues #1040, #1730, #1114, #1559
- Test: `tests/test_astc_upload_chunking.py`
- Related: OPT-025 (another TDR-length dispatch), OPT-015 (texture budget, which CPU decode overflowed)
