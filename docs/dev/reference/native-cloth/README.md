# Native cloth from specs: where it stands and how to finish it

The Havok cloth of `HOS_NATIVE_CLOTH` runs on thirteen host kernels. The review of this pull request asked that the
kernels not be written from the game's instructions and that the hooks stop rebuilding the routines' exit state. All
thirteen kernels have now been rewritten from behavioural specs. Three are wired into the build at this head. The other
ten are written and proven offline, but their hook code ("the glue", in `host/oot_cloth.c`) is not adapted yet: that is
the work left, and this page says how to do it.

**Nothing at this head has been built or run in the game.** The tests named below pass. The timings quoted were mostly
taken on a busy PC and should be repeated.

## How each kernel was made

For each piece a kit was written: `SPEC.md` (what the routine computes: the data, every case, every formula, the order
of the float operations where the bits depend on it; no instruction names, registers, addresses or branch layout),
`INTERFACE.md` and a header (arguments and results by meaning), and a pass / fail check. The kernel was then written by
a separate run that was given only that kit: not the earlier kernel, not the game's code, not its disassembly.
`BRIEF.md` in each folder is the instruction that run received. Eleven kernels were written by Grok 4.7 and one by
Codex (the bending pass); Codex also did a speed pass on the bend links kernel, working only from the kit and that file.

The check runs the game's own routine from the user's dump under Unicorn and compares it with the kernel behind a
stand-in for the hook: every byte of memory the case can touch, the float status, and the registers a caller (or the
rest of the function) can see. Every kernel has 0 mismatches on at least four seeds of 20,000 cases, two of which the
implementing run never saw, in three builds (x86-64-v3, x86-64-v2, plain x86-64). Each kit was proven first: the
earlier kernel passes it, and deliberately broken copies fail. The check needs a game dump and is not in this
repository; `harness/` in each unwired piece's folder holds its files as reference only (see "What `harness/` is").

## The thirteen pieces

| Piece (folder) | Game routine | Wired at this head | Lines | Speed against the earlier kernel (new / old) |
|---|---|---|---|---|
| Bending pass (`bend`) | f_81c7f880, whole function | yes | 549 | 0.84 to 0.92 |
| Anchor pass (`anchor`) | f_81c7bd00, whole function | yes | 613 | 0.86 to 0.95 |
| Prepare Matrices (`matrices`) | f_81cdff40, whole function | yes | 319 | 0.50 |
| Tethers (`tether`) | loop in f_81c88940 | no | 251 | 0.90 to 0.97 |
| Particle boxes (`aabb`) | loop in f_81b38800 | no | 352 | 0.82 to 0.86 |
| Capsule cull (`cull`) | loop in f_81b5a3c0 | no | 448 | 0.62 to 0.88 |
| Verlet step (`verlet`) | loop in f_81c66a60 | no | 490 | 0.50 to 0.96 |
| Link pass (`link`) | loop in f_81c86720 | no | 359 | mean 0.98; one row 1.08 to 1.10 (42 links, clean lanes): time it again |
| Bend links (`bend_link`) | loop in f_81c7d2e0 | no | 497 | 0.73 to 0.81 |
| Skinning (`skin`) | blocks in f_81db9a40 | no | 547 | 0.75 to 0.88 (x86-64-v3) |
| Bone deform (`bones`) | loop in f_81ce6500 | no | 637 | 0.96 to 1.00 |
| Capsule collision (`capsule`) | batches and singles in f_81b8c000 | no | 766 | 0.81 to 1.01 |
| Sphere collision (`sphere`) | batches in f_81c1a240 | no | 561 | 0.18 to 0.45 against the table evaluator |

For the three wired pieces this folder holds the spec, the interface and the brief; their kernels are in `host/`. For
the ten others it also holds the header and the kernel, with `.txt` added to every file that is not Markdown so that
no build step or check picks them up: `cloth_tether.cpp.txt` is `host/cloth_tether.cpp` once it is wired.

## What changed for the three wired pieces (the model for the rest)

Commit "perf(host): the three whole-function cloth pieces from specs, hooked on what a caller can see" is the pattern:

