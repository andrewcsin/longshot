Write `bounds_kernels.c`, the host kernel for one routine of a game's bounds update (a model's axis-aligned box from
its meshes' local boxes under their bones' 4x4 matrices), from the specification in this folder. TIME BOX: 45 minutes;
at 45 minutes stop and report where you are.

You may read ONLY these files in the kit: `SPEC.md`, `INTERFACE.md`,
`HARNESS.md`, `bounds_kernels.h`. Do NOT open or search anything else: not `check.py`, `shim_80ba37a0.c` or
`bench_box.c` beyond running `check.py`, not the work folders it builds in, not the earlier rewrite tools or
any other folder of this repository, not the Longshot repositories or worktrees or their git history, not the
translated game code, not the game image, not notes. Your only feedback is `check.py`'s output (pass or fail, and for a
mismatch the case's inputs, the expected bytes and yours).

Write the one file `bounds_kernels.c`, in your own structure and names, implementing
`bounds_model_box_80ba37a0` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and operand order exactly:
the six words and the status bits must be identical to the game's, and a call you cannot answer exactly must be
declined with nothing written. Under flush-to-zero, a call in which a product or fused multiply-add of the box under a
matrix meets SPEC.md's flush boundary class (section 0) must be declined (`VALUE`) even though the Arm's bits are known:
the check fails a done call there. A done call also hands back what the routine leaves below the stack top
(`res->left`, SPEC.md 4.1): the check compares those bytes too. Plain C (GNU C11) with x86 intrinsics behind the compiler's feature macros; it must
also compile warning-free for AArch64 (the check does that).

Speed is a requirement, not a bonus: the kernel must be at least as fast as the reference numbers in `HARNESS.md`
(section 2, every row), within measurement noise. Do the four lanes of a box under a matrix together with SSE; keep
the per-call and per-mesh overhead small (the one-bone rows are about 50 ns a call). If it stays slower somewhere,
report which rows and why.

Check with (from `the development checkout`; the script puts the compiler on PATH itself):

```
venv\Scripts\python.exe -I check.py bounds_kernels.c --work <work>
```

then with `--no-exact --bench` added. Use `--cases 2000 --seeds 11` for quick rounds while you work. Done means:
`OVERALL: PASS` at the default size (seeds 11, 12, 31 and 32, 20,000 cases each, all four builds), declines of plain calls no
more than HARNESS.md's reference numbers, and the bench at or under the reference's numbers.

Report: done or not; the final check's summary lines (calls done and declined by reason per seed and build,
mismatches); the bench lines against HARNESS.md's numbers; the file's line count; elapsed time; anything in the spec
you found unclear or had to guess.
