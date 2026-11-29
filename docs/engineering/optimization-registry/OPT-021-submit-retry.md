# OPT-021: A submit the driver refuses for want of memory, made again (submit_retry.h)

## ID

OPT-021

## Source location

- Shared rule: `gpu/vk/submit_retry.h:1` (why), `gpu/vk/submit_retry.h:12` (`kTries` = 3), `gpu/vk/submit_retry.h:15`
  (`refused_for_memory`: -1 or -2), `gpu/vk/submit_retry.h:20` (`submit`)
- Vulkan: `gpu/vk/vk_replay.cpp:110` (`submit_retry_on`), `gpu/vk/vk_replay.cpp:129` (`submit_give_back`),
  `gpu/vk/vk_replay.cpp:141` (`submit_or_retry`, every `vkQueueSubmit2` of the replay); `gpu/vk/vk_texture.cpp:409`
  (`memory_refused`: the next present frees the idle staging arenas and the image reaper's queue)
- Switches: `gpu/vk/switches.def:864` (`RX_VK_SUBMIT_RETRY`, kill switch, on), `gpu/vk/switches.def:879`
  (`RX_VK_TEST_SUBMIT_REFUSE`, diag)
- Commit: `4c423ca30` (#2081, 2026-11-21; fixes #1879)

## Original problem

On AMD APUs and handhelds on Windows (a Legion Go, Radeon 780M, 8 GB UMA) the screen went black with the sound going on
after a save load or at the Deku Tree's entrance. The log ended in repeated `vk: submit N failed (-2)`
(VK_ERROR_OUT_OF_DEVICE_MEMORY). The replay logged each refusal and dropped the work: the frame's work never ran, and the
next submit's signal covered its timeline value, so the picture did not recover (`gpu/vk/submit_retry.h:1`, `4c423ca30`).
The refusals came from one heap over its own budget (OPT-022).

## Explanation

Every replay submit goes through `submit_or_retry`. On VK_ERROR_OUT_OF_DEVICE_MEMORY or VK_ERROR_OUT_OF_HOST_MEMORY it
waits for the GPU's earlier work (`vkQueueWaitIdle`, under the queue's lock the caller holds), flags the next present to free
the idle staging arenas and the reaper's queue, and submits the same `VkSubmitInfo2` again, three tries in all. Nothing is
destroyed under the queue's lock.

## Rationale

The Vulkan spec leaves a refused submit's command buffers, fence and semaphores unchanged, so the same submit may be made
again (`gpu/vk/submit_retry.h:2`). A hitch where there was a dropped frame; destroying under the queue's lock could deadlock
with the recorder, whose part submit waits for that lock (`gpu/vk/vk_replay.cpp:125` onward, `4c423ca30`).

## Hardware dependency

Seen on AMD's Windows driver on 8 GB UMA APUs (Legion Go, ROG Ally; Adrenalin 25.30.44 named in `4c423ca30`). The retry
path itself runs on any GPU (with `RX_VK_TEST_SUBMIT_REFUSE`). No Intel evidence.

## Limitations

- A refusal now costs a GPU idle wait under the queue's lock (`4c423ca30`, Risks).
- VK_ERROR_DEVICE_LOST (-4) and GPU-hang reports are a different failure and not covered (`4c423ca30`).
- Not measured on the hardware that failed at merge time; the Test Farm requests were open (`4c423ca30`).

## Evidence

`4c423ca30` (Linux, RTX 3090, not Intel, with `RX_VK_TEST_SUBMIT_REFUSE=200` over a memory tour): "the refused submit was
taken on try 2" 16 times, no `failed (-2)`, no crash or device loss. The bug's own evidence is from #1879's logs (AMD APU,
not Intel): `submit 7687 / 78536 / 109249 / 194971 failed (-2)` after new staging arenas were made. Game-free test:
`tests/test_submit_oom.py`.

## D3D12 equivalent

Nothing yet, and no direct counterpart: `ExecuteCommandLists` returns nothing, so D3D12 has no refused submit to make
again; running out of memory there shows at resource creation or as a removed device (`gpu/d3d12/d3d_device.cpp:88` reads
`GetDeviceRemovedReason`; `docs/d3d12.md:1318`, reported with DRED, then the game exits). Whether the B580's D3D12 driver
removes the device under memory pressure where the Vulkan one would refuse a submit: to verify.

## Class

C

## Lifecycle status

Adopted (Vulkan)

## Links

- `docs/dev/reference/architecture.md` "Each heap's budget" (line 375)
- Vulkan PR #2081; issues #1879, #1878, #947, #668
- Test: `tests/test_submit_oom.py`
- Related: OPT-022 (the heap budget that was the cause), OPT-030 (the reaper's queue it frees), OPT-031 (the staging arenas)
