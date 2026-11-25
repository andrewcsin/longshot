# DLSS 5 Neural Rendering

This experimental port builds on HypeZ85's Hookshot [PR #1590](https://github.com/NotRexed/Hookshot/pull/1590), commit `a1f730de8c8e7b2adfbca4e0b8ac4cfbdf72834c`. HypeZ85 is valerio85 on Discord. Longshot-specific work adds menu transactions, diagnostics, lifecycle handling, translations and regression fixtures.

Build with the existing NGX SDK configuration. Builds without NGX keep the ordinary renderer and hide the NR submenu. This code uses the existing NGX initialization and regular feature creation/evaluation path. It adds no alternate DLL loader, patched-runtime bridge or application ID.

On Windows, this experimental adapter looks for `nvngx_dlssnr.dll` in the game's `ngx` folder. This project does not include or download that runtime. A supported public distribution for this integration has **not been established**; do not obtain or redistribute a runtime on the basis of this document. NGX must advertise NR capability for the selected GPU and driver; DLSS SR support alone does not establish compatibility.

Under Graphics, select DLSS, DLAA or FSR, then open DLSS 5 Neural Rendering. Neural Rendering is off by default. Native HDR runs NR after the upscaler using a bounded scene proxy and composes the model residual onto the original HDR scene. This is the PR620 follow-up stacked on PR619.

The player menu offers the enable request, Intensity (35% by default), NR resolution scale (25–100%, default 100), Stage (Before/After, default Before), Compare and Retry detection. Other model parameters use fixed defaults. Edits coalesce before rebuilding the feature. Compare previews a paused scene: Save commits and Cancel restores the request and intensity. Retry detection queues a capability check on the recording thread; the UI only reads cached status. Changing a driver/runtime may require restarting.

The SDR pass runs at the selected stage, using scene color and real depth/motion. HUD and menus bypass NR. Failure preserves ordinary rendering and records a diagnostic; disable NR to return to the base path. There is no performance or quality guarantee on an untested runtime.

Native Linux NR remains experimental and off by default. `RX_VK_DLSS_NR_LINUX=1` permits a native NGX capability probe; it cannot load a Windows DLL. No compatible native Linux NR runtime or live Linux run was available for this revision. SR/DLAA and base rendering remain independent.

Game-free tests cover model clamping/edits, Compare transactions, menu persistence/navigation, localization, deferred destruction, retry locking, unavailable-runtime fallback, input validation and adapter routing. Windows renderer compilation is checked. Fresh game validation with a compatible unmodified runtime, GPU measurements and Linux host/renderer validation remain required before marking the PR ready.

Launch overrides: `RX_VK_DLSS_NR` overrides enable for a run; `RX_VK_DLSS_NR_INTENSITY` supplies a finite model strength from 0.0 to 2.0 (invalid or empty text is ignored). These overrides do not replace saved preferences. `RX_VK_DLSS_NR_DEBUG=0..5` selects Normal, original input, raw NR output, difference x20, device depth or motion vectors for diagnosis; it is never saved. The redundant `RX_VK_DLSS_NR_DEFAULT` override is no longer read. The options file stores `dlss5=0|1`, `dlss5_intensity=0..200`, `dlss5_scale=25..100` and `dlss5_stage=0|1`; old experimental tuning keys are ignored.

## Interface provenance and validation limits

Feature slot 18 and the `DLSSNR.*` strings were inherited from HypeZ85's Hookshot implementation linked above, then ported through Longshot PR173 and PR619. They are **not an API contract documented by the public NGX SDK**. The earlier phrase “community-documented” did not identify their original source; that original provenance has not been verified. No decompiled implementation, SDK code or runtime is added here. This does not establish that an NR runtime is licensed or supported for this use; the authors must settle that before the license/readiness checklist can be checked.

[NVIDIA's public access response on November 9, 2026](https://forums.developer.nvidia.com/t/official-dlss-5-neural-rendering-plugin-access-for-unreal-engine-5-8-2/382731) states that the DLSS 5 SDK is not publicly available and current integrations are with developer partners. Its [technical overview](https://developer.nvidia.com/blog/whats-new-for-game-developers-dlss-5-with-3d-guided-neural-rendering-nvidia-ace-updates-and-new-rtx-kit-capabilities/) describes the feature at a high level, not these Vulkan parameter names. Neither source validates this adapter's private-key contract.

The adapter resets NR on jittered input because NR jitter metadata has not been verified. SR retains its own history. The user's earlier gameplay confirmation is not a controlled flicker/stability test of this revision. Visual stability during camera movement, actual input colour space and successful feature-18 evaluation still need recorded game evidence. Linux compilation/runtime support remains unverified. `tests/check_dlss_nr_linux.sh` is a manual object/CPU check, and `tests/dlss_nr_subrect_probe.cpp` is a manual synthetic NGX probe; neither is run by `run_all.py` or claimed as a live test here.

## Dev FPS counter

While NR is actually evaluating frames, the FPS counter's Dev level adds **NR time** below GPU time and **NR VRAM** below the enabled VRAM line. Neither row appears when NR is off, unavailable, bypassed for a debug view, or no longer evaluating frames.

NR time is the mean GPU duration of completed NR evaluations over the counter's recent update interval, in milliseconds. It surrounds only the NGX evaluation, excluding input resampling, composition, SR and CPU feature creation. Like GPU time, results arrive late. A dash means no completed sample is available yet. Timestamp slots are bounded; if all are in flight, measurement is skipped rather than waiting for the GPU. Instrumentation runs only at Dev level.

NR VRAM counts allocations owned by Longshot for NR images, including retired images until their GPU-safe destruction. It excludes shared SR inputs and opaque model/runtime allocations inside NVIDIA NGX, so it is not the model's total memory use. GB follows the counter's binary-unit convention. The count is updated only when images are allocated or destroyed; drawing it performs atomic reads, no allocator scan or per-frame driver query.

## HDR and scaling follow-up (PR620)

Native HDR always evaluates NR after the upscaler, independent of the saved SDR Stage. A frame snapshots stage/scale so an edit cannot evaluate NR twice. Scaling changes NR inputs only, resampling depth/motion to the pass extent; output resolution and the HUD remain unchanged. HDR uses a bounded SDR proxy; the difference between NR output and that proxy is restored onto the original linear HDR image. The shader's identity residual is intended to preserve original highlights. CPU fixtures exercise stage routing, the real composite descriptor target and source-cut debug sampling, including active subrects smaller than allocations. They do not establish GPU pixel output or the residual's visual quality. Actual HDR display correctness still requires a game run with a supported runtime.

NR VRAM also includes the owned HDR proxy. NR time still wraps only NGX evaluation, excluding proxy construction and residual composition.
