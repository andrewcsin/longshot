# Brief for the session that writes the rotation step kernel

This is the complete instruction the implementing session receives. It has access only to the files named here and to
the output of `check.py`.

---

Write `bounds_rot.c`, the host kernel for one stretch of the game's transform history ("the rotation step": the
relative rotation between an object's previous and latest orientation as a unit quaternion and a unit axis, in binary64
arithmetic), from the specification in this folder. TIME BOX: 45 minutes; at 45 minutes stop and report where you are.

You may read ONLY these files in `<kit>\`: `SPEC.md`, `INTERFACE.md`,
`HARNESS.md`, `bounds_rot.h`. Do NOT open or search anything else: not `check.py`'s source (run it, do not read it),
not the harness folder `<harness>`, not any Longshot repository or worktree
(`<checkouts>`, `<local-builds>`) or its git history, not the translated game code (`build-hookshot\...\gen`), not
the game image, not other folders under `<kits>`, `build-native` or `<implementations>`, not notes. Your only
feedback is `check.py`'s output (pass or fail, and for a mismatch the case's inputs, the expected values and yours, by
the result field's name).

Write one file, `<implementation>\bounds_rot.c`, in your own structure and names, implementing
`bounds_rot.h` exactly as `INTERFACE.md` describes: plain C (`-std=gnu11`), warning-free under `-Wall -Wextra -Werror`
in every build the check makes (x86-64-v3, x86-64-v2, plain x86-64, x86-64-v3 with `-ffp-contract=on`, and an AArch64
compile). Follow `SPEC.md`'s formulas, operand order and evaluation order exactly: the results must be bit-identical,
and so must every value handed back (`SPEC.md` 5). Decline exactly where `SPEC.md` 2 says you must; decline as little
as you can beyond that.

Speed is a requirement, not a bonus: the kernel must be at least as fast as the numbers in `HARNESS.md` (section 3),
within measurement noise, on every row, and it must answer at least as many calls as `HARNESS.md` says (sections 1 and
3). Use the host's double arithmetic with a hardware fused multiply-add, and a cheap test for the decline rule
(`SPEC.md` 6). If it stays slower somewhere, report which row and why.

Check with (from `<tooling>`; `check.py` puts the compiler folder
`<tooling>\build-hookshot\builder\llvm-mingw\bin` on PATH itself):

```
venv\Scripts\python.exe -I <kit>\check.py <implementation>\bounds_rot.c --work <scratch>
```

then the same with `--bench --no-exact` for the speed (`--cases 2000 --seeds 11` is a quick exactness run while you
work; the first build compiles the game's translated routine once, about a minute). Done means: `OVERALL: PASS` at the
default size (seeds 11, 12, 31 and 32, 20,000 cases a seed, every build), the answered counts at or above HARNESS.md's, and the
bench at or under the numbers in HARNESS.md.

Report: done or not; the last check's summary lines (per build: answered, declined by the kernel, MISMATCHES; OVERALL);
the bench numbers against HARNESS.md's; the file's line count; the elapsed time; anything in SPEC.md or INTERFACE.md that
was unclear or that you had to find out from a mismatch.
