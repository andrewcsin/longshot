# OPT-022: Host-visible buffers made within their own heap's budget

## ID

OPT-022

## Source location

- `gpu/vk/vk_vma.cpp:619` (the comment), `gpu/vk/vk_vma.cpp:627` (`create_buffer`: first with
  `VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT`, then as before)
- `gpu/vk/switches.def:432` (`RX_VK_BUFFER_BUDGET`, kill switch, on)
- Commit: `4c423ca30` (#2081, 2026-11-21; fixes #1879)

## Original problem

VMA put host-visible buffers the GPU reads (the staging arenas, STORAGE for the ASTC decoder) in DEVICE_LOCAL |
HOST_VISIBLE memory without checking that heap's budget. On a card without resizable BAR, or an AMD APU on Windows, that is a
second device-local heap of 256 MB (the BAR window). The VRAM allowance sums the device-local heaps, so no rule saw that one
heap fill: on a Legion Go (8 GB UMA) a save load's staging took it to 252-277 MB of the 243 MB the driver allows, while VRAM
as a whole stood at 1.9 of 7.8 GB, and the driver refused every submit after (`gpu/vk/vk_vma.cpp:619`,
`docs/dev/reference/architecture.md:377`).

## Explanation

A host-visible buffer is first made with VMA told to stay within the heaps' budgets, so when the preferred heap is full VMA
takes the next memory type the buffer can use (system memory, the same RAM on an APU). Where no heap has room it is made as
before. Device-only buffers and `create_buffer_cached` are unchanged (`4c423ca30`).

## Rationale

The total allowance on UMA was right; one heap's budget was what went wrong (`4c423ca30`). Placement falls back only while
that heap is past its budget, where the driver would otherwise page or refuse.

## Hardware dependency

Matters where a small DEVICE_LOCAL | HOST_VISIBLE heap exists: cards without resizable BAR, AMD APUs on Windows. Seen on
AMD's Windows driver (Legion Go, Radeon 780M). With resizable BAR (the RTX 3090 it was tested on) placement does not change
(`4c423ca30`). No Intel evidence.

## Limitations

- A dGPU with resizable BAR close to its VRAM budget may stage through system memory, slightly slower for the GPU to read
  (`4c423ca30`, Risks).
- Not measured on the failing hardware at merge time: "not measured yet" (`4c423ca30`, Measurements).

## Evidence

From #1879's logs as quoted in `4c423ca30` (AMD APU, not Intel): `heap 2 (device): 55 blocks 252 MB ... used 252 of 243 MB`
next to `VRAM: 1877 MB used of 7782 MB allowed`. The game-free test (`tests/test_submit_oom.py`) puts a 16 MB staging arena
with heap 2 at 236 of 243 MB and expects it elsewhere.

## D3D12 equivalent

Nothing yet. The D3D12 back end puts its storage ring, its optional VRAM upload ring and the VRAM mirrors in
`D3D12_HEAP_TYPE_GPU_UPLOAD` (resizable BAR) when the device supports it (`gpu/d3d12/d3d_draw.cpp:607`,
`gpu/d3d12/d3d_draw.cpp:623`, `gpu/d3d12/d3d_draw.cpp:2527`), and reads `DXGI_MEMORY_SEGMENT_GROUP_LOCAL` and
`NON_LOCAL` budgets (`gpu/d3d12/d3d_present.cpp:622`); no per-heap budget check before placing a GPU upload heap
resource was found. Without resizable BAR the storage buffers read 0 (`gpu/d3d12/d3d_draw.cpp:618`). Whether the B580 under
D3D12 has a BAR window smaller than VRAM in any configuration: to verify.

## Class

C

## Lifecycle status

Adopted (Vulkan)

## Links

- `docs/dev/reference/architecture.md` "Each heap's budget" (line 375)
- Vulkan PR #2081; issues #1879, #1878, #947, #668
- Related: OPT-021 (the refused submit this caused), OPT-010 (VRAM mirrors, which D3D12 keeps in the GPU upload heap)
