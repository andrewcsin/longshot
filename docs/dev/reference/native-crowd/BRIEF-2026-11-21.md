# The brief of the session that wrote the crowd kernels

`crowd_kernels.c` (now `game/crates/crowd/kernels/crowd_kernels.c`) was written on 2026-11-21 by a fresh session given only this brief, the files it names and the
output of `check.py`, a local wrapper that runs the offline harness on a candidate file and prints pass or fail and, for a
mismatch, the case's inputs, the expected bytes and the candidate's. The instruction follows as given, with its local paths
shortened.

---

Write `crowd_kernels.c`, the host kernels for three Havok AI collision avoidance routines, from the specification in this
folder. TIME BOX: about 30 minutes; at 30 minutes stop and report where you are.

You may read ONLY these files: `SPEC.md`, `INTERFACE.md`, `HARNESS.md`, `crowd_kernels.h` in the spec folder. Do NOT open
or search anything else: not `check.py`'s sources beyond running it, not the harness folder, not the Longshot repository's
crowd files or their git history, not the translated game code, not the game image, not notes. Your only feedback is
`check.py`'s output (pass or fail, and for a mismatch the case's inputs, the expected bytes and yours).

Write the file at `crowd-spec-run/crowd_kernels.c`, in your own structure and names, implementing the interface in
`crowd_kernels.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and evaluation order exactly: the
results must be bit-identical, including flags and declines.

Speed is a requirement, not a bonus: the kernels must be at least as fast as the numbers in `HARNESS.md` (226, 414 and
1,073 ns a call), within measurement noise. Use SSE2 vectors where the spec computes lanes together. If a kernel stays
slower, report which part and why.

Check with `check.py crowd-spec-run/crowd_kernels.c`, then with `--longshot` and `--bench`. Done means: 0 mismatches over
seeds 11 and 12, 20,000 cases a routine, both builds; the Longshot test ALL PASS; the bench at or under the old numbers.

Report: done or not, the check results, the bench numbers against the old ones, line count, elapsed time.

---

The result (2026-11-21, about 23 minutes): 0 mismatches over seeds 11 and 12, 20,000 cases a routine, in both the
x86-64-v3 and the plain x86-64 build; `tests/test_oot_crowd.py` ALL PASS; per call 228, 405 and 958 ns against the
earlier kernels' 226, 414 and 1,073 ns.
