---
name: d3d12-bench
description: Measure the Direct3D 12 back end against the Vulkan back end in the game on this PC - fps, frame time, CPU and GPU-wait time, VRAM - as a recorded series in docs/engineering/benchmarks/. Use when asked for a D3D12 baseline, a D3D12-vs-Vulkan comparison, or before and after a D3D12 optimisation; not for a change against main (that is the measure skill).
---

# D3D12 against Vulkan, recorded

`scripts/d3d12_bench.py` runs `dev.py ab` with `RX_D3D12=1` against unset on one runtime: the
[measure skill](../measure/SKILL.md)'s method (timing mode, interleaved runs, warm-up until no frame waits for a pipeline,
the sides refused when they differ), with the renderer as the compared thing, and writes each comparison's record to
[docs/engineering/benchmarks/](../../../docs/engineering/benchmarks/README.md). Everything in the measure skill holds here;
this page is what is different.

**Bases, packs, runtimes, run folders and frame traces never leave the PC.** The records hold numbers, the GPU and driver
names, the menu rows' texts and the switches: no game data.

## 1. Before a series

- **Night only, 23:00 to 07:00 Berlin, unless the person you work for says otherwise.** A series of four scenes at three
  runs a side is about an hour.
- **The PC idle.** `python -I scripts/d3d12_bench.py gpu-busy` lists who uses the GPU's 3D engine; `run` refuses over
  10 % (`--gpu-busy-max`) and names the process. Never close or kill it: ask. A game left open beside a run once held the
  engine at 100 % and both back ends ran at 1 fps.
- **The commits that ran:** `run` refuses uncommitted changes, so the record's commit names what ran.
- **The runtime current:** `dev.py pack`, `dev.py rt`, then `dev.py d3d12 --copy-to <rt>`, Mesa's `spirv_to_dxil.dll`
  beside it, and `scripts/fetch.py xess` / `xefg --game <rt>` for Intel's libraries ([d3d12.md §10.1](../../../docs/d3d12.md#101-building-and-running-it)).
  One runtime for both sides: the same game, the same caches.
- `--dry-run` first: it prints what each comparison would run, and starts nothing.

## 2. Run it

```sh
python -I scripts/d3d12_bench.py run                                   # market, hyrule-field, deku-tree, kokiri-forest; 3 runs a side, 60 s
python -I scripts/d3d12_bench.py run --scenes market --runs 5 --seconds 90
python -I scripts/d3d12_bench.py run --options <a copy of a player's longshot_options.ini>
python -I scripts/d3d12_bench.py run --quick                           # by day: market, 2 runs a side, 30 s, no warm-up comparison
```

- `--quick` (`--runs 1` allowed) checks that the bench and both back ends work; its record says profile `quick` and is
  no baseline. Full series (profile `full`) only at night, 23:00 to 07:00 Berlin.

- Per scene: one warm-up comparison (one run a side, 10 s, not recorded), then the measured one. Every game run is a job
  of the PC's queue in timing mode.
- **The rows D3D12 does not apply are pinned for both sides** (`NEUTRAL` in the script: Anisotropic filtering, Grass
  distance, CRT filter, Sharpness, HDR, ReShade) to the value D3D12 draws as. Anisotropic filtering is 16x by default on
  Vulkan and the game's own on D3D12: unpinned, the Vulkan side does work the other never does. The record's
  `equivalence` says whether they ran so; a record with `"ok": false` is not a like-for-like comparison.
- The Upscaler may name only an engine both back ends run (Intel XeSS, or none): DLSS and FSR are refused by the check.
- `RX_D3D12_GPU_TIMES` is off: its timers cost the D3D12 side alone (about 2 %, [d3d12-tools.md](../../../docs/d3d12-tools.md)). `--gpu-times N` turns it on for a series that needs the GPU's passes, and the record says so.
- The rows one back end alone shows (Sharpness and the Window scaling filter on Vulkan, Intel XeLL on D3D12) go to `dev.py ab` as `--allow`; Sharpness is then checked from the pinned options file.
- A run that failed or sides that differed: `dev.py ab` exits 1 or 3 and the record says so in `problems`. Fix the setup and
  run the series again under a new name; never edit a record.

## 3. Read and write up

- `docs/engineering/benchmarks/<series>-<scene>.md`: each back end's fps median with its min-max, median and p99 frame time,
  1 % low, and the CPU columns (the game's and the renderer's time, the wait for the GPU). The `.json` beside it has every
  run.
- Overlapping ranges are "within the spread", not a difference. More runs or longer ones when the gap matters.
- **Look at a screenshot of each side before trusting a number** ([d3d12-continuing.md §4](../../../docs/d3d12-continuing.md)):
  a run that drew the wrong picture was faster more than once.
- Records are append-only. A series that exists is refused; a new measurement is a new series. Add a line for it to
  `docs/engineering/STATUS.md`'s baselines, and an optimisation's before and after to its entry in
  `docs/engineering/optimization-registry/`.

## 4. Stop and ask

- Before a series by day, or while someone uses the PC.
- When `gpu-busy` names a process: ask the person you work for to close it.
- When the numbers don't back the claim: report them as they are.
