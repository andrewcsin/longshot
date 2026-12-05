# Brief for the session that writes the sphere merge kernel

This is the complete instruction for the implementing session. It has access only to the files named here and to the
output of `check.py`.

---

Write `bounds_sphere.c`, the host kernel for one routine of a game's model bounds code (the sphere merge: the smallest
sphere holding two bounding spheres, or a copy of the larger when one lies inside the other), from the specification
in this folder. TIME BOX: 45 minutes; at 45 minutes stop and report where you are.

You may read ONLY these files in the kit directory: `SPEC.md`, `INTERFACE.md`,
`HARNESS.md`, `bounds_kernels.h`. Do NOT open or search anything else: not `check.py`, `shim_sphere.c` or
`bench_sphere.c` beyond running `check.py`, not the work folders it builds in, not `bounds-rewrite-tools`
or any other folder of this repository, not the Longshot repositories or worktrees or their git history, not the
translated game code, not the game image, not notes. Your only feedback is `check.py`'s output (pass or fail, and for a
mismatch the case's inputs, the expected bytes and yours).

Write the one file `bounds_sphere.c`, in your own structure and names, implementing
`bounds_sphere_800a8000` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas, grouping and order exactly:
the stored bytes must be identical to the game's, and a call you cannot answer exactly (outside SPEC.md section 3's
class) must be declined with nothing written.

Speed is a requirement, not a bonus: the kernel must be at least as fast as the reference in `HARNESS.md` (mean of the
nine bench rows 58 to 60 ns a call, row by row as in its table), within measurement noise. The call is short: the
class test and the arithmetic should cost little beside the square root and the two divisions; do the four lanes
together with SSE where the spec computes four lanes, behind the feature macros with a plain C path beside it. If it
stays slower, report which part and why.

Check with (from `<tool directory>`):

```
venv\Scripts\python.exe -I check.py bounds_sphere.c --work <working directory>\scratch\revive\sphere\work
```

then with `--no-exact --bench` added. Use `--cases 2000 --seeds 11` for quick rounds while you work. Done means:
`OVERALL: PASS` at the default size (seeds 11, 12, 31 and 32, 20,000 cases each, all three builds and the AArch64 compile), the
line `declines of plain spheres ... with the gate open: {}` for every build, at least the reference's count of calls
done (HARNESS.md), and the bench's `=> mean` line and rows at or under the numbers in HARNESS.md.

Report: done or not; the final check's summary lines (calls done by path and declined by reason per seed,
mismatches); the bench rows and the `=> mean` line against HARNESS.md's table; the file's line count; elapsed time;
anything in the spec you found unclear or had to guess.
