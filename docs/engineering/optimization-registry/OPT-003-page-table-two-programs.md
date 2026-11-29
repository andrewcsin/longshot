# OPT-003: Two programs per global-load program, the pipeline choosing (GP_TABLE=4)

## ID

OPT-003

## Source location

- `gpu/d3d12/d3d_shader.cpp:2143` (`gp_table_mode`; `=4` kept as a switch value, no longer the default)
- `gpu/d3d12/d3d_shader.cpp:495` (each emission's global-load mode under a lock), `gpu/d3d12/d3d_shader.cpp:1030`
  (programs whose search variant was given up)
- `gpu/d3d12/d3d_draw.cpp:2633` (which programs choose by pipeline)
- `gpu/vk/switches.def:326` (the switch row and why `=4` is not the default)
- Commits: `236f837ef` (`=4` added, 2026-11-23), `37894eb5d` (mesh programs too), `09b84d8d4` (`=4` default with the
  recorder, 2026-11-23), `52c4b5f39` (default back to 3, 2026-11-28)

## Original problem

With `=3` (OPT-002) the search code sits in every program with pointers though it seldom runs; the main pass took about
1 ms more than with the table alone (`236f837ef`).

## Explanation

A graphics or compute program with global loads is translated twice: T reads the page table alone, S searches the
storage buffers first. The draw's pipeline is T's or S's by the same rule as `=3`, so no load carries the branch. S has
its own front end; it must bind T's registers and read T's vertex inputs, else it is logged and the draws that must
search are left out. Mesh fallback programs are translated twice too, and a mesh batch's members choose together. The
program cache keeps S beside T.

## Rationale

Remove the cost of the unused branch and search code from the common path (`236f837ef`, `docs/d3d12.md:561`).

## Hardware dependency

Intel Arc B580; the wrong picture was seen with Mesa's `spirv_to_dxil` on the B580 (`tests/test_d3d12_gp_table_default.py`
docstring). Whether other GPUs show it: to verify.

## Limitations

- Harmful in its current form: T's program draws OoT's market windows white, though T and `=3`'s table branch read the
  same memory. T's SPIR-V is `=3`'s table branch without the outer branch, so the fault is in what Mesa or the driver makes
  of it; which stage is open (`docs/d3d12.md:561`, `docs/d3d12-continuing.md` §3 item 2).
- Cold-start cost: about 27 % more DXIL to make than `=3` (83.4 MB against 65.5 MB for one build's programs,
  `docs/d3d12.md:561`).

## Evidence

- Market (2026-11-23, B580, 2048x1152, recorder on, cache warm, one run each; `236f837ef`, `docs/d3d12.md:561`): GPU in
  command lists 11.69 ms against 13.01 (`=3`) and 10.98 (`=1`); main pass 3.35 against 4.42 and 3.41; frame 14.29 ms
  (70.0 fps) against 15.55 ms (64.3 fps) and 13.50 ms (74.1 fps).
- Gate-to-field route (2026-11-28, B580, 2560x1440): `=3` 14.4 to 15.4 ms a frame, `=4` 12.9 to 14.5 ms
  (`docs/d3d12.md:561`).
- `docs/d3d12-continuing.md` §3 item 2 calls it "about 1 ms a frame" faster.

## D3D12 equivalent

Exists only in D3D12, as `RX_D3D12_GP_TABLE=4`; not the default since `52c4b5f39`. Suggested next step, as written in
`docs/d3d12-continuing.md` §3 item 2: translate the windows' program both ways and compare the DXIL.

## Class

D (harmful in its current form: wrong picture; faster when right)

## Lifecycle status

Investigating

## Links

- `docs/d3d12.md` §3.8, "Two programs"
- `docs/d3d12-continuing.md` §3, item 2
- Test: `tests/test_d3d12_gp_table_default.py`, `tests/test_d3d12_gp_two_programs.py`
- Related: OPT-002
