# Brief for the session that writes the crowd kernels

The complete prompt for the implementer, from `run\briefs\implementer.md`. The brief given on 2026-11-21 for the first
kernels is `BRIEF-2026-11-21.md` (history only: it predates the current procedure and the amended interface).

---

Write `crowd_kernels.c`, the host kernels for **three Havok AI collision avoidance routines** (the capsule obstacle's
time to impact, one neighbour's time to collision and penalty, and the loop that chooses the best candidate velocity),
from the specification in this folder. Time box: one hour; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and
`crowd_kernels.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no
repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it.
Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `crowd_kernels.h`
exactly as `INTERFACE.md` describes: the three functions `crowd_capsule`, `crowd_agent` and `crowd_choose`, in the one
file. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be bit-identical,
including the declines. Where the spec computes several lanes together, you may compute them together with SSE or AVX2
vectors (the file is built for x86-64-v3 and for plain x86-64, and must be exact in both; SSE2 always, AVX2 behind
`__AVX2__`); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

**Speed is a requirement, not a bonus:** at or under **231 ns** a call for the capsule routine, **404 ns**
for the neighbour routine and **899 ns** for the choice (the whole routine with the loop on your kernel) on
`--bench`, within noise. If one stays slower, say which part and why.

Check with:

    python run_check.py crowd_kernels.c
    python run_check.py crowd_kernels.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes
`check.log` in this folder. `--seeds 11 --cases 2000` makes a quick round while you work.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases a routine, FPCR 0 and FZ, both builds,
the data at the game's high addresses), the line `declines of plain cases ... with the gate open: {}` for every
routine and seed, and the bench at or under the targets.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined
counts; the bench against the targets; the kernel's line count; the time taken; anything in the spec you found
ambiguous, quoted, with what you assumed.
