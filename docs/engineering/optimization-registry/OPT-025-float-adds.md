# OPT-025: Float adds to storage buffers without the contended compare-exchange loop (Intel device loss)

## ID

OPT-025

## Source location

- Vulkan, the GPU's own float add by driver and family: `gpu/vk/device_policy.h:105` (the list and its runs),
  `gpu/vk/device_policy.h:111` (`native_fadd_listed`), `gpu/vk/vk_main.cpp:401` (`native_fadd_wanted`'s comment),
  `gpu/vk/switches.def:723` (`RX_VK_NATIVE_FADD`)
- Vulkan, the loop where there is no native add: `gpu/vk/eden/shader_recompiler/backend/spirv/spirv_emit_context.cpp:510`
  (`SubgroupCasLoop`: one invocation of a subgroup in the loop at a time)
- D3D12: `gpu/d3d12/d3d_shader.cpp:342` (`wave_fadd`: a subgroup's adds summed before one loop), `gpu/d3d12/d3d_shader.cpp:350`
  (`group_fadd`: a workgroup's), `gpu/d3d12/d3d_shader.cpp:379` (the profile's `combine_f32_adds`, `group_f32_adds`);
  `docs/d3d12.md:241`
- Commits: `7ec25fd1c` (#191, Meteor Lake, 2026-11-14), `7494ce4ee` (#444, Arc B-series, 2026-11-14), `e37ee60cf` (#816,
  Panther Lake), `1dbf91508` (#1793, Lunar Lake), `936d4e009` (#2088, subgroup admission, 2026-11-21); D3D12 `402304350`
  (subgroup sums, 2026-11-21), `84f9f1441` (workgroup sums, 2026-11-23)

## Original problem

The game's shaders add floats into storage buffers; Eden translates each as a compare-exchange loop that gives up after 1024
tries (`CAS_LOOP_MAX_TRIES`). One program (`499dbfd0`, the sky's light sums) adds into a few words from every invocation of a
dispatch. On an Arc B580 (driver 101.9154) the game lost the device the moment Kokiri Forest came up, in every run
(`7494ce4ee`); on driver 101.9150 after the opening movie, every time (#343, `936d4e009`). With N adders on one word the
attempts grow with N squared, the dispatch outlasts the driver's timeout, and adders past 1024 tries lose their add: a milky
white haze on Panther Lake and Lunar Lake iGPUs, where exposure came out about 8 times too bright (`e37ee60cf`, `1dbf91508`).

## Explanation

- Vulkan: `VK_EXT_shader_atomic_float`'s add (`OpAtomicFAddEXT`) is asked for by default with NVIDIA's driver, AMD's Windows
  driver on 0x1114, and Intel's Windows driver on the families it was run on: 0x7Dxx from 101.9175, 0xE2xx (Battlemage) from
  101.9154, 0xB0xx from 101.9150, 0x64xx from 101.8991. Elsewhere the loop stays, now admitting one active invocation per
  subgroup at a time (`OpGroupNonUniformElect`), compute only.
- D3D12: DXIL has no float atomic add (SM 6.6 added only float exchange and compare-exchange), so every add is the loop. A
  compute stage first sums its subgroup's adds to one word (`WaveActiveSum`, `WavePrefixSum` for each invocation's result),
  and, where the program allows, its workgroup's adds in workgroup memory, so one invocation runs the loop
  (`docs/d3d12.md:241`).

## Rationale

One native atomic per add takes the contention out (`7ec25fd1c`). The native add is listed only where it was run, family by
family and from the driver run, because a driver whose native add is wrong would show it in the scene's exposure
(`1dbf91508`). Subgroup admission covers drivers outside the list without combining operands (`936d4e009`).

## Hardware dependency

Intel's Windows driver, by PCI family and driver build (above); B580 evidence on 32.0.101.9154 (`7494ce4ee`). Mesa's Intel
driver, Arc A-series, Iris Xe and UHD keep the loop (`gpu/vk/vk_main.cpp:401`). The D3D12 numbers are from the B580; driver
version for those runs: to verify.

## Limitations

- The float add is part of the program cache's stamp: a default change re-translates a player's programs once (`7494ce4ee`).
- Subgroup admission makes invocations take turns even on different words; its final form had no in-game run on Intel at
  merge (`936d4e009`).
- D3D12: adds to different words in one subgroup still take a loop each; a pass per word was tried and not kept
  (`docs/d3d12.md:245`, `docs/d3d12.md:267`).

## Evidence

- `7494ce4ee` (Arc B580, 101.9154, Windows 11): device lost entering Kokiri Forest 2 of 2 on main, 0 of 2 native; 191 logged
  sessions with the native add, none lost; 38-45 fps in the forest.
- `7ec25fd1c` (Meteor Lake iGPU, 101.9175): the loop lost the device in 12 of 18 runs, the native add in 0 of 6.
- `e37ee60cf` (Arc B390, Panther Lake, 101.9150): screen linear mean 0.778 with the loop, 0.205 native, 0.199 on a B580.
- D3D12 on the B580 (`docs/d3d12.md:256` onward): outside the game, 262,144 adds to one word took 167 ms and lost 81 % with
  the loops, 6.4 ms and 8 % lost summed first; in the market the dispatch took under 0.13 ms with workgroup sums against
  1.14 ms without, the frame 17.85 against 18.22 ms; by `HOS_AB`, 17.17 ms a frame against 17.98 to 18.04.

## D3D12 equivalent

Adopted, adapted (no native add in DXIL): subgroup and workgroup sums before the loop, on by default
(`gpu/d3d12/d3d_shader.cpp:342`, `gpu/d3d12/d3d_shader.cpp:350`); `RX_D3D12_NO_WAVE_FADD=1`, `RX_D3D12_NO_GROUP_FADD=1` off.
Whether any device loss on the B580 under D3D12 was traced to these loops: to verify.

## Class

A

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §3.4 item 5 (Float adds to storage buffers)
- Vulkan PRs #191, #444, #816, #1793, #2088; issues #343, #606, #618, #1225
- Tests: `tests/test_native_float_atomic_add.py`, `tests/test_float_add_subgroup.py`
- Related: OPT-007 (the bounce: D3D12 dispatches with storage atomics)
