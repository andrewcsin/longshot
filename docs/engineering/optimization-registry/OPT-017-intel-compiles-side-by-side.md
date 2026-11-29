# OPT-017: Intel's Windows Vulkan compiler entered side by side (intel_compiles.h)

## ID

OPT-017

## Source location

- `gpu/vk/intel_compiles.h:1` (why), `gpu/vk/intel_compiles.h:16` (`intel_side_by_side_measured`: PCI device 0xE2xx,
  driver 101.9154 or newer), `gpu/vk/intel_compiles.h:37` (`kIntelPrepareSideBySideFrom`: driver 101.9175, the
  preparation on other Intel GPUs)
- `gpu/vk/vk_internal.h:235` (`IntelDriverGate`: one thread at a time into the compiler unless the rule says otherwise)
- Commits: `9a0df7a23` (#500, Arc B-series side by side by default, 2026-11-15), `e7579b0a4` (#2101, the preparation's
  graphics pipelines side by side on Arc A-series and Core Ultra, 2026-11-21)

## Original problem

`IntelDriverGate` lets one thread at a time into Intel's Windows Vulkan compiler (`igvk64`), because it faulted with two in
it on an Arc A750 and a UHD. On the Arc B580 (driver 32.0.101.9154) that cost minutes at each area's first visit: the
picture froze 248 s in Hyrule Field and 409 s in the Market with one thread in the compiler (`gpu/vk/intel_compiles.h:1`).
On Arc A-series and Core Ultra iGPUs the shader preparation took hours (#1706, #2011; `e7579b0a4`).

## Explanation

The Debug row "Intel shader compiles" has Auto (default), Side by side and One at a time. Auto is side by side on the Arc
B-series from driver 101.9154. From driver 101.9175, on other Intel GPUs, the preparation's graphics pipelines and shader
modules go side by side on Auto, with workers held to free memory (768 MB a worker past 4 GB). Compute pipelines stay one
at a time (four at once froze a PC).

## Rationale

The fault the gate was put in for (#252, a UHD on driver 101.7088) was traced to the pipeline cache's data being fetched
while other threads built into it, which a fetch lock now keeps apart (#190) (`gpu/vk/intel_compiles.h:30`). Side by side
was run without faults on the B580 (`9a0df7a23`).

## Hardware dependency

Intel only, Windows only: Arc B-series (PCI device 0xE2xx) from driver 32.0.101.9154; other Intel GPUs' preparation from
driver 101.9175. Drivers before 101.9175 (Iris Xe and UHD legacy drivers) do not change (`e7579b0a4`).

## Limitations

- Compute pipelines stay serialized.
- The A730M side-by-side run ended at the commit limit of a 16 GB PC (#1717); Intel's own per-worker memory peak is not
  measured yet (`gpu/vk/intel_compiles.h:39`).
- Only one Battlemage card and driver measured at introduction; test requests for others were open (`9a0df7a23`).

## Evidence

- `gpu/vk/intel_compiles.h:1`: side by side, over three launches and ten other areas, 1,111 programs first compiled with no
  frame under 5 fps, each area steady in 20 to 80 s, and no fault, device loss or exit.
- `9a0df7a23` (#500): under 5 fps for 0 s side by side against 181 s one at a time; median time until steady 154 s to 27 s.
- `gpu/vk/intel_compiles.h:25`: an A730M on driver 101.9175 side by side built 25,005 of 32,623 noted pipelines in
  2,753 s on 16 workers with no driver fault.

## D3D12 equivalent

No gate to lift. The D3D12 back end makes translations and pipelines on workers side by side (`RX_D3D12_WORKERS`, half the
CPU threads, 8 at most; `gpu/d3d12/d3d_jobs.cpp:1`, `docs/d3d12.md` §3.6), and the "Intel shader compiles" row shows and does
nothing there (`docs/d3d12.md:68`). Whether Intel's D3D12 driver is safe with compute pipelines made side by side (the
Vulkan side keeps those serialized): to verify.

## Class

C

## Lifecycle status

Adopted (Vulkan)

## Links

- Vulkan PRs #500, #2101; issues and PRs named in them: #252, #190, #1706, #2011, #1717
- Tests: `tests/test_intel_compiles_auto.py`, `tests/test_intel_compiler_gate.py`
- Related: OPT-004 (D3D12 pipeline store), OPT-001
