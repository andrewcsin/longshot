# OPT-024: The GPU's idle at a frame's start, measured, and the ways tried to shorten it (frame_overlap.h)

## ID

OPT-024

## Source location

- `gpu/vk/frame_overlap.h:1` (what is measured and why), `gpu/vk/frame_overlap.h:15` (the early frame wait, removed),
  `gpu/vk/frame_overlap.h:38` (`Frames`), `gpu/vk/frame_overlap.h:69` (`gap`: idle and uploads between two recordings),
  `gpu/vk/frame_overlap.h:85` (frame ahead: what a part took that came with the CPU's signal)
- `docs/dev/reference/architecture.md:236` (The frame pipeline), `docs/dev/reference/architecture.md:274` (What does not
  shorten the frame)
- `gpu/vk/switches.def:565` (`RX_VK_FRAME_GATE`, a test, off)
- Commits: `347aa6e82` (#1484, 2026-11-17: the measurement, the frame-pipeline doc, the tries removed), `a3565ac5b` (#1763,
  threads rewritten), `068fb8ebe` (#1802, the doc moved into architecture.md)

## Original problem

The game waits once a frame, with no timeout, for the fence of the previous frame's present, and only then signals that the
next frame's data is written. So the render thread gets a frame only once the GPU has finished the one before, and the GPU
has nothing to do until the new frame's first part is recorded: 2.4 ms of a 14.8 ms frame on an RTX 3090 in Kokiri Forest
(`gpu/vk/frame_overlap.h:5`).

## Explanation

Counters, always on: each recording's GPU gap before it, split into idle and its upload command buffer, by its place in the
frame (`vk: frame overlap` lines); whether each recording reads or writes the game's memory at the GPU's time; and how many of
a frame's parts took nothing that came with the CPU's signal (`vk: frame ahead`). The techniques tried against the idle are
recorded as not kept.

## Rationale

To find out whether the frame-start idle can be given back before building anything for it. The answer recorded: "The GPU
idles at the start of each frame while the render thread records, and this is a property of the design, not something to
tune away"; the way to a shorter frame is recording the geometry passes faster (`docs/dev/reference/architecture.md:276`).

## Hardware dependency

The game's frame wait is the game's own, on every GPU. The numbers are from an RTX 3090 on Linux (evidence: RTX 3090, not
Intel).

## Limitations

What was rejected, with the reason (`docs/dev/reference/architecture.md:279` onward; `347aa6e82`):
- **The game's frame wait answered early** (`RX_VK_FRAME_WAIT_EARLY`, removed): no ceiling. A frame's last game recording
  both reads and writes the game's memory, so the only earlier answer is two frames ahead; that gained 11 to 15 % on Windows
  in closed PR 916 and made shadows flicker.
- **Short first parts** (three of 48 draws): the lead idle fell from 2.4 to 1.5 ms and the idle moved to mid-frame; fps flat.
- **Recording ahead of the signal**: the game writes per-frame data just before every signal, so a first part is never final
  early.
- **Lifting the frame gate with the presenter thread**: 3 to 5 %, but jobs replayed before the signal drew the lit scene
  black. Two presents ahead, the presenter thread alone, early and late readbacks: no change.

## Evidence

`347aa6e82` (RTX 3090, NVIDIA 620.70, Linux, 2560x1440, Kokiri Forest, not Intel): a frame ~15 ms with 11.0 ms of GPU time;
lead idle + uploads 2.43 ms with parts of 240, 1.35 + 0.16 with three short first parts; the GPU idle about 3.5 ms of a 15 ms
frame. After a frame's last recording that reads or writes the game's memory comes only its present's recording and 0.00 ms
of GPU time (`gpu/vk/frame_overlap.h:15`).

## D3D12 equivalent

The D3D12 back end measures the same idle with `RX_D3D12_GPU_TIMES` (the GPU's idle between lists) and has shortened its
mid-frame part, not the frame-start part: lists sent every 256 draws, at a queue's stop, and for an idle GPU with the
recorder (`docs/d3d12.md:1165`, OPT-012). It replays the signal's work on its own watcher thread so the game's signalling
thread goes on (`docs/d3d12.md:1223`). No early answer to the game's frame wait was tried there. Whether the B580's
frame-start idle under D3D12 is the same share: to verify.

## Class

D

## Lifecycle status

Rejected (the techniques tried against the frame-start idle; the measurement is adopted)

## Links

- `docs/dev/reference/architecture.md` The frame pipeline, What does not shorten the frame, What the log counts
- Vulkan PRs #1484, #1763, #1802; #916 (named in `347aa6e82`; the doc calls 916 the closed pull request for two frames
  ahead)
- Test: `tests/test_frame_overlap.py`
- Related: OPT-012 (D3D12 lists sent every N), OPT-014 (recorder thread), OPT-019 (readbacks)
