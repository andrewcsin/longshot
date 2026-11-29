# OPT-016: The replay pinned to the reserved core (rejected on D3D12)

## ID

OPT-016

## Source location

- `gpu/d3d12/d3d_replay.cpp:33` (comment), `gpu/d3d12/d3d_replay.cpp:52` (`RX_D3D12_REPLAY_PIN`, 0 unset)
- `gpu/d3d12/d3d_present.cpp:504` (`ReplayPin` around the frame's last replays and the present)
- Vulkan counterpart: `gpu/vk/vk_replay.cpp:2798` (a thread on the core the host keeps free, `reserved_cpus`)
- Commits: `609471947` (pinned, threads named, 2026-11-21), `cdf99a166` (off by default, 2026-11-22)

## Original problem

No problem was measured: the pin was turned on "to match the Vulkan back end" (`609471947`), whose replay runs on the core the host
keeps from the game's threads (`HOS_RESERVE_CORE`); its first A/B showed no difference (`609471947`,
`docs/d3d12.md:1233`).

## Explanation

Whichever thread replays moved itself onto the reserved core while it replayed, and back after.

## Rationale

Why it was turned off: a thread that moves itself to one core waits until that core is free. On the walk route the watcher, and at times the
presenting thread, waited there 17 to 31 ms about 12 times a minute at the save spot, holding the replay lock, so the
present waited as long (`cdf99a166`, `docs/d3d12.md:1241`).

## Hardware dependency

Intel Arc B580 with a Core i5 of 6 performance and 8 efficiency cores, the reserved core a performance one
(`docs/d3d12.md:1237`). Hybrid CPU scheduling likely matters; other CPUs: to verify.

## Limitations

- The first A/B showed no difference because the system already kept the replay on performance cores
  (`docs/d3d12.md:1237`).
- Thread priority (`RX_D3D12_REPLAY_PRIORITY`) is a separate experiment, off (`docs/d3d12.md` §6).

## Evidence

- Pinned against not, first A/B (2026-11-21, XeSS on): 38.4 fps against 38.5, -0.13 % (95 % interval -0.46 to +0.14 %)
  (`docs/d3d12.md:1237`).
- Unpinned against pinned (save spot, `cdf99a166`): mean frame 18.88 to 18.79 ms (-0.42 %, 95 % interval -0.63 to
  -0.21 %), p99 21.17 to 20.52 ms, 1 % low 40.2 to 46.3 fps, frames 6 ms or more over their neighbours' median 3.9 to 0.5
  a minute.

## D3D12 equivalent

Rejected: off by default since `cdf99a166`; `RX_D3D12_REPLAY_PIN=1` restores it. The Vulkan back end still pins
(`docs/d3d12.md:1233`); whether Vulkan has the same wait: to verify.

## Class

D

## Lifecycle status

Rejected

## Links

- `docs/d3d12.md` §6 (The replay's core)
- Test: `tests/test_d3d12_replay_pin.py`
- Related: OPT-018
