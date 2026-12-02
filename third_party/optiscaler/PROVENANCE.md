# OptiScaler

The licenses of the OptiScaler files a Windows game folder gets when the player turns OptiScaler on in the game's menu
(Graphics: the settings line `optiscaler=1`). OptiScaler is a separate
open-source project, not made by Longshot: <https://github.com/optiscaler/OptiScaler>.

None of OptiScaler's files is in this repository or in a Longshot release. On the player's PC, longshot-builder downloads
OptiScaler's own v0.9.5 release archive from GitHub, checks it and each file it takes against the SHA-256 below, and puts
the files beside `longshot.exe`, unchanged (`builder/crates/build-driver/src/runtimes.rs`, `OPTISCALER_ARCHIVE` and
`OPTISCALER_FILES`; [the build](../../docs/dev/reference/build.md#optiscaler)). These licenses and this note go with them,
as `data/licenses/optiscaler/` in the game folder.

| In the game folder | From the archive | License | SHA-256 |
|---|---|---|---|
| `winmm.dll` | `OptiScaler.dll` (OptiScaler 0.9.5, signed by SignPath Foundation) | GPL-3.0 | `e2300905b2b7e6e14c8c4b02c0c555c4582fafc92a2e36e117ce027b7e259d59` |
| `OptiScaler.ini` | `OptiScaler.ini` (put there once, then OptiScaler's and the player's) | GPL-3.0 | `4f3314dc1fc4ecad800b2ce99c2adf972eda3954504dc3a273487ddaab75924d` |
| `fakenvapi.dll` | the same (fakenvapi 1.4.1) | MIT | `373e73dc06e2d66e90083fde3bc99ef5c1ed0bef98d1f7eda56c8b073269c3f1` |
| `fakenvapi.ini` | the same | MIT | `a4bfa3ec7b4badd93ae5e1ad74a582238082d871f54f38f68e7d9fb6384ce772` |

The archive: <https://github.com/optiscaler/OptiScaler/releases/download/v0.9.5/Optiscaler_0.9.5-final.20261116.7z>,
70,418,897 bytes, SHA-256 `77e3ed76bed04e1fb32bacb5a72799ff172f3da22ed5231c0cf3e84fe6761662` (GitHub's digest for it).
Nothing else of it is taken: not AMD's FidelityFX, Intel's XeSS or XeLL, nor Microsoft's D3D12 files, nor Nukem9's
dlssg-to-fsr3 (`dlssg_to_fsr3_amd_is_better.dll`, OptiScaler's one frame generation on Vulkan: the builder keeps
OptiScaler's frame generation off, as Longshot's own FSR 3.1 and DLSS Frame Generation do that work), its setup scripts
or its readme. OptiScaler uses Longshot's own FSR 4 and XeSS files beside the game, those the player chose.

## Source

The source of each, at the version the archive holds:

- OptiScaler 0.9.5: <https://github.com/optiscaler/OptiScaler/tree/90d9568d576d93ebb2d6c1c207596d21e9900651> (tag
  `v0.9.5`; its `OptiScaler.dll` says "0.9.5-final (90d9568)").
- fakenvapi 1.4.1: <https://github.com/optiscaler/fakenvapi/tree/c39271ab990fab3b80ebac93a593b963cdac0f0d> (tag
  `v1.4.1`).

## The licenses

- `LICENSE` (the game folder's `data/licenses/optiscaler/LICENSE`): the GNU General Public License, version 3,
  OptiScaler's. It is Longshot's own top-level `LICENSE`, byte for byte OptiScaler's `LICENSE` at the
  tag above (SHA-256 `3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986`), so it is not kept here twice.
- `LICENSE-fakenvapi.txt`: fakenvapi's MIT license, its `LICENSE` at the tag above, unmodified.

tree-sha256: b05f975c34544114356278868c3c747fbb580d4adb044bee0760f687d0e38b04
