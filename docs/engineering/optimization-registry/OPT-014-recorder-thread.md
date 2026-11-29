# OPT-014: The recorder: command list calls made on a thread of their own

## ID

OPT-014

## Source location

- `gpu/d3d12/d3d_recorder.h:1` (design comment), `gpu/d3d12/d3d_recorder.cpp:686` (`RX_D3D12_RECORDER`, on unless `=0`)
- `gpu/d3d12/recorder_proxy.py` (generates the command list proxy)
- Vulkan counterpart: `gpu/vk/vk_recorder.h:1` (`RX_VK_RECORDER`)
- Commits: `1f7ef7ce8` (recorder, off, 2026-11-23), `09b84d8d4` (on by default, 2026-11-23), `d8aaa757a` and `12a921b12`
  (view-ordering fixes), `d27f21989` (list memo, 2026-11-25); Vulkan: `1648aa616`, `b6d8189c2`

## Original problem

In the market a third of the replay watcher's time not waiting was the driver's, about 5 ms a frame: constant buffer views,
descriptor copies, `SetPipelineState`, the draws, list resets, `Close` and `ExecuteCommandLists` (`1f7ef7ce8`,
`docs/d3d12.md:1257`).

## Explanation

Command list calls and descriptor writes are packed into a 16 MB ring and made in turn on a recorder thread. Each list slot
gets a proxy `ID3D12GraphicsCommandList6` that packs its calls and copies the arrays they point at. Resets, `Close`,
`ExecuteCommandLists` and the fence `Signal` are packets too. The recorder is settled at the present, before XeSS records
on the list, around captures, and before the page table points at a just-written view.

## Rationale

Run the driver's CPU work beside the replay, as the Vulkan back end's recorder does (`1f7ef7ce8`).

## Hardware dependency

Measured on Intel Arc B580, driver 32.0.101.9175 (`docs/d3d12.md:1289`). Driver name in the profile: `igd12um64xe2.dll`.

## Limitations

- Ordering hazards: a crash (one run in seven) when a mirror's view slot was reused before its new view was made; fixed by
  settling before the page table points at a view and by the twin waiting for lists in flight (`docs/d3d12.md` §6, "The
  crash it had"; `d8aaa757a`, `12a921b12`).
- `RX_D3D12_SEND_IDLE`'s idle test reads the value taken, not the one signaled: "Not right yet with it on"
  (`docs/d3d12.md` §6).
- After it, the frame waits for the GPU, so later replay savings mostly wait too (`docs/d3d12.md:1289`).

## Evidence

From `1f7ef7ce8` and `docs/d3d12.md:1289` (market walk, 2560x1440, HOS_AB): frame time 16.96 to 15.47 ms (-8.75 %, 95 %
interval -9.15 to -8.33 %), 59.0 to 64.6 fps, p99 20.1 to 18.1 ms; replay a frame 15.45 to 10.85 ms; wait for the GPU 1.54
to 4.55 ms. About 95,000 calls a frame in 5.7 ms of the recorder's own time.

## D3D12 equivalent

Adopted, on by default: `gpu/d3d12/d3d_recorder.cpp:686`.

## Class

A

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §6 (The recorder), §4.3 (list memo)
- Tests: `tests/test_d3d12_recorder.py`, `tests/test_d3d12_page_views_made.py`, `tests/test_d3d12_list_memo.py`
- Related: OPT-018 (Vulkan's Threaded rendering tiers), OPT-012
