# OPT-002: Global loads read the guest page table, each draw choosing (GP_TABLE=3)

## ID

OPT-002

## Source location

- `gpu/d3d12/d3d_shader.cpp:2143` (`gp_table_mode`: unset is 3; 0, 1, 3 and 4 kept; any other value 0)
- `gpu/d3d12/d3d_draw.cpp:2611` (the rule, `gp_rule`, set from `storage_view`) and `gpu/d3d12/d3d_draw.cpp:3109`
  (`push_block` sets bit 0 of the pushed page table word for a draw that must search)
- Vulkan origin: `gpu/vk/vk_coopmat.cpp:813` (`graphics_table_loads`, `RX_VK_GP_TABLE`, 1 by default where the device
  imports host memory with device addresses)
- Commits: `367140e9f` (Vulkan, #2103), `6f87e636e` (D3D12, 2026-11-22), `52c4b5f39` (D3D12 default back to 3,
  2026-11-28)

## Original problem

Each global load searched every bound storage buffer and its tables before reading the page table: two constant-buffer
reads, a heap handle, `GetDimensions` and 64-bit compares per bound buffer. Stages with pointers came out 4 to 19 times
the DXIL of those without, and the market's main pass took 7.34 ms on the B580 (`6f87e636e`, `docs/d3d12.md:537`).

## Explanation

Each global load is translated both ways in one program, behind one branch on bit 0 of the page table word in the push
block (`table_per_draw`). The bit is the same for the whole draw, so the branch is uniform. `push_block` sets the bit
only for a draw whose bindings the table does not give: a live copy written earlier in the list or by this draw, a
snapshot in the storage ring, a range outside the table's windows, a pointer table's pool on the other side of the mirror
twin, or no table. Stores and atomics keep the search.

## Rationale

The Vulkan back end reads the page table alone (`367140e9f`). On D3D12 the table alone (`=1`) is wrong where a bounce
home is live (a pointer reads the pool behind the copy), so the per-draw rule keeps the search only where needed
(`docs/d3d12.md:544`). It is the default because `=4` (OPT-003) draws a wrong picture.

## Hardware dependency

Measured on Intel Arc B580 at 2048x1152 (`docs/d3d12.md:595`). Driver version for this measurement: to verify (not
stated in §3.8's measurement). Not vendor-gated in the code.

## Limitations

- The two-way programs cost about 0.9 ms of main pass against the table alone, because the search code is in the
  program even when it does not run (`docs/d3d12.md:595`).
- The stamp takes the setting: changing it retranslates all programs.
- `=1` is a timing bound only, not correct.

## Evidence

From `docs/d3d12.md:595` and commit `6f87e636e` (2026-11-22, B580, 2048x1152, market, program cache warm, one run each):
main pass 7.34 ms searched in every draw, 4.33 ms with the rule, 3.52 ms with the table alone; GPU time in command lists
17.14, 14.07 and 12.37 ms; frame 21.26 ms (47.0 fps) to 18.36 ms (54.5 fps). The rule sends about 41 draws a frame to the
search (1.4 % of those with global loads).

## D3D12 equivalent

Adopted, the default: `gpu/d3d12/d3d_shader.cpp:2143`. `RX_D3D12_GP_TABLE_DRAWS` (`gpu/vk/switches.def:327`) forces all
draws to search (`=1`) or none (`=2`) for measurement.

## Class

A

## Lifecycle status

Adopted

## Links

- `docs/d3d12.md` §3.8, "The page table alone" and "Each draw choosing"
- Vulkan PR #2103 (commit `367140e9f`)
- Tests: `tests/test_d3d12_gp_table_rule.py`, `tests/test_d3d12_gp_table_default.py`
- Related: OPT-001, OPT-003, OPT-008 (bounce homes are why `=1` is wrong)
