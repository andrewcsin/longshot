# Brief for the session that wrote the curve kernel

The complete prompt the implementing run received (its kernel is `game/crates/animation/kernels/anim_curves.c`, written
on 2026-12-05 by a second run after the first was retired: README.md, "How the kernels were made"). Its working folder
held this folder's `SPEC.md` and `INTERFACE.md` as they stand, the kernel's header, the check's `HARNESS.md` and a
runner for the check; the check and its harness need the game and are not in the repository.

---

Write `anim_curves.c`, the host kernel for **one routine of a skeletal animation library: every animation curve of one bone evaluated at a frame (the frame wrapped into each curve's span, the curve's cache record moved to the segment that holds the frame, the cubic / linear / step value computed), handed back as a plan of the writes; implement `anim_bone_curves`**, from the specification in this folder. Time box: 45 minutes; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `anim_curves.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `anim_curves.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be bit-identical, including the float status bits and every check and decline SPEC.md names: the number of calls answered must equal the reference's. Where the spec computes several lanes together, you may compute them together with SSE or AVX2 vectors (SSE4.1, and AVX2 with FMA only where the spec says a result is fused); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

**Speed is a requirement, not a bonus:** at or under the numbers in `HARNESS.md` section 2 (every bench row) ns a call on `--bench`, within noise. If it stays slower, say which part and why.

Check with:

    python run_check.py anim_curves.c
    python run_check.py anim_curves.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes `check.log` in this folder.)

Use `--cases 2000 --seeds 11` for quick rounds while you work.

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, every build variant, the data at the game's high addresses), and the bench at or under the target.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined counts; the bench against the target; the kernel's line count; the time taken; anything in the spec you found ambiguous, quoted, with what you assumed.
