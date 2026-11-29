# OPT-034: The window's image waited for on the CPU, never on the GPU queue, and asked for a present ahead

## ID

OPT-034

## Source location

- `gpu/vk/vk_replay.cpp:6649` (`image_free`: the acquire's fence waited for on the CPU), `gpu/vk/vk_replay.cpp:6668`
  (`held_image_drop`), `gpu/vk/vk_replay.cpp:6683` (`acquire_fence_ready`), `gpu/vk/vk_replay.cpp:6740` (`present_image`)
- `gpu/vk/vk_replay.cpp:7175` (`acquire_ahead_wanted`), `gpu/vk/vk_replay.cpp:7191` (`acquire_ahead`: on the presenter
  thread right after its present)
- `gpu/vk/device_policy.h:534` (`acquire_ahead`, why and the numbers), `gpu/vk/device_policy.h:716` (on with every driver);
  `gpu/vk/switches.def:400` (`RX_VK_ACQUIRE_AHEAD`)
- Commits: `7f880b33f` (#1458, the CPU wait, 2026-11-17), `12bd87e08` (#1574, acquire ahead, 2026-11-20)

## Original problem

- The copy into the swapchain image waited on the GPU for the acquire's semaphore, on the same queue as all the game's work.
  AMD's Windows driver returns from `vkAcquireNextImageKHR` at once and leaves the wait to that semaphore; with the full
  screen window behind another one the system gave the image back late or never, every later submission waited behind the
  copy, and the game ended with "the GPU hung: no submission finished in 30 s" (`7f880b33f`).
- With the wait on the CPU, AMD's driver in a window made the render thread's presents take 2.3-2.7 ms of every frame, most
  of it that wait (`12bd87e08`).

## Explanation

The acquire signals a fence, not a semaphore; the CPU waits for it before any work for the image is recorded, and the copy's
submit has no wait semaphore. An image not free within 250 ms is held: the frame is not shown, the game goes on. Since
`12bd87e08` the next image is asked for on the presenter thread right after each present, so the wait overlaps the next
frame's work. Never with frame generation or V-Sync On (FIFO).

## Rationale

No submission may wait for the presentation engine, so a hidden window cannot stop the game's GPU work (`7f880b33f`).
Drivers that wait inside the acquire itself (NVIDIA's, Mesa's) get a timeout of 0 there, so asking ahead never holds the
presenter (`gpu/vk/device_policy.h:534`).

## Hardware dependency

The hang and the 2.3-2.7 ms wait are AMD's Windows driver's (RX 9070 XT, 26.11.2). Asking ahead is on with every driver; NVIDIA
and Intel on Windows were not measured with it (`12bd87e08`, Still to test) (evidence: RX 9070 XT and RTX 3090, not
Intel).

## Limitations

- Not with frame generation or FIFO (both keep `7f880b33f`'s order).
- The Test Farm runs headless and cannot test the switch (`12bd87e08`).

## Evidence

`12bd87e08` (RX 9070 XT, AMD 26.11.2, 1280x720 window, uncapped, 3 pairs, not Intel): 78.49 to 84.69 fps (+7.9 %), p99 18.40
to 16.93 ms, the render thread's presents 0.23-0.24 ms a frame; an RTX 3090 on Linux +3.8 % by median
(`gpu/vk/device_policy.h:534`). `7f880b33f`: no measurement for the fix itself (the bug does not occur on NVIDIA); game-free
test `tests/test_present_image_free.py`.

## D3D12 equivalent

Yes, by DXGI's design: the flip-model swap chain has no acquire semaphore for a queue to wait on, and the D3D12 back end
waits on the CPU for the swap chain's frame latency waitable object (at most `RX_D3D12_FRAME_LATENCY` frames, 2 by default;
1000 ms at most) before a present (`gpu/d3d12/d3d_present.cpp:215`, `gpu/d3d12/d3d_present.cpp:497`), not with XeLL's
pacing on. Whether that wait overlaps the next frame's replay or holds the presenting thread on the B580, and what it costs
a frame: to verify.

## Class

C

## Lifecycle status

Adopted (Vulkan)

## Links

- Vulkan PRs #1458, #1574, #1763 (the presenter thread on every PC); issues #1376, #316, #1355, #1391, #1429
- Tests: `tests/test_present_image_free.py`, `tests/test_present_acquire_ahead.py`
- Related: OPT-024 (the frame pipeline)
