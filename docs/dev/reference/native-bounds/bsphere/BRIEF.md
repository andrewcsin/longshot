# Brief for the session that writes the bounding-sphere kernel

The complete prompt for the implementing session, from `run\briefs\implementer.md`. The run's `dispatch` tool makes its
folder with `SPEC.md`, `INTERFACE.md`, `HARNESS.md`, `bounds_bsphere.h` and `run_check.py`.

---

Write `bounds_bsphere.c`, the host kernel for **a model's bounding sphere from its bones' spheres** (one routine of a
game's model bounds code: each local sphere placed with its bone's matrix, and all of them folded into one bounding
sphere record), from the specification in this folder. Time box: 90 minutes; at the end of it, stop and report where
you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and
`bounds_bsphere.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository,
no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only
feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `bounds_bsphere.h` exactly
as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be
bit-identical, including the float status bits and the declines. Where the spec computes several lanes together, you may
compute them together with SSE or AVX2 vectors (SSE2 on every build; AVX2 and FMA3 only where the build has them,
`-march=x86-64-v3`, behind the compiler's feature macros, with a portable C path beside them for the AArch64 compile);
keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

**Speed is a requirement, not a bonus:** at or under 281 ns a call on `--bench` (the `=> mean` line over its nine rows; row by row, the reference column of `HARNESS.md` section 2), within noise. If it stays slower, say
which part and why.

Check with:

    python run_check.py bounds_bsphere.c
    python run_check.py bounds_bsphere.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes
`check.log` in this folder. `--seeds 11 --cases 2000` makes a quick round while you work.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, every build variant, the
data at the game's high addresses; that includes every coverage line matching the reference's outcomes case by case),
and the bench at or under the target.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined
counts; the bench against the target; the kernel's line count; the time taken; anything in the spec you found
ambiguous, quoted, with what you assumed.
