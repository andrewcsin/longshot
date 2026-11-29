# OPT-018: Threaded rendering's Auto: render thread and recorder thread by physical cores

## ID

OPT-018

## Source location

- `gpu/vk/threaded_rendering.h:1` (the rule and its measurements), `gpu/vk/threaded_rendering.h:74` (`kAutoEnabled`)
- Commits: `82886e89b` (#588, render thread, 2026-11-14), `ff9a43f9f` (#1664, tiers by physical cores), `a3565ac5b` (#1763,
  threads rewritten), `964599d20` (#2232, recorder from 4 cores), `1b0a17a82` (#2334, recorder alone on 6+ core
  non-mirrored and integrated GPUs, 2026-11-23)

## Original problem

Before the tiers, Auto was both threads from 12 logical processors and off below, which left CPUs of 6 to 11 cores without
SMT serial and counted a 4-core, 8-thread CPU (a Steam Deck) as 8 (`gpu/vk/threaded_rendering.h:32`).

## Explanation

Auto counts the physical cores the process may run on (its affinity mask, SMT siblings once). From 4 cores (`kAutoCores`)
it runs the render thread (the replay on a thread of its own, the game a frame ahead) and the recorder thread; below, off.
Where buffer-pool mirrors are absent (integrated GPUs, or `RX_VK_MIRROR=0`) the render thread stays off and the recorder
thread runs alone from 6 cores (`kAutoRecorderOnlyCores`). Off wherever the mode is unsafe (capture off, low spec, frame
dump, benchmark replay).

## Rationale

Measured tiers, then re-measured after the thread rewrite (`gpu/vk/threaded_rendering.h:22` to `:48`). The recorder thread
was taken out once and brought back because without it AMD drivers fell 16-25 % behind main in the market's densest view
(`gpu/vk/threaded_rendering.h:50`).

## Hardware dependency

CPU core count and affinity; GPU type (mirrors present or not). Measurements in the header are on a Ryzen 9 9950X3D held to
N cores and a Ryzen 7 5700X3D with an RX 9070 XT; none on Intel Arc in the header.

## Limitations

- Still open with Auto on: the game's large GPU-written tables (Hyrule Field's culling tables) can be read a frame old
  behind the game (`gpu/vk/threaded_rendering.h:72`).
- Known recorder costs: woken 20-25 times a frame; its short sleeps let an i7-9700K's clock control slow every core
  (Kokiri Forest 15 fps against 48); spinning cost a Ryzen 9 7900X 3-11 % (`gpu/vk/threaded_rendering.h:53`).
- Real 4-core CPUs and the Steam Deck are still to be measured (`gpu/vk/threaded_rendering.h:47`).

## Evidence

- 18 Nov table (`gpu/vk/threaded_rendering.h:22`): 6 cores, serial 67.4 / 68.4 fps against both threads 72.9 / 72.4; 4
  cores, render thread alone best (67.6 / 67.9).
- 22 Nov re-measure (`gpu/vk/threaded_rendering.h:41`): 4 cores 8 threads, render thread alone 64.6 fps (p99 23.1 ms)
  against both 78.7 fps (p99 18.6 ms); 4 cores 4 threads 78.7 against 89.2 fps.
- On D3D12's side, beside Vulkan: Vulkan's render thread was worth about a tenth (45.1 fps on the submitting thread
  against 49.6) (`docs/d3d12.md` §10.1, "Beside the Vulkan back end").

## D3D12 equivalent

Partial. The recorder thread is adopted (OPT-014). There is no render thread: the D3D12 back end answers the host's render
thread option with 0 (`gpu/d3d12/d3d_options.cpp:93`; `gpu/d3d12/d3d_options.cpp:4`), and its "Threaded rendering" row
shows and does nothing (`docs/d3d12.md:67`). The signal's replay runs on the back end's watcher thread instead
(`docs/d3d12.md` §6, "The signal's replay on the back end's thread"). A render thread on D3D12: open.

## Class

B

## Lifecycle status

Adopted (Vulkan)

## Links

- Vulkan PRs #588, #1664, #1763, #2232, #2334
- Test: `tests/test_threaded_rendering.py`
- Related: OPT-014, OPT-016
