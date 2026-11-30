# D3D12 benchmark records

Append-only records of the Direct3D 12 back end measured against the Vulkan back end on the development PC, written by
`scripts/d3d12_bench.py` ([the skill](../../../.claude/skills/d3d12-bench/SKILL.md)). Each comparison is two files, never
changed after they are written:

- `<series>-<scene>.json`: everything below;
- `<series>-<scene>.md`: the short table to read and quote.

A series is named `<date>-<time>-<commit>` unless given another name, one comparison per scene. A new measurement is a
new series: a record is never overwritten or edited (the script refuses an existing name). A wrong record stays, and the
one after it says why. No game files, logs, captures or screenshots go here: numbers, versions and menu texts.

## Method

`dev.py ab --env RX_D3D12=1 --allow renderer` on one runtime: side A the Vulkan back end, side B the Direct3D 12 back
end, the same game folder and caches, each run a job of the PC's queue in timing mode, interleaved A, B, A, B, warmed up
until no frame waits for a pipeline, measured from the frame trace (`RX_VK_FRAME_TRACE`), which both back ends write.
Before each measured comparison, one unrecorded warm-up comparison. The rows the Direct3D 12 back end does not apply are
pinned for both sides to the value it draws as (`NEUTRAL` in the script). The rows one back end alone shows (Sharpness
and the Window scaling filter on Vulkan, Intel XeLL on D3D12: `ONE_SIDED`) go to `dev.py ab` as `--allow`, and Sharpness
is checked from the pinned options file. D3D12's GPU timers are off unless `--gpu-times` (they cost that side alone).
The script refuses to start while another process uses the GPU's 3D engine.

## The JSON record (schema 1)

| Field | What |
|---|---|
| `series`, `written_utc`, `schema` | The series' name, when the record was written |
| `commit` | The commit that ran (`git rev-parse HEAD`; the tree had no uncommitted changes) |
| `backends` | `{"A": "vulkan", "B": "d3d12"}` |
| `build` | The runtime's name and the size and SHA-256 prefix of its `longshot_d3d12.dll` and `longshot_vk.dll` |
| `gpu`, `system`, `window` | The GPU and driver as the log names them, the OS, the swapchain's size |
| `settings`, `switches` | Every menu row's text and every switch set, as the first run reported them |
| `scene`, `scene_about`, `seconds`, `warmup_s`, `runs_per_side` | Where and how long |
| `profile` | `full` (a series) or `quick` (`--quick`: one scene, 1 or 2 runs a side, no baseline) |
| `method` | The comparison as `dev.py ab` ran it, with the order of the runs |
| `runs[]` | Each run: side, back end, fps, median and p99 frame time, 1 % low, frames, cold frames, warm, noisy; `cpu` the medians over the measured window of the frame trace's `game_ms`, `render_ms`, `main_cpu_ms`, `main_blocked_ms`, `wait_gpu_ms`, `gpu_wait_ms`, `pace_ms`; `d3d12` its own (`replay_ms`, `replay_cpu_ms`, `present_ms`, `send_ms`); `vram` from the log where it names it |
| `sides` | Per back end: fps, median and p99 frame time and 1 % low as median, min, max and spread (%), and the CPU columns' medians |
| `verdict`, `problems`, `ab_exit` | `dev.py ab`'s verdict, what failed or differed, its exit status |
| `equivalence` | The rows D3D12 does not apply: per row its values per side, whether equal and at the neutral value, where the source says so; the Upscaler's value; `ok` false when any is not |

## Records

None yet.
