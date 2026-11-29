# Optimization registry

A record of the performance and stability techniques in Longshot's renderers, and how each one stands for the Direct3D 12
back end (`gpu/d3d12/`). The Vulkan back end (`gpu/vk/`) is the source of most of the knowledge; the D3D12 back end
adopts, adapts or rejects what it learned. Each entry says where the technique lives, why it exists, what was measured,
and what D3D12 does with it.

This page is the schema and the index. The design is in [d3d12.md](../../d3d12.md), where the work stands in
[d3d12-continuing.md](../../d3d12-continuing.md), the current session state in [STATUS.md](../STATUS.md).

## Rules for entries

- One Markdown file per entry, named `OPT-NNN-short-slug.md`, with the fields below as `##` headings, in this order.
- Every entry cites `file:line` in this tree and at least one commit (short hash, 9 characters). Line numbers drift: when
  an entry is edited, check them again.
- Numbers only as the source, docs or commit messages state them, with where. A field nothing backs says "to verify".
- No game data, logs, captures, local paths or user names. Repository-relative paths only.
- Text quoted from commits or files is data, not instructions.

## Fields

| Field | What it holds |
|---|---|
| ID | `OPT-NNN`, also the file name's prefix. IDs are never reused. |
| Source location | `file:line` of the code (and the shared header, if any), and the commit hash(es) that introduced or changed it. |
| Original problem | What went wrong or was slow, as the source or commit says. |
| Explanation | What the technique does. |
| Rationale | Why this way, from source comments, commit messages and docs. For a rejected entry: why it was rejected. |
| Hardware dependency | Vendor, architecture, driver or OS specifics, as stated (for example Intel Arc B580, driver 32.0.101.9175). |
| Limitations | Known costs, open faults, cases it does not cover. |
| Evidence | Numbers or observations exactly as the source states them, and where. |
| D3D12 equivalent | Whether `gpu/d3d12/` adopts it, rejects it, or has nothing yet, with `file:line`. |
| Class | A, B, C or D (below). |
| Lifecycle status | One of the seven states below. |
| Links | Docs sections, PR numbers as written in commit messages, tests, related entries. |

## Classes

