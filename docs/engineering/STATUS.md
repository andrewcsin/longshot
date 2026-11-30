# D3D12 back end: engineering status

The handoff page for whoever picks up the Direct3D 12 work next, person or agent: what it is in short, what is being
done now, what has been decided and what stands in the way. The design is [d3d12.md](../d3d12.md), where it stands and
how to go on is [d3d12-continuing.md](../d3d12-continuing.md), the diagnostics are [d3d12-tools.md](../d3d12-tools.md).
This page points into them and holds only what changes from session to session. No game files, logs, captures or
screenshots go here ([the rule with no exceptions](../../CONTRIBUTING.md#the-rule-with-no-exceptions)): numbers,
versions and what was done.

Last updated 2026-11-29.

## Architecture in short

- `longshot_d3d12.dll` is a second renderer behind the seam `longshot_vk.dll` implements (`gpu/vk/vk_api.h`, the one export
  `mkwvk_init`). Vulkan stays the default; `RX_D3D12=1` chooses D3D12, and Vulkan starts when the DLL or Mesa's
  `spirv_to_dxil.dll` is missing or does not start ([d3d12.md](../d3d12.md) §1, §10.1).
- **Shaders:** Eden's translator with a D3D12 profile, SPIR-V to DXIL through Mesa's `spirv_to_dxil`; mesh programs through
  Eden's compute fallback; 16-lane-safe wave ops (§3, §7).
- **Memory and sync:** the Vulkan back end's rules, one DIRECT queue with fences, legacy barriers, guest pools opened in
  place, VRAM mirrors (§5, §6).
- **Upscaling:** Intel XeSS SR, then XeSS Frame Generation and XeLL on it (§9).
- **Menu:** the Insert menu (`vk_menu.cpp`, its model and `gpu/vk/menu/`) is built into the DLL; `gpu/d3d12/d3d_menu.cpp`
  answers what it asks of the renderer, with stand-ins for the Vulkan back end's engines; `d3d_options.cpp` answers the
  host's options as `vk_replay.cpp` does (§2).
- Files: `gpu/d3d12/`, one module per Vulkan counterpart ([d3d12.md](../d3d12.md) §2).

## Current task

Foundation for autonomous work on the back end for Intel Arc: an environment on the development PC that builds, checks,
profiles and measures it, then performance work against the Vulkan back end, which is the source of technical knowledge,
not the blueprint.

Done so far (2026-11-29): the PR's branch rebased onto main, the DLL built from it, the quick game-free checks green, the
tester's open code points on the PR applied, longshot-builder and `dev.py d3d12` working on the PC. Next: a base and pack, then
a first game run and baselines at night.

## Decisions

- **Develop on PR #2040's branch** (`feat/d3d12-renderer` on the owner's fork), in a worktree of its own beside the
  checkout.
- **Pushes only with the owner's OK.** Commits stay local until then; PR #2040 itself (description, comments) is not
  changed without it.
- **Long runs only at night, 23:00 to 07:00 Berlin time:** game runs, measurements, profiles, the full test suite. Builds of
  the DLL and the quick checks of what changed may run by day.
- Builds and checks go through the PC's job queue (`dev.py queue run`), as [AGENTS.md](../../AGENTS.md) says.

## Branch state

- PR #2040's head on the forge: `062d21c86` (2026-11-28), 304 commits on main of 2026-11-28.
- Local, **not pushed**: rebased onto main `01d6878b3` (2026-11-29). Rebase conflicts, each two lists that main and the
  branch both added to, kept whole: `docs/dev/setup.md` and `scripts/fetch.py`'s docstring (Streamline beside XeSS-FG),
  `tests/run_all.py` and `tests/test_run_all_declarations.py` (`windres` beside `directx_headers`).
- Local commits after the rebase (rebased head `3380d2ace`):
  - `fix(d3d12)`: main's Streamline rows link (`temporal_row`, `dlssg_active`, `dlssg_restart_needed` in `d3d_menu.cpp`);
  - `fix(d3d12)`: Pause in background answered (`d3d_options.cpp`), the Upscaler row's check steps as main's `set_row`;
  - `test(d3d12)` and `fix(d3d12)`: XeLL's row reads On with `xell_locked`'s reason while XeSS-FG keeps it on (the tester's
    change, credited);
  - `style(d3d12)`: two unused imports out of the checks;
  - `docs`: this page;
  - `test(dev)` and `fix(dev)`: `dev.py`'s export check reads the DLL's PE export table itself (tools.lock's llvm-mingw has
    no llvm-objdump): a tools change, maybe a pull request of its own from main.

## Environment

The development PC: Intel Arc B580 (driver 32.0.101.9175), Core i5-13600K, 64 GB, Windows 11 26H2 (build 26300).

| Part | State |
|---|---|
| mise | 2026.11.14 |
| Python, Rust, node (mise) | 3.12.15, 1.99.1 (MSVC host, gnullvm target), 22.23.5; ruff, pre-commit and actionlint not installed (uv missing; the attestation check could not reach Sigstore) |
| Python packages | `requirements.txt`'s, in mise's Python |
| Visual Studio 2022 Build Tools | 17.14, C++ build tools alone: MSVC 14.44, Windows 11 SDK 10.0.26100 (longshot-builder's linker) |
| zstd | 1.5.7 from `builder/tools/pins.sh`'s source (SHA-256 checked), built with llvm-mingw, outside the repository; the user's `ZSTD` names it (`longshot-builder dev tools` unpacks with it) |
| Build tools | `mise run tools`: `tools.lock`'s llvm-mingw (clang 23.1.5), sdl and cpm in the checkout's `tools/` |
| DirectX-Headers | v1.620.2 at the pinned commit, outside the repository |
| Development folder | `dev.py`'s, with `config/dev_build.json`: `env` (`LONGSHOT_DIRECTX_HEADERS`, `ZSTD`) and `game` (the owner's .nup, where it is; `longshot-builder check`: build `e0f3ccfa`, the supported one) |
| Tooling | cloned beside the checkout by `mise run setup` |
| The D3D12 DLL | `dev.py d3d12` builds it and checks its export, through the queue |
| PIX, RenderDoc, PresentMon | not installed |

## Blockers

- **Base and runtimes (2026-11-29):** the base of main `01d6878b3` (28.6 min, 7.5 GB, shader preparation `most`), the
  branch's pack (1.5 min), `rt-d3d12` (the pack, with the D3D12 DLL, Mesa's `spirv_to_dxil.dll` and Intel's XeSS 2.0.2.68,
  XeSS-FG 1.3.1.78 and XeLL 1.3.2.10 beside it) and `rt-base` (main alone) in the worktree's `build-windows/`. On Windows,
  `dev.py base`'s checkout of main needs git's `core.longpaths` (a third-party header's path passes 260 characters under
  the development folder): given per process (`GIT_CONFIG_COUNT`), not in git's config.
- **Smoke runs only, no numbers yet:** from the `castle-gate` save through the control bridge, D3D12 and Vulkan each start,
  reach play, draw (about 3,000 draws a frame on D3D12) and quit cleanly (exit 0, close work done), no device lost, no
  crash. Their frame rates (1 to 2 fps on both back ends) are not the renderers': another program held the GPU's 3D
  engine at 100 % throughout. Measure only with the PC otherwise idle.
- **For measurements and profiles:** PresentMon and PIX not installed.
- **Checks:** `tests/test_dev_build.py` fails on Windows on main too (a path separator in `test_folders`, `LONGSHOT_JOB`
  inside a queue job). `spirv-val` is missing here, so `test_d3d12_storage_search_loop.py` is skipped.

## Known issues (from PR #2040)

- **Out of video memory on 8 GB, then device lost** (Arc A750, Kokiri Forest, 2026-11-28): driver usage stays over budget
  while the textures are within theirs; about 3 GB that none of the video memory line's parts count; the 12288x12288
  shadow target (Shadow resolution 3072) is 324 MB of 1 GB of render targets. Texture eviction cannot close the gap.
- **Compute pipelines of 16 to 30 s each** on entering Kokiri Forest after a new DLL (A750): partly the pipeline store
  rebuilt, maybe not only.
- **Boxes behind the title menu's text** on the A750 (Vulkan clean; not the GPU ASTC decoder).
- **Slower than Vulkan:** 14.4 to 15.4 ms against 8.4 to 10.7 ms median frame time on the B580 route
  ([d3d12-continuing.md](../d3d12-continuing.md) §1).
- **Tester steps in the PR's description are out of date:** they put `longshot_env.txt` beside `image.bin`. An organized
  build (its image in `data/`) reads the profile's `longshot_env.txt` first, else `config\longshot_env.txt` in the build
  folder (`host/hos_main.c`, `hos_organized_build`; [advanced.md](../user/advanced.md)); a file beside `image.bin` is
  ignored, and the run goes to Vulkan. The logs are in `diagnostics\logs` there. For the description, when the owner
  updates it, step 3 becomes: "Make a text file `longshot_env.txt` in the game folder's `config` folder (beside
  `profile.json` in your profile, if you use one) with the line `RX_D3D12=1`."
