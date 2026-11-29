# OPT-005: Native mesh shaders on D3D12 (removed); mesh programs via Eden's compute fallback

## ID

OPT-005

## Source location

- `gpu/d3d12/d3d_draw.cpp:5721` (mesh draws: Eden's compute fallback), `gpu/d3d12/d3d_draw.cpp:18` (module comment)
- Vulkan counterpart: `gpu/vk/mesh_mode.h:1` (Automatic: native mesh shaders where the GPU has them, the fallback where
  not; `RX_VK_MESH_SHADERS`)
- Commits: `3c2f27856` (fallback, 2026-11-17), `e44d91f01` (native path behind `RX_D3D12_MESH_NATIVE`, off, 2026-11-18),
  `98a4da127` (native path removed, 2026-11-28), `31dc8ef20` (docs), `07081ec6b` (recompiler HLSL mesh profile removed)

## Original problem

Mesa's `spirv_to_dxil` has no mesh or task stage (`docs/d3d12.md:18`), so D3D12 draws mesh programs through the compute
fallback. The fallback is the largest part of D3D12's gap to Vulkan: 1.6 ms of GPU time a frame at the save and 5 to
7 ms in the field and the forest, where Vulkan uses native mesh shaders (`docs/d3d12-continuing.md` §3 item 1).

## Explanation

The removed native route translated a mesh program's task and mesh stages to D3D12 amplification and mesh shaders through
SPIRV-Cross (HLSL) and DXC, with the fragment stage staying Mesa's (`e44d91f01`). Today every mesh program runs as compute
dispatches that write records, drawn by a generated vertex stage with an indirect draw (`docs/d3d12.md:1324`).

## Rationale

Removed before review (`docs/d3d12-continuing.md:56`): two more vendored libraries for about 0.3 ms a frame in one run.
At introduction, 4 of 49 mesh programs translated natively and the first native indirect draw hung the GPU (`e44d91f01`).

## Hardware dependency

Intel Arc B580, driver 32.0.101.9175, OS build 29704 (`e44d91f01`). Requires mesh shader tier 1 and DXC.

## Limitations

- Native and fallback positions are not bit-equal: every draw of one culled list must take one route, or the depth test
  fails between them (`docs/d3d12-continuing.md:57`).
- 16 mesh programs did not translate (a warp built in divergent control flow) (`docs/d3d12-continuing.md` §3 item 1).
- At introduction, of 45 programs that fell back: 40 stopped at an `OpAccessChain` with an undefined operand, 3 at a warp
  operation in divergent control flow, 2 at SPIRV-Cross's lack of variable pointers in HLSL (`e44d91f01`).

## Evidence

- Fallback cost (`docs/d3d12.md:1328`): Zora's River, 176 mesh draws a frame took 13.2 ms of 26.6 ms GPU time; market
  (2026-11-19) 48 mesh draws, 3.0 ms of 24.4 ms.
- Native path: "about 0.3 ms a frame in one run" (`docs/d3d12-continuing.md:56`); GPU hang on first native indirect draw
  (`e44d91f01`).

## D3D12 equivalent

Rejected and removed (`98a4da127`). The compute fallback is the only mesh path (`gpu/d3d12/d3d_draw.cpp:5721`); mesh
batches (OPT-006) reduce its cost. The fallback's GPU time is listed as the top open item.

## Class

D

## Lifecycle status

Rejected

## Links

- `docs/d3d12.md` §7 (Mesh path), §3.2 (SPIRV-Cross and DXC measured as a shader route)
- `docs/d3d12-continuing.md` §3, item 1
- Related: OPT-006
