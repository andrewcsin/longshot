# Brief for the session that writes the physics glue leaves

This is the complete instruction for the implementing session. It has access only to the files named here and to the
output of `check.py`.

---

Write `glue_kernels.c`, the host kernels for three small leaf routines of a game's physics glue (a rotation matrix to a
normalised quaternion; an axis-aligned box under a transform, rounded outwards; a point under a QsTransform), from the
specification in this folder. TIME BOX: 45 minutes; at 45 minutes stop and report where you are.

You may read ONLY these files in the leaves kit: `SPEC.md`, `INTERFACE.md`,
`HARNESS.md`, `glue_kernels.h`. Do NOT open or search anything else: not `check.py`, `shim_glue.c` or `bench_kit.c`
beyond running `check.py`, not the work folders it builds in, not the glue rewrite tools or any other folder
of this repository, not the Longshot repositories or worktrees or their git history, not the translated game code, not
the game image, not notes. Your only feedback is `check.py`'s output (pass or fail, and for a mismatch the case's
inputs, the expected bytes and yours).

Write the one file `glue_kernels.c` in your implementation directory, in your own structure and names, implementing the
three functions of `glue_kernels.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and evaluation
order exactly: the stored bytes and the status bits must be identical to the game's, and a call you cannot answer
exactly must be declined with nothing written; a call in SPEC.md 0's flush boundary class is declined even where you
could answer it (the check fails a done call there).

Speed is a requirement, not a bonus: through the same hook, each kernel must be at least as fast as the reference
numbers in `HARNESS.md` (about 28-33 ns a call for the quaternion, 165-225 ns for the box, 46-53 ns for the
QsTransform point on the bench's rows), within measurement noise; and it must do at least as many calls as the
reference does (the "done" counts in `HARNESS.md`). Use SSE vectors where the spec computes four lanes together; keep the
checks that decide a decline cheap (a call that is done is the usual case). If a kernel stays slower, report which part
and why.

Run the kit check against the candidate in a private work directory, then run it with `--no-exact --bench` added. Use `--cases 2000 --seeds 11` (and `--builds v3` while iterating) for quick
rounds. Done means: `OVERALL: PASS` at the default size (seeds 11, 12, 31 and 32, 20,000 cases each, all four builds), the
lines `declines of plain calls ... with the gate open: {}` for every routine and build, done counts at or above the
reference's, and the bench rows at or under the reference's.

Report: done or not; the final check's summary lines per routine (done, declined by reason, mismatches); the bench rows
against the reference's; the file's line count; elapsed time; anything in the spec you found unclear or had to guess.
