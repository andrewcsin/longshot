# Brief for the session that amended the world matrices kernel

The complete prompt of the run that amended the world matrices kernel (2026-12-05, a separate session): its working
folder held this folder's `SPEC.md` and `INTERFACE.md` as they stand (the kit amended with the flush boundary class),
the header, the check's `HARNESS.md`, a runner for the check, and the kernel the first run had written from the earlier
kit (`BRIEF.md`, `SPEC-as-given.md`, `INTERFACE-as-given.md`). See [README.md](../README.md), "How the kernels were
made".

---

Write `anim_world.c`, the host kernel for **the bones' world matrices from their parents** (a skeletal animation
library's pass that turns each bone's local record into its world matrix from its parent's, with the parent's scale
compensated where asked and the bone's own scale applied), from the specification in this folder. Time box: one hour;
at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and
`anim_world.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository,
no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only
feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `anim_world.h` exactly
as `INTERFACE.md` describes: the one function `anim_world`. Follow `SPEC.md`'s formulas and its order of float
operations exactly: the results must be bit-identical, including the declines. Where the spec computes several lanes
together, you may compute them together with SSE or AVX2 vectors (the file is built for x86-64-v3 and for plain
x86-64, and must be exact in both; SSE2 always, SSE4.1 / AVX2 / FMA behind `__SSE4_1__` / `__AVX2__` / `__FMA__`); keep
`-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused: SPEC.md 2.1's fused
steps are, and nothing else is).

**Speed is a requirement, not a bonus:** at or under **705 ns** a call on `--bench` (2,000 game-like calls of 20 to 40
bones, about 27 bones a call), within noise. If it stays slower, say which part and why.

Check with:

    python run_check.py anim_world.c
    python run_check.py anim_world.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes
`check.log` in this folder. `--seeds 11 --cases 2000` makes a quick round while you work.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, both builds, the data
at the game's high addresses), the line `declines of plain cases ... with the gate open: {}` for every seed, no call
of the flush boundary class answered (its line lists declines only), and the bench at or under the target.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined
counts; the bench against the target; the kernel's line count; the time taken; anything in the spec you found
ambiguous, quoted, with what you assumed.

**This is an amendment pass.** `anim_world.c` in this folder is a kernel another session wrote from the previous version of this spec; it was exact then. The spec now adds one decline (`ANIM_WORLD_NARROW`, see SPEC.md and INTERFACE.md): under flush-to-zero, calls whose results can land in the boundary class it describes must decline. Make the kernel follow the amended spec and keep it exact and fast; you may restructure it as you like. You may read that file as well as the four kit files.
