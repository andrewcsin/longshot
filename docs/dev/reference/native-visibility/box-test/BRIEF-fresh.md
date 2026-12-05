Write `visibility_kernels.c`, the host kernel for one routine of a game's render calculation (the box-against-view
test: can a model's box be seen through the view's culling volume, a box and up to six planes), from the specification
in this folder. TIME BOX: 45 minutes; at 45 minutes stop and report where you are.

You may read ONLY these files in the kit folder: `SPEC.md`,
`INTERFACE.md`, `HARNESS.md`, `visibility_kernels.h`. Do NOT open or search anything else: not `check.py`,
`shim_80029240.c` or `bench_box.c` beyond running `check.py`, not the work folders it builds in, not any other folder of
this repository, not the Longshot repositories or worktrees or their git history, not translated game code, not the
game image, not notes. Your only feedback is `check.py`'s output (pass or fail, and for a mismatch the case's inputs,
the expected values and yours).

Write the one file `visibility_kernels.c` in the output folder, in your own structure and names,
implementing `vis_box_80029240` and `vis_box_80029240_scalar` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s
formulas and operand order exactly: the answer and the status bits must be identical to the game's, and a call you
cannot answer exactly must be declined. Under flush-to-zero, a call in which a plane product meets SPEC.md's flush
boundary class (section 0) must be declined (`VIS_BOX_BOUNDARY`) even though the Arm's answer is known: the check fails
a done call there.

Speed is a requirement, not a bonus: `vis_box_80029240` must be at least as fast as the numbers in `HARNESS.md` (the
bench's mean over its 14 rows: 32.8 ns a call for the kernel alone, 41.6 ns through the hook), within measurement noise, and no row much slower than
the reference's row. The usual call tests six planes with ordinary values: make that path short (the four lanes of a
plane, or several planes at once, with SSE). If it stays slower, report which rows and why.

Check with (from the runner working directory):

```
venv\Scripts\python.exe -I <kit>/check.py <output>/visibility_kernels.c --work <scratch>/work
```

then with `--no-exact --bench` added. Use `--cases 2000 --seeds 11` for quick rounds while you work. Done means:
`OVERALL: PASS` at the default size (seeds 11, 12, 31 and 32, 20,000 cases each, all four builds), the line `declines of plain
view tests ...: 0 with a plane count 1 to 6` for every build, and the bench means at or under the numbers in HARNESS.md.

Report: done or not; the final check's summary lines (calls done and declined by reason per seed and build,
mismatches); the bench's rows and `=> mean` line against HARNESS.md's numbers; the file's line count; elapsed time;
anything in the spec you found unclear or had to guess.