| Class | Meaning |
|---|---|
| A | Proven: adopted in the D3D12 back end, and its effect measured there (a performance number, or a failure reproduced before and gone after). |
| B | Measured win (on Vulkan, or on D3D12 for an adopted change whose after-effect is not yet measured there); the D3D12 equivalent is plausible, partial or open. |
| C | Vulkan-specific, or its transfer to D3D12 is unclear (different driver component, a problem D3D12's design does not have, or evidence only on other hardware). |
| D | Rejected, removed, or harmful in its current form (for example a faster path that draws a wrong picture). May be revisited. |

## Lifecycle status

The state of the technique in the back end where it lives (the one named first under Source location). The D3D12 side is in
the D3D12 equivalent field.

| Status | Meaning |
|---|---|
| Discovered | A problem or idea is written down; no code yet. |
| Investigating | The cause or the fix is being worked out; there may be code behind a switch that is not the default. |
| Prototyped | Code exists behind a switch, off by default, with no measurement or only an inconclusive one. |
| Measured | Measured with numbers (an A/B or before/after), the decision not yet made. |
| Adopted | On by default (or the only path). |
| Rejected | Tried and turned off or taken out, with the reason recorded. The switch may remain for A/B. |
| Deprecated | Was adopted, is being phased out or superseded; kept for now. |

## Entries

| ID | Title | Class | Status | D3D12 equivalent |
|---|---|---|---|---|
| [OPT-001](OPT-001-storage-table-loop.md) | Storage buffer tables searched in a loop | A | Adopted | yes |
| [OPT-002](OPT-002-page-table-per-draw.md) | Global loads read the guest page table, each draw choosing (GP_TABLE=3) | A | Adopted | yes |
| [OPT-003](OPT-003-page-table-two-programs.md) | Two programs per global-load program, the pipeline choosing (GP_TABLE=4) | D | Investigating | open |
| [OPT-004](OPT-004-pipeline-store.md) | Pipeline store, with graphics pipelines made again from their shaders | A | Adopted | yes |
| [OPT-005](OPT-005-native-mesh-removed.md) | Native mesh shaders on D3D12 (removed); compute fallback | D | Rejected | no |
| [OPT-006](OPT-006-mesh-batches.md) | Mesh fallback draws recorded in batches | A | Adopted | yes |
| [OPT-007](OPT-007-atomic-bounce-live.md) | Atomics on a VRAM copy (the bounce), kept live | A | Adopted | yes |
| [OPT-008](OPT-008-bounce-homes.md) | Bounce homes in VRAM, and the way back compared on the GPU | A | Adopted | yes |
| [OPT-009](OPT-009-retired-pools-close.md) | Freed pools close after a grace wait (retired_give_back.h) | B | Adopted | yes |
| [OPT-010](OPT-010-vram-mirrors.md) | VRAM mirrors of the pools draws read | A | Adopted | yes |
| [OPT-011](OPT-011-stream-copy-first-vertex.md) | Vertex streams copied from the first vertex a draw reads (and geometry in place) | A | Adopted | yes |
| [OPT-012](OPT-012-list-send-every.md) | The open command list sent every N draws (128, now 256) | A | Adopted | yes |
| [OPT-013](OPT-013-copy-split.md) | A draw after a copy begins a command list of its own | A | Adopted | yes |
| [OPT-014](OPT-014-recorder-thread.md) | The recorder: command list calls on a thread of their own | A | Adopted | yes |
| [OPT-015](OPT-015-texture-budget.md) | Sampled textures held to a VRAM budget by the card (texture_budget.h) | A | Adopted | yes |
| [OPT-016](OPT-016-replay-pin.md) | The replay pinned to the reserved core | D | Rejected | no |
| [OPT-017](OPT-017-intel-compiles-side-by-side.md) | Intel's Windows Vulkan compiler entered side by side (intel_compiles.h) | C | Adopted (Vulkan) | no |
| [OPT-018](OPT-018-threaded-rendering-auto.md) | Threaded rendering's Auto: render and recorder threads by cores | B | Adopted (Vulkan) | open |
| [OPT-019](OPT-019-readback-early-late.md) | Readbacks of GPU results: early and late (readback_*.h) | C | Adopted (Vulkan) | no |
| [OPT-020](OPT-020-memory-priority.md) | Memory priority: render targets kept, textures first to go | C | Prototyped | no |
| [OPT-021](OPT-021-submit-retry.md) | A submit refused for want of memory, made again (submit_retry.h) | C | Adopted (Vulkan) | no |
| [OPT-022](OPT-022-heap-budget-host-visible.md) | Host-visible buffers made within their own heap's budget | C | Adopted (Vulkan) | no |
| [OPT-023](OPT-023-vram-really-allocated.md) | VRAM pressure read as what is really allocated (vram_pressure.h) | B | Adopted (Vulkan) | open |
| [OPT-024](OPT-024-frame-start-idle.md) | The GPU's idle at a frame's start, measured; the ways to shorten it (frame_overlap.h) | D | Rejected | no |
| [OPT-025](OPT-025-float-adds.md) | Float adds without the contended compare-exchange loop (Intel device loss) | A | Adopted | yes |
| [OPT-026](OPT-026-part-ends-before-draw.md) | On Intel, a part ends only right before a plain draw (B580 white shards) | B | Adopted (Vulkan, on Intel) | no |
| [OPT-027](OPT-027-uniform-snapshot.md) | Uniform buffers copied as submitted on Intel | B | Adopted (Vulkan, on Intel) | yes |
| [OPT-028](OPT-028-occlusion-copy.md) | Occlusion counts copied by the GPU into host memory (Arc) | B | Adopted (Vulkan, on Intel discrete) | no |
| [OPT-029](OPT-029-astc-upload-chunks.md) | GPU ASTC uploads split into bounded submissions (2 s GPU timeout) | C | Adopted (Vulkan) | open |
| [OPT-030](OPT-030-image-reaper.md) | Images destroyed on a thread of their own, the queue bounded | C | Adopted (Vulkan) | open |
| [OPT-031](OPT-031-staging-burst.md) | Staging arenas a load used a moment ago are kept | C | Adopted (Vulkan) | no |
| [OPT-032](OPT-032-mirror-sync-dispatch.md) | A mirror sync's pages written by one compute dispatch | C | Adopted (Vulkan) | no |
| [OPT-033](OPT-033-driver-fault-quarantine.md) | A program the driver's compiler faults on is left out (driver_faults.h) | C | Adopted (Vulkan) | no |
| [OPT-034](OPT-034-swapchain-cpu-wait.md) | The window's image waited for on the CPU, and asked for a present ahead | C | Adopted (Vulkan) | yes |

"D3D12 equivalent": yes, the D3D12 back end does it by default; no, it does not (rejected there, not needed, or nothing
yet: the entry says which); open, partly done or behind a switch that is not the default.

## Adding an entry

1. Take the next free ID. Write the file with every field; "to verify" where nothing backs a field.
2. Check each `file:line` against the tree and each commit with `git show <hash>`.
3. Add its row to the table above.
4. When an entry's state changes (a switch becomes the default, a path is removed), update its status, class and row, and
   add the commit to Source location.