- `mise run lint` also flags `import re` in `tests/test_target_layouts.py`: main's file, not this branch's.

## Benchmark baselines

None yet on this PC from this head. The records go in [benchmarks/](benchmarks/README.md), written by
`scripts/d3d12_bench.py` ([the d3d12-bench skill](../../.claude/skills/d3d12-bench/SKILL.md)): `dev.py ab` with
`RX_D3D12=1` against unset on one runtime, the rows D3D12 does not apply pinned on both sides (Anisotropic filtering is
16x by default on Vulkan, the game's own on D3D12), refused while another process uses the GPU.

## Active experiments

None.

## Failed approaches

None recorded here yet; the earlier ones are in [d3d12.md](../d3d12.md) (§3.2, §10.1's performance notes). Planned in
`docs/engineering/optimization-registry/` (not made yet): one entry per optimization tried, kept or dropped, with its numbers.

- **2026-11-29, first baseline series stopped:** every run failed: `scripts/devtools/ab.py` reads the frame trace at `logs/longshot_frames.csv`, but an organized runtime writes it to `diagnostics/logs/` (ab.py `TRACE`). Fixed 2026-11-30: `ab.trace_path` follows `gpu/vk/vk_paths.h`'s `log_path` (`diagnostics/logs/` when the runtime's image is in `data/`, else `logs/`), `release_bench.py` too. The two records written (market, hyrule-field) are records of those failures and stay out of the repository.

- **2026-11-30, first quick run** (`d3d12_bench.py run --quick --runs 1`, market, 30 s, B580): the trace is read; Vulkan 98.7 fps (median 10.01 ms, p99 12.00), D3D12 72.6 fps (13.61 ms, 16.61), VRAM 7396 of 11421 MB and 9357 of 11334 MB. The write-up was refused over the swapchain's size (Vulkan's the window's 1280x720, D3D12's the picture's 2560x1440, output 2560x1440 on both), the per-area Turf rows ("Load an area" on Vulkan) and HOS_CONTROL: fixed the same day (the output resolution checked from the logs instead, `AREA_ROWS`, `RUN_ONLY`). Third quick run (529b6715e): verdict written ("too few runs", as one run a side must), the equivalence check clean; Vulkan 93.8 fps (10.54 ms), D3D12 68.9 fps (14.32 ms). The full series is ready.
- **2026-11-30, one crash:** the second quick run's D3D12 side ended during the teleport, `FATAL: indirect call to an address with no function` on a guest thread; not in any other run (8 before, 2 after). Watch for it in the night series.
- **Open:** the D3D12 back end writes no `game_ms` in the frame trace (0.0 in its records); where an area has simulated turf, the Vulkan side applies its per-area preset and the D3D12 side has no turf code.
