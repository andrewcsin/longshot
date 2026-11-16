# Requirements: sources and review notes

This is a maintainer ledger, not a benchmark or a new tested-configuration entry.
Review baseline: Longshot main `bbe421f508a3aa6c32014265067a5031ef333b32`,
2026-11-16 UTC. The public requirements live in [README.md](../README.md#what-you-need)
and [the website page](../website/src/content/docs/requirements.mdx). The install
guide, common issues, README troubleshooting and contributor prerequisites link
to the same guidance rather than requiring native mesh shaders or restating a
4 GB hardware minimum.

## Where the requirements came from

- Before [website PR #104](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/104),
  the README listed the supported game, OS/driver requirements, 8 GB recommended VRAM,
  16 GB RAM and about 60 GB build space. It did not name a six-core minimum or CPUs
  that would sustain 60 fps. The original text is in the
  [parent README](https://git.magicbean.dev/MagicBeanDev/Longshot/src/commit/1d6b832a13246cc97398cb4564f680554e9f2e22/README.md).
- #104 (`36a12f6f`) introduced the Minimum/Recommended table, CPU and GPU model lists,
  a 4 GB VRAM minimum and the steady-60-fps sentence. These were editorial estimates,
  not thresholds established by a controlled hardware qualification study. The
  website copied the README manually.
- [#54](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/54) (`1ef93e79`)
  replaced the earlier roughly-10-GB memory guidance with the warning that measured
  use can exceed 16 GiB. Its Linux physical-RAM warning threshold is advisory, not
  a supported hardware minimum. [#96](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/96)
  later changed links to the combined tested-configurations catalogue.
- [#252](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/252) (`57f4eaec`)
  added the Intel UHD anecdote. Its roughly 35 fps was title/movie performance,
  not a gameplay qualification. The fix is merged; describing it as a future fix
  was stale.
- [#574](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/574) (`25726217`)
  removed the prebuilt Linux renderer and CPU refusal and corrected the README's
  AVX2 wording, but missed the website copy. The merge is an ancestor of the published
  v3.0.0-rc.4 target `53f96d78` and v3.0.0-rc.5 target `e4d035e9`.

## Validation by claim

Paths below refer to the review baseline, not unmerged branches.

| Claim | Evidence and limits | Result |
|---|---|---|
| Supported game identity | `nx2/make_game.py` pins `BUILD_ID = "e0f3ccfa"`; the README and development guide agree on program `0400486024DEC000`, update v131072 and accepted file forms. | Retain. No private game files were inspected or distributed. |
| Windows x64 / Linux glibc 2.35 | `scripts/linux/Dockerfile` builds on Ubuntu 22.04 and documents the glibc floor; the development and contributor guides describe the same packaged environment. | Retain, qualify the glibc floor as the packaged builder's. Source builds depend on their environment. No OS installation was tested here. |
| AVX2 | `nx2/host_cpu.py:host_march`, `nx2/build.py` CPU selection, `builder/linux/AppRun`, `scripts/linux/appimage.sh`, and #574: renderer compiled locally, no AVX2 refusal. #524 introduced native CPU targeting. | Current builds do not require AVX2; preserve the older-AppImage distinction. No non-AVX2 game run was performed in this audit. |
| Six cores and named CPU tiers | No Ryzen 5 2600, i5-8400 or i5-12400 row was found in `docs/tested-configurations.md` or `docs/tested/`. The catalogue is a collection of specific experiments, not matched CPU comparisons. | Remove the model floor and equivalence/60-fps implication, rather than invent another tier. |
| Steady 60 fps on 5700X3D / 13600K | Frozen 5700X3D + RX 9070 XT rows on source `62267c81` include 42–45 fps with a moving camera at 5120x1440 output. The 13600K + Arc B580 `2026-11-15-rt-pin-nyannoying-ps1.md` run reports 57.3 fps and 41.1 fps 1% low in the market. Settings, builds and GPUs differ. | These do not establish either a current CPU limit or a CPU ranking, and cannot support an unconditional 60-fps recommendation. Preserve the original test records unchanged. |
| Vulkan / native mesh | `gpu/vk/vk_main.cpp:create_instance` requires Vulkan 1.3. Device setup checks mesh/task features and uses `bufferDeviceAddress` for the compute fallback. AMD Linux defaults to compute; `gpu/vk/mesh_mode.h` selects affected AMD Windows task+mesh fallbacks. | Keep Vulkan 1.3, explain additional features and automatic fallback. Do not equate an advertised extension with the active path or guarantee a GPU model. |
| VRAM | `gpu/vk/auto_settings.h` and `gpu/vk/vk_menu.cpp` define Auto, Minimum (4GB), Low (6GB), etc. They are configuration targets, not a proof that all scenes fit. [#735](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/735) moved budgets to card-based rules (`texture_budget.h`, `mirror_budget.h`). | Correct the suggestion to use Low (6GB) on a 4 GB card. Prefer Auto. Keep 8 GB as existing guidance, not a new validated minimum. |
| RAM / swap | #54's historical Linux RSS observations and the newer catalogue, including `2026-11-14-linux-pressure-tonesi-desktop01.md`, show build/scene-dependent pressure on 16 GB PCs. [#975](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/975), merged as `a603fecd`, changed the compute-fallback program-load default to reduce startup memory. | Retain 16 GB as starting guidance and the paging warning; remove the apparent current 13–19 GiB envelope. No fixed swap recommendation or lower requirement follows from an optimization alone. |
| About 60 GB build space | Existing README and `CONTRIBUTING.md` planning estimate; builder cleanup and version retention can change actual use. | Retain explicitly as an estimate for building, not an installed size or a newly measured peak. |
| Bundled tools / internet | `scripts/linux/appimage.sh`, `builder/linux/AppRun`, the contributor guide and README describe the launcher-installed builder/toolchain. | Retain. This does not remove the OS, graphics-driver or game-copy prerequisites above. |

The user's report of a 5800X/RTX 4070 struggling in busy areas while a
13600KF/RTX 5070 often reaches 60 fps motivates clearer wording, but is not a
matched benchmark. A 5800X is also not a 5700X3D. No CPU ranking or numerical
threshold is derived from that report.

[PR #995](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/995) was also read:
its newer Windows commit measurements were still unmerged at this review. They
are not interchangeable with Linux RSS, physical RAM, VRAM, or a tested minimum.
No pending optimization or documentation PR is represented as already shipped.

## Keeping the public guidance accurate

- Update both copies together. `website/tests/requirements.test.ts` compares their
  complete shared text, allowing only the intended link destinations. It fails on
  the review baseline's AVX2 mismatch and passes after this correction.
- Check the release ancestry before saying a change is available in RC or Stable;
  a merge on main alone establishes only source/nightly availability.
- For a new hardware minimum or performance tier, record the actual build, GPU,
  CPU, RAM, driver, output/render resolution, upscaler, frame generation, settings,
  scenes, moving routes, frame times and lows. Test memory through loads and longer
  sessions. Keep per-run records in `docs/tested/` and do not rewrite historical rows.
- Revisit this ledger when CPU targets, packaged OS baselines, driver workarounds,
  memory policy or builder storage behavior change. Text parity catches drift;
  it cannot establish that the shared claims remain technically correct.

This audit changes documentation only. No game build, launch, settings change or
performance experiment was performed; it does not claim new hardware qualification.
