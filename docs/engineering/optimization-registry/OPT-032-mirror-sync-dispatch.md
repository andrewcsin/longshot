# OPT-032: A mirror sync's pages written by one compute dispatch, not one copy region each

## ID

OPT-032

## Source location

- `gpu/vk/vk_memory.cpp:1491` (the rule), `gpu/vk/vk_memory.cpp:1493` (`msync_pass_on`), `gpu/vk/vk_memory.cpp:4354`
  (`msync_pass_add`, `msync_pass_flush`), `gpu/vk/vk_memory.cpp:5059` (`mirror_sync` hands its runs to the pass)
- `gpu/vk/switches.def:720` (`RX_VK_MSYNC_PASS`, kill switch, on)
- Commit: `b8f3d5477` (#326, 2026-11-17)

## Original problem

Every frame, before the GPU draws, the Vulkan back end brings the VRAM mirrors of the game's pools up to date with what the
game just wrote. In Hyrule Field that is about 1,250 small pieces a frame, which the GPU read from system memory as one copy
region after another (`b8f3d5477`).

## Explanation

A mirror sync's runs of pages from the captures become the write-back diff's chunks, and one dispatch of its shader
(`wb_diff.comp`) writes them where the copy regions were recorded, in the upload command buffer. The chunk tables live in a
ring of 16 host-visible 256 KB blocks, each table on cache atoms of its own (the memory need not be coherent). Where the
pipeline is not made or a run is not whole words, the copies are recorded as before.

## Rationale

Many small copy regions from system memory cost GPU time a region; one dispatch over a table does not (`b8f3d5477`). With
sparse mirrors the fill now ends with a full barrier so a sync in the same uploads cannot overtake its copies.

## Hardware dependency

Where the pools have VRAM mirrors (discrete cards). Measured on an RTX 5080, driver 610.88, Windows 11 (evidence: RTX 5080,
not Intel). An RX 5600 XT tester saw no gain in the one comparable area; an RTX 4050 Laptop's screening was mixed
(`b8f3d5477`). On Intel GPUs, with `RX_VK_PARALLEL`, the syncs keep a dispatch each (`b8f3d5477`).

## Limitations

- About 31 dispatches a frame in Hyrule Field with the serial replay; up to 4 MB of host-visible memory; the chunks are built
  on the CPU where the regions were (`b8f3d5477`).
- Not measured on AMD, Intel or Linux at merge (`b8f3d5477`).

## Evidence

`b8f3d5477` (RTX 5080, Hyrule Field standing still, 2560x1440 DLAA, three interleaved runs a side, not Intel): the syncs' GPU
time 1.40 to 0.69 ms a frame (two profiled runs a side); fps 79.65 to 83.06 (+4.3 %); median frame time 12.495 to 11.975 ms;
with `RX_VK_MSYNC_PASS=0` 79.83 fps, the same as main.

## D3D12 equivalent

Rejected by design: the D3D12 back end keeps its VRAM mirrors in the GPU upload heap (resizable BAR), so the CPU writes the
pages the game wrote into the copies itself, with no copy, barrier or command list of the GPU's
(`gpu/d3d12/d3d_draw.cpp:4554` `homes_collected`, `docs/d3d12.md:1047`). On the B580 the mirrors were measured on against off
(`docs/d3d12.md:1044`, OPT-010). What the CPU's writes into write-combined BAR memory cost the replay thread there: to verify.

## Class

C

## Lifecycle status

Adopted (Vulkan)

## Links

- Vulkan PR #326; issues #549, #813
- Test: `tests/test_msync_pass.py`
- Related: OPT-010 (VRAM mirrors), OPT-023 (the write-back shadows the same shader serves)
