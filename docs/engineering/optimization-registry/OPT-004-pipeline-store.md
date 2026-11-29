# OPT-004: Pipeline store, with graphics pipelines made again from their shaders

## ID

OPT-004

## Source location

- `gpu/d3d12/d3d_pipestore.cpp:1` (header comment: the file, key, stamp, switches), `gpu/d3d12/d3d_pipestore.cpp:28`
  (`kFormat`), `gpu/d3d12/d3d_pipestore.cpp:159` (`RX_D3D12_NO_PIPELINE_STORE`), `gpu/d3d12/d3d_pipestore.cpp:161`
  (`RX_D3D12_PIPELINE_STORE_MB`, 4096)
- `gpu/d3d12/d3d_draw.cpp:3290` (`make_pipeline`: from the blob when the store has one), `gpu/d3d12/d3d_draw.cpp:3179`
  (`remake_later`), `gpu/d3d12/d3d_draw.cpp:4211` (`pipes_remade`)
- `gpu/d3d12/d3d_jobs.cpp:122` (`job_push_idle`, the idle lane)
- Vulkan counterpart: `VkPipelineCache` in `vk_draw.cpp` and `gpu/vk/pipeline_cache_file.h` (`docs/d3d12.md:43`)
- Commit: `15e31065c` (2026-11-21)

## Original problem

Intel's driver keeps its compiled shaders in its own cache, which stops at 512 MB; past it, a pipeline an earlier run made
is compiled again. A 12-minute session on the B580 made 6,557 pipelines in 179 s of the workers' time, many 5 to 10 s
each, the longest 10.3 s (`docs/d3d12.md:444`, `15e31065c`).

## Explanation

The store keeps the driver's blob (`GetCachedBlob`) of each pipeline the workers make in `cache/longshot_d3d12_pipelines.bin`,
under a key of every field of the description and the bytes its pointers point to. A pipeline with a blob is made from it
(`CachedPSO`). The file is stamped with adapter, driver, root signatures and layout; another stamp starts empty. Because
a graphics pipeline made from a blob draws slower on the B580, each such pipeline is made again from its shaders on the
workers' idle lane (only while no job is queued, two at a time, lowest priority) and swapped in at a present. Draws use the
blob's pipeline until then and never wait. Compute pipelines from blobs run as fast and are kept.

## Rationale

No draw waits for a pipeline an earlier run made (`15e31065c`). `ID3D12PipelineLibrary` was not used: it is serialized
and written whole and held in memory whole (34.4 MB for 400 pipelines) for 0.03 ms a pipeline less
(`docs/d3d12.md:468`).

## Hardware dependency

The blob slowdown was measured on the Arc B580, driver 32.0.101.9175 (`docs/d3d12.md:470`). The remake applies on every
adapter in the code; whether other vendors need it: to verify.

## Limitations

- The store's frames run slower for a moment until the remakes are in place.
- A pipeline Intel's own cache dropped is compiled on the idle lane for seconds while draws use the blob's.
- Off with `RX_D3D12_DEBUG` (GPU-based validation patches shaders). One Longshot at a time (`<file>.lock`).
- File capped at 4096 MB by default.

## Evidence

From `docs/d3d12.md:470` to `docs/d3d12.md:492` and commit `15e31065c` (B580, driver 32.0.101.9175):

- Blob slowdown: scene pass 4.32 ms with the store's pipelines, 3.08 ms without; remade from same-run blobs 4.67 ms;
  blobs taken 45 s later 4.98 ms.
- Creation: first creation 0.1 to 0.3 ms, again 0.02 to 0.04 ms, from blob 0.03 ms, from a library 0.00 ms. Second run
  made 937 pipelines from the store in 0.28 s (first run 837 graphics and 145 compute in 4.4 s).
- Timing runs at the save: no store 42.7 fps, 20.65 ms GPU, scene pass 3.08 ms; blobs kept 39.7 fps, 22.51 ms, 4.32 ms;
  remade (default) 42.7 fps, 20.63 ms, 3.04 ms. The third run remade 680 pipelines in 29 ms of idle-lane time.

## D3D12 equivalent

Adopted (D3D12-specific design): `gpu/d3d12/d3d_pipestore.cpp`, `gpu/d3d12/d3d_draw.cpp:3179`.

## Class

A

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §3.7 (The pipeline store), §3.6 (Workers)
- Tests: `tests/test_d3d12_pipeline_store.py`, `tests/test_d3d12_workers.py`
- Related: OPT-017 (Vulkan's Intel compile gate; D3D12 workers compile side by side)