- **Bending pass, anchor pass:** the hook writes no register at all. It fills the call struct, calls the kernel, ORs the
  kernel's status bits into FPSR and marks the written slots. The anchor's hook is at the head of the routine only: the
  resume inside the game's loop and the exit splice are gone, and a call is done whole or left to the translated
  routine whole. One caller each; neither reads a caller-saved register or the flags after the call.
- **Prepare Matrices:** the hook writes the output, FPSR, and seven vector values the routine leaves, and nothing
  else. Those seven are kept because 20 of the routine's 60 call sites can read them: the caller's blend uses them when
  the next vertex has no bone influences. The build-time tables for this routine are gone.
- **Check mode** for these three compares the memory written, FPSR and the callee-saved registers (plus the seven
  values), not the scratch registers or the flags.

## How to wire one of the ten

Each of the ten replaces a loop inside a larger routine, so the translated code runs before and after it. Per piece:

1. **Files.** Copy `<piece>/cloth_<x>.cpp.txt` and `<piece>/cloth_<x>.h.txt` over `host/cloth_<x>.cpp` and `.h`. Do not
   rework the kernel: it was written from the spec. A plain x86-64 build with warnings as errors may need `(void)` for a
   variable that only the SSE4.1 path uses (the link kernel has one, `gmx`); that is the only kind of edit made so far.
2. **The hook in `host/oot_cloth.c`.** Fill the new call struct from the registers and memory the old hook already
   reads (the fields are renamed by meaning; `INTERFACE.md` lists them), call the new entry point, OR its status bits
   into FPSR, mark the memory it wrote. Then write back what the rest of the routine needs, see the next section.
   `harness/` shows the exact mapping the offline check used: the shim there is a stand-in for this hook and does the
   same job (for `aabb`, `cull`, `verlet` and `capsule` the shim is a C text inside `check.py.txt`).
3. **Declines and diagnostics.** The old `..._why` and `..._scalar` entry points, `slow` / `wway` counters and
   `..._has_simd` helpers are gone. `HOS_CLOTH_DECLINES` uses the result's `why` field, or drops the per-value naming.
4. **Check mode.** Keep it as a comparison at the loop's end, but compare what is handed back, the memory and FPSR.
5. **Comments.** The reviewer listed instruction mnemonics in comments of `oot_cloth.c`. In the parts still to do they
   are at about lines 979 (link), 1042 (bend link), 1097 (tether), 1363 (particle boxes), 1864 (capsule tail) and 2359
   (bone deform) at this head. They go with each piece's rewrite; say what the code does instead.
6. **Tests.** `tests/test_oot_cloth.py` and `tests/test_cloth_kernels.py` name the old interfaces for the link, bend
   link and tether pieces; `tests/test_cloth_loops.py` for particle boxes and the cull; `tests/test_cloth_step8.py` for
   Verlet; `tests/test_cloth_step12.py` for skinning and bone deform; `tests/test_cloth_step9.py` and
   `test_cloth_step10.py` for the two collision pieces.

### What each hook hands back

"Read later" is the result of a data-flow pass over the routine after the loop and, where they could be found, its
callers. "In place at the return" means nothing in the routine reads the value, but it is still in a scratch register
when the routine returns; by the calling convention a caller cannot rely on it, and the callers that could be traced
do not read it. Whether those values are still written back is the maintainers' call (the review's Blocking 2).

| Piece | Entry point | Stops part way? | Handed back, by meaning | Read later |
|---|---|---|---|---|
| Tethers | `cloth_tether_81c88940` | yes, at a record boundary (`done`) | the last record's two indices, stored vector, move, pull, length, reciprocal length, stiffness | none in the routine; in place at the return |
| Particle boxes | `cloth_aabb_81b38800` | no (the hook answers an empty count) | the three boxes' six corners; the last particle's position, mask and midpoint; the last tracked particle's look-ahead | only the six corners (and one pointer the hook sets) |
| Capsule cull | `cloth_cull_81b5a3c0` | no | the count taken; the last particle's verdicts and a last-decision word | only the count |
| Verlet step | `cloth_verlet_81c66a60` | no | values of the last group of four and of the last single particle | none |
| Link pass | `cloth_link_pass` | yes, at a link boundary | the last link's slots, reciprocal length, inverse masses, stiffness and positions | none found; in place at the return |
| Bend links | `cloth_bend_link_pass` | yes, at a link boundary | the last link's slots, new position, step, inverse mass, reciprocal length, push and stiffnesses | none found; in place at the return |
| Skinning | `cloth_skin_81db9a40` (one block of 16 vertices) | per block | the last vertex's sums and blended columns | none |
| Bone deform | `cloth_bones_81ce6500` | no | the last bone's origin, axes, unit axes and scale factors, two triangle indices | none |
| Capsule collision | `cloth_capsule_batches`, `cloth_capsule_singles` | yes (`done`) | only how many were done | the list position after the batches, which the hook sets from `done` |
| Sphere collision | `cloth_sphere_records` | yes (`done`) | only how many were done | the same list position |

