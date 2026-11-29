# OPT-019: Readbacks of GPU results: early (per part) and late (by rule)

## ID

OPT-019

## Source location

- `gpu/vk/readback_early.h:1` (`RX_VK_READBACK_EARLY` and `RX_VK_LATE_DEFER`: rules and measurements),
  `gpu/vk/readback_early.h:32` (`choose`)
- `gpu/vk/readback_late.h:1` (`RX_VK_READBACK_LATE`: which reads skip their wait)
- `gpu/vk/device_policy.h:715` (`readback_late_newest` on handhelds)
- Commits: `ba700f580` (#238, late readbacks, opt-in, 2026-11-14), `1b2e75558` (#977, early reads, on without VRAM
  mirrors, 2026-11-16), `a3565ac5b` (#1763, threads rewritten)

## Original problem

On the Steam Deck the game kept waiting for GPU results the GPU had already computed: a read of the culling camera block
waited for the whole 22-26 ms batch of GPU work it came in, not for the part that wrote it (`1b2e75558`). Two 0x3980-byte
ranges were 40 to 45 % of the readback wait on a Steam Deck (`gpu/vk/readback_late.h:1`).

## Explanation

- **Early:** a CPU read of GPU results written in place waits for the part of the submission its last writer was recorded
  in, not the whole submission. On by default where the buffer pools have no VRAM mirror (integrated GPUs); never with the
  render thread.
- **Late:** reads named by a rule (a range of exactly a given size, or one whose writer is the newest submission) are read
  without waiting, getting the newest write-back already made. Unset: the culling camera block's 0x3980 bytes on every PC,
  plus `newest` on handhelds.

## Rationale

The game reads the camera block right after submitting the work that fills it, so on the console it cannot count on that
work being done either (`gpu/vk/readback_late.h:1`). The exposure meter is not a late rule: read late, it is the white
flashes the wait is there for.

## Hardware dependency

Integrated GPUs and handhelds (Steam Deck, AMD APUs, Intel iGPUs): early reads are off where pools have VRAM mirrors
(discrete cards), where they had nothing to do ("0 reads on an RTX 3090", `gpu/vk/readback_early.h:1`).

## Limitations

- An exposure check is still to come: the game, let go at its writer's part, writing memory a later part still reads in
  place (`gpu/vk/readback_early.h:1`).
- Not measured with the render thread; off with it.
- Hyrule Field's culling tables are not shown safe to read late (`gpu/vk/readback_late.h:1`).

## Evidence

- Early (`gpu/vk/readback_early.h:1`): Steam Deck OLED, Kokiri Forest at handheld settings 15.70 to 20.73 fps, Hyrule Field
  at 1280x800 14.98 to 18.47; an RX 580 without mirrors +10 to 24 %; the byte probe found no read different from main's
  wait.
- Late (`gpu/vk/readback_late.h:1`): Steam Deck OLED readback wait 2.4 ms on a heavy view and 4.5 to 4.9 in Hyrule Field
  with no rule; `newest` alone 0.01 ms (24 to 30 fps on the heavy view), `3980` alone 1.6 ms (25 fps).

## D3D12 equivalent

Nothing yet, and no direct counterpart: D3D12 opens the guest pools in place, GPU writes stay in place and "nothing waits
for the GPU to learn what it wrote" (`docs/d3d12.md:1064`); its performance report counts the texture readback and late
memory waits as 0 by design (`docs/d3d12.md:96`). `docs/d3d12.md:955` (the plan) still says "Write-back: as on Vulkan";
whether any D3D12 readback path waits on a whole submission: to verify. The bounce's live copies go back at list ends
(OPT-007), which is the nearest D3D12 analogue of a readback wait.

## Class

C

## Lifecycle status

Adopted (Vulkan; early reads on by default only without VRAM mirrors)

## Links

- Vulkan PRs #238, #977, #1763
- Tests: `tests/test_late_defer.py`
- Related: OPT-007, OPT-010
