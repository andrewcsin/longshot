# Brief for the session that wrote the rotation kernels

The complete prompt the implementing run received (its kernel is `game/crates/animation/kernels/anim_rotations.c`). Its
working folder held this folder's `SPEC.md` and `INTERFACE.md` as they then were, the kernel's header, the check's
`HARNESS.md` and a runner for the check; the check and its harness need the game and are not in the repository
([README.md](../README.md), "How the kernels were made").

---

Write `anim_rotations.c`, the host kernel for **three routines of a skeletal animation library: the additive blend of a bone's animation result into its blended record (the rotation as three angles, or as a quaternion), and a bone's rotation as the three rows of its local matrix**, from the specification in this folder. Time box: 45 minutes; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `anim_rotations.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `anim_rotations.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be bit-identical, including the float status bits and the declines: a call the acceptance rule (SPEC.md 1.2) does not allow is declined with nothing written, and the number of calls answered must equal the reference's. Where the spec computes several lanes together, you may compute them together with SSE or AVX2 vectors (SSE4.1, and AVX2 with FMA only where the spec says a result is fused); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

**Speed is a requirement, not a bonus:** at or under the numbers in `HARNESS.md` section 2 (every bench row) ns a call on `--bench`, within noise. If it stays slower, say which part and why.

Check with:

    python run_check.py anim_rotations.c
    python run_check.py anim_rotations.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes `check.log` in this folder.)

Use `--cases 2000 --seeds 11` for quick rounds while you work.

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, every build variant, the data at the game's high addresses), and the bench at or under the target.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined counts; the bench against the target; the kernel's line count; the time taken; anything in the spec you found ambiguous, quoted, with what you assumed.