Notes for single pieces:

- **Skinning.** The old hook computed the game's own jump-table target and dispatched on it. The new one chooses the
  path from the block's format byte: 0 to 3 mean 4, 3, 2 or 1 influences with 8-bit weights (the kernel gets the
  count); 4 to 7 are the 16-bit formats, which stop the walk so the translated loop does that block; above 7 is an
  empty block. The table read, the table overlap check and the target arithmetic go.
- **Capsule and sphere collision.** These kernels do every batch of 16 of a call, the last one included. Of everything
  a call's last batch leaves behind (for the capsule 276 values in registers, vector lanes and words of the routine's
  stack frame), one is read afterwards: the list position, which is the list start plus 32 bytes a batch done. So on
  "all done" the hook sets that one register and continues after the batches; on a partial stop it sets the loop state
  for batch `done` as now. The sphere kernel takes its inputs from the routine's frame and from the collidable
  (`harness/shim_81c1a240.c.txt` shows which words), and its float-mode gate is inside the kernel.

## Removing the build-time generator

Once both collision pieces are wired, these are unused and go: `host/cloth_lastrec.cpp` and `.h` (the table
evaluator), the last-record part of `nx2/cloth_gen.py`, `nx2/cloth_sym.py`, their step in `nx2/build.py`, the generated
`cloth_lastrec_tables.h`, and the tests of the tables (`tests/cloth_tables.py` and the parts of
`tests/test_cloth_step9.py` and `test_cloth_step10.py` that use them). With them goes the composition proof that added
about 27 s to a first build (the review's Blocking 3) and the second reader of the game's instructions (the last
bullet of Blocking 2).

## Testing

1. The suites: `tests/test_oot_cloth*.py`, `tests/test_cloth_*.py`, `test_switch_table`, `test_patch_hooks_defined`.
   At this head they pass; `test_dev_packs`, `test_high_fps_fixes`, `test_lift_cache`, `test_song_note_cue` and
   `test_host_guest_writes` fail the same way without this branch's commits.
2. A build, then the game with `HOS_NATIVE_CLOTH=check` in a place with cloth (the child Market, Kakariko Village):
   every `MISMATCHES` count in the `oot: cloth` log lines must be 0.
3. Speed: the same build with `HOS_NATIVE_CLOTH=0` against `=1`, interleaved runs, at least ten pairs, the frame rate
   capped where the PC holds it. Cloth's own thread time a frame is the clearest figure; the earlier kernels measured
   -63 % there.

## Open points

- The link pass at 42 links with clean lanes measured 8 to 10 % slower than the earlier kernel in two rounds on a
  busy PC; every other row was level or faster. Time it again; if it holds, it needs a speed pass.
- The skinning kernel is level with the earlier one in the x86-64-v2 build, 4 to 5 % slower on the smallest calls.
- `bend/SPEC.md` section 4.2 puts "(all four lanes)" after lists of several names; the scope should be said per name.
- The review asked whether any caller of the leaves reads a caller-saved register or the flags after the call. Bending
  pass: one caller, no. Anchor pass: one caller, no. Prepare Matrices: yes, at 20 of 60 sites, the seven values above.
- A word of the routine's stack frame that only a later, unrelated function could read as an uninitialised local is
  not reproduced (the review's rule: memory, the return value and the callee-saved registers are what is observable).

## What `harness/` is

For each unwired piece: the check's driver script (`check.py.txt`) and, where it is a file of its own, the shim that
stands in for the hook. They cannot run from this repository: they drive the user's game dump under Unicorn and a
harness that is not published. They are here for one reason: the shim shows exactly which value the hook has to put
where, for the routine to go on after the loop. Delete the folders when the pieces are wired.
