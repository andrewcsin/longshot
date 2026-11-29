# OPT-027: Uniform buffers copied as submitted on Intel, not bound where the game keeps them

## ID

OPT-027

## Source location

- `gpu/vk/vk_draw.cpp:4259` (`ub_snapshot_wanted`), `gpu/vk/vk_draw.cpp:4503` (`uniform_range`: the copy and its two
  causes), `gpu/vk/vk_draw.cpp:5457` (every uniform buffer write pushed on Intel Arc)
- `gpu/vk/vk_replay.cpp:2370` (a split submission's uniform updates written by its last part on Intel without mirrors)
- `gpu/vk/device_policy.h:696` (`ub_snapshot` on Intel), `gpu/vk/device_policy.h:697` (`split_ub_flush`); switches
  `RX_VK_UB_SNAPSHOT`, `RX_VK_SPLIT_UBFLUSH`
- Commits: `018a1d2e7` (#2464, Intel without VRAM mirrors, 2026-11-12), `03314722e` (#189, the split's updates,
  2026-11-14), `0cab35486` (#446, every Intel GPU, 2026-11-16)

## Original problem

- Intel iGPUs (no VRAM mirror): a draw's uniform buffers were bound straight into the guest pools, and by the time the GPU ran
  the frame the game had written the next frame's matrices over them. The depth prepass drew the terrain off screen, depth
  stayed far, and the fog pass painted sky over the ground: a white veil over Kokiri Forest (`018a1d2e7`).
- Arc B580: the sky drawn where the ground and Link's treehouse should be, white blocks, objects flickering. The cause found
  since: `bind_descriptors` pushed only the descriptor writes changed since the program's last draw, and some draws then
  read a uniform buffer whose write had been left out as unchanged (`0cab35486`).

## Explanation

On Intel, each uniform buffer a draw reads is copied into the recording's stream as the game submitted it
(`memory_read_as_submitted`) and bound there. A range the GPU writes earlier in the same submission, or in one still on the
GPU, stays bound in place (a guard notes those writes). On Intel Arc every uniform buffer write is pushed with each draw.
On Intel without mirrors a split submission's uniform updates are written by its last part only.

## Rationale

A copy at record time cannot be overwritten by the game's next frame, and on the B580 it sidesteps the delta push the driver
drew wrong with (`0cab35486`, `gpu/vk/vk_draw.cpp:5457`). The snapshot was limited to Intel until the cost elsewhere is
measured (`018a1d2e7`).

## Hardware dependency

Intel only by default: iGPUs from `018a1d2e7`, Arc discrete from `0cab35486` (B580, driver 32.0.101.9154). Other GPUs
without mirrors (AMD APUs, Steam Deck, GCN) keep it off.

## Limitations

- With the snapshot on, a parallel replay (`RX_VK_PARALLEL`) records each command buffer on the replay thread
  (`0cab35486`).
- What tells the uniform-buffer writes the B580 needs pushed from the banks it does not is not known
  (`gpu/vk/vk_draw.cpp:5457`).

## Evidence

- `0cab35486` (Arc B580, 101.9154, Kokiri Forest, 2048x1152, six alternated runs): 69.4 fps and 9.4 ms of GPU time a frame
  with the snapshot off (and the sky over the ground), 78.9 fps and 6.9 ms with it on.
- `03314722e` (Meteor Lake iGPU, 101.9175): fps and GPU time within the run-to-run spread; the change is for the white
  blocks and flashes.

## D3D12 equivalent

Yes, by design: a draw copies its stages' constant buffers into the upload ring as far as each stage reads them
(`gpu/d3d12/d3d_draw.cpp:1167` `cbuf_used`, `docs/d3d12.md:704`), and a copy is reused within the list only while nothing
wrote over the range (`gpu/d3d12/d3d_draw.cpp:1323` `cbuf_copy_slot`). The D3D12 back end binds constant buffer views
through tables rather than pushing descriptor deltas. The D3D12 copies were measured as a replay-cost matter in Zora's River
and the market (`docs/d3d12.md:716` onward), not as the fix for this picture fault.

## Class

B

## Lifecycle status

Adopted (Vulkan, on Intel)

## Links

- Vulkan PRs #2464, #189, #446; issue #320
- Tests: `tests/test_ub_snapshot_default.py`, `tests/test_ub_snapshot_gpu_writes.py`, `tests/test_split_ub_flush.py`
- Related: OPT-010 (VRAM mirrors), OPT-026 (where parts end)
