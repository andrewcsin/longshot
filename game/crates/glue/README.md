# Physics glue hooks

The [reference](../../../docs/dev/reference/native-glue/README.md) describes the behavioral kits and the
provenance of the kernels. The engine would install each piece from `GROUPS` in `src/lib.rs`.

**No piece is wired since `main`'s #2235** (`LONGSHOT_FP_NATIVE`, `main` @ `fe0f4577d`): its lifted float code lost
the per-operation NaN checks and got faster than each geometry kernel. Measured on an offline bench (`main`'s own
object of the routine against this branch's kernel, 2,000 kit cases, 51 interleaved rounds, medians), in ns a call,
the kernel alone against `main` @ `fe0f4577d`'s lift:

| Piece | Entry | Kernel | Main | |
| --- | --- | ---: | ---: | --- |
| box transform | `boxTransform` | 48.07 | 33.21 | slower (48.07 against 33.21), left unwired |
| matrix to quaternion | `matrixQuat` | 16.35 | 18.32 | slower (16.35, and about 7 for the float-control guard it needs, against 18.32), left unwired |
| its second entry | `matrixQuatCopy` | 16.90 | 19.23 | slower (16.90, and about 7 for the float-control guard it needs, against 19.23), left unwired |
| point under a QsTransform | `qsPoint` | 18.08 | 3.54 | slower (18.08 against 3.54), left unwired |

The two quaternion entries' kernel alone is faster than the lift, but a hook must run it inside
`native_hook::fp::at_default` (below, about 7 ns a call on the bench PC), and with that it is slower. Their site rows
are removed, so the lifted routines pay no site flag check; `callbacks()` installs nothing and the shutdown summary is
not written, whatever `HOS_NATIVE_GLUE` says. Damping is off while a stack-residue reader through guessed callers
remains unresolved; its site rows are removed too. The kernels, the hooks and their tests stay: the tests drive each
hook through the handler its mode would install.

When a piece is wired again (its `wired` in `GROUPS` and its site row):

- `HOS_NATIVE_GLUE=0` leaves the sites dormant and runs the lift.
- The default runs each kernel on calls it can answer exactly. HOS_AB can toggle this path between calls.
- `HOS_NATIVE_GLUE=check` runs both implementations and keeps the lifted result. It logs the first mismatch
  at each entry and counts all mismatches. The shutdown summary includes calls answered and declines by reason.

Patched code runs translated (native-hook's README): each entry answers only while the build's `exefs_ranges.txt` says
no ExeFS patch writes a byte of its routine (each a leaf, so its code is that one routine; `src/layout.rs` gives the
lengths and where they come from). Patched, or an older build with no ranges: every call runs lifted and is counted as
declined, "patched or unknown code". It asks once, on the entry's first call.

The engine installs the normal leaf callbacks directly in their slots. With `HOS_FRAME_COST` enabled
the dispatcher counts their hits and CPU time. Each receives the same guest registers as check mode.
Startup selects the mode, and an A/B plan for glue selects callbacks that read
its live side. The callbacks reuse one snapshot of the fixed guest window for the same range checks
and still validate the live FPCR and destination. They mark every successful output. Each thread
counts its calls in its own table and adds it to the run's totals every 256 calls and when it exits,
without a lock; a check-mode mismatch goes into the totals at once. The shutdown summary has every
mismatch, and leaves out at most 255 other calls of each worker still running.

The box adapter tests the box for emptiness first, as the routine does, and reads the vector-table
pointer with `hook_read` only for a box that is not empty, where the routine reads it too; an empty
box is copied without it. The point adapter reads the pointer on each call, as its routine does.
Both decline before writing if the pointer is unavailable. The kernel receives live input and output pointers, preserving
aliasing and store order. Check mode retains its output scratch and overlap handling.

**Float control.** The hooks answer only with FPCR at its default but FZ, and give the kernel FZ as the guest thread
has it. The leaves' kernels leave the host's float control (MXCSR) as they find it, and since `main`'s #2235 a game
thread's MXCSR has FTZ and DAZ set while the guest runs with FZ (`0x9FC0`). So each kernel call, on the plain path and
in check mode's prediction, runs inside `native_hook::fp::at_default`: at the default word `0x1F80`, the word the
offline proofs entered the kernels at, with the caller's whole word put back after. Check mode's lifted run stays
outside it and runs as the game does.

**Reads.** On a call it answers, a hook reads guest memory only on pages the game's routine also reads on that call (or
in the game image, which is always committed), so it cannot commit memory or fault where the routine would not, and its
writes match the routine's byte for byte. The geometry hooks keep to the bytes: the re-proof's read audit (2026-12-06,
Unicorn's read trace of the routine on every answered call, seeds 11 and 31, at 64 GB and just below 2^39, FZ off and
on) found no byte the box transform or the primary quaternion entry reads that its routine does not read on the same
call (none either for the unwired quaternion copy and point transform). So those hooks read only bytes their routine
reads. Check mode's copies of a destination go through the guarded `host_sys::mem::copy_out`, which fails instead of
faulting. Damping is off and its reads were not audited; a wiring trial audits them first.

## Hook timing (before #2235)

These rows were measured against `main` before #2235 and decided the wiring then; the table above replaces them. The
release callback harness used the builder's site code and 320 ordinary inputs per entry, in ns
per call. Each trial ran 51 interleaved rounds with total CPU below 10%. The quaternion copy row is
the median of three trial medians. The point and quaternion copy entries were present for their
timings. The box and primary quaternion entries were measured again with both slower sites removed.

These timings ran with an earlier kit's `hook_read`, a readable-page bitmap (`56ea9062`, on
`native/kit-pre-squash`). The kit this branch is built on (`7a5e2b40`) has a range check and a copy
instead, and the rows were not measured again with it; the box hook has since changed too (it reads
the vector table only for a box that is not empty). The harness kept no spreads. The box row's
"Branch off" is 3.02 ns above main, more than its on-against-main difference (0.62 ns), so the box
row alone is within the harness's noise. Both rows need measuring again on this kit, with spreads.

| Entry | Main | Branch off | Branch on | Decision |
| --- | ---: | ---: | ---: | --- |
| `boxTransform` | 57.10 | 60.12 | 56.48 | Wired then |
| `matrixQuat` | 22.95 | 23.45 | 21.88 | Wired then |
| `matrixQuatCopy` | 21.80 | 22.53 | 21.96 | slower (21.96 against 21.80), left unwired |
| `qsPoint` | 18.19 | 19.06 | 27.13 | slower (27.13 against 18.19), left unwired |

## In the game

Both runs below were before #2235, with the box transform and the primary quaternion entry wired.

- Check run (2026-12-06): all nine native areas merged, every native switch at `check`, child Market
  and child Kakariko, a few minutes each: 0 mismatches.
- CPU A/B at a 60 fps cap, the process's CPU split by A/B side (A/A noise about ±1 %): glue −0.61 %.
  No fps or frame-time numbers have been taken yet.
