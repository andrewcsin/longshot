# Brief for the session that writes the trigger kernels

The complete prompt the implementer received (2026-12-05, from the run's implementer template). The November brief, `BRIEF-2026-11.md`, described the reference kernel and was not used again.

---

Write `fxt_kernels.c`, the host kernel for **two small routines of a game's effect and sound code (the emitter axes: an effect's matrix split into unit axes and lengths; the angle fraction: a sound's angle against an axis of the listener's frame, mapped to a fraction between two limits); implement `fxt_emitter_axes` and `fxt_angle_fraction`**, from the specification in this folder. Time box: 45 minutes; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `fxt_kernels.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `fxt_kernels.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be bit-identical, including every status bit and the declines: a call you cannot answer exactly is declined with nothing written. It must compile without a warning under `-Wall -Wextra -Werror` in all three builds. Where the spec computes several lanes together, you may compute them together with SSE or AVX2 vectors (plain x86-64, SSE2; fused multiply-add where the spec says `fma`, through `fmaf` when `__FMA__` is defined); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

**Speed is a requirement, not a bonus:** at or under 71.7 (the emitter axes' `=> mean`) and 152.0 (the angle fraction's `=> mean`), from HARNESS.md section 2, every row `declined 0` ns a call on `--bench`, within noise. If it stays slower, say which part and why.

Check with:

    python run_check.py fxt_kernels.c
    python run_check.py fxt_kernels.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes `check.log` in this folder.)

Use `--cases 2000 --seeds 11` for quick rounds while you work.

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, every build variant, the data at the game's high addresses), the lines `declines of plain calls with the gate open: {}` for every routine in the v3 build, and the bench at or under the target.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined counts; the bench against the target; the kernel's line count; the time taken; anything in the spec you found ambiguous, quoted, with what you assumed.
