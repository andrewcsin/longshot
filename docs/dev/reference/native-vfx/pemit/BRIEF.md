Write `vfx_pemit.c`, the host kernel for **a particle emitter's per-frame buffer update and draw constants (the
published word, the three buffer copies and the per-slot marks, and the 0x1d0-byte block of draw constants built from
three animated angles and the emitter set's matrix); implement `vfx_pemit`**, from the specification in this folder.
Time box: 90 minutes; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md`, `vfx_pemit.h`
and `pemit_arm.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no
repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run
it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and
yours.

Write the file in this folder, in your own structure and names, implementing the interface in `vfx_pemit.h` exactly
as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must
be bit-identical, including the NaNs, the flush-to-zero results and the declines: a call you cannot answer exactly is
declined with nothing to store. `pemit_arm.h` gives every Arm operation the spec uses, exactly, for every input; use
it as it is or as the definition a faster path must agree with. Where the spec computes several lanes together, you
may compute them together with SSE or AVX2 vectors (the file is built for x86-64-v3 and for plain x86-64, and must be
exact in both: SSE2 always, SSE4.1, AVX2 and FMA3 behind `__SSE4_1__`, `__AVX2__`, `__FMA__`); keep
`-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused, and then exactly one
rounding).

**Speed is a requirement, not a bonus:** at or under **292 ns** a call (the whole routine, x86-64-v3) on `--bench`,
within noise. If it stays slower, say which part and why.

Check with:

    python run_check.py vfx_pemit.c
    python run_check.py vfx_pemit.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes
`check.log` in this folder. `--seeds 11 --cases 2000` makes a quick round while you work.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, both builds, the data
at the game's high addresses), the line `declines of plain cases ... with the gate open: {}` for every seed, and the
bench at or under the target.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined
counts; the bench against the target; the kernel's line count; the time taken; anything in the spec you found
ambiguous, quoted, with what you assumed.

The flush-to-zero boundary in SPEC.md requires an untouched decline even when the eventual outputs would agree. The check counts calls in this class and fails an answer.

**This is an amendment pass.** The kernel source in this folder was written by another session from the previous version of this spec; it was exact on everything the old check compared. The spec now makes one class a **required decline**: under flush-to-zero, calls whose results can land just below the smallest normal and round up to it (see SPEC.md and INTERFACE.md for the class and its reason). The check generates that class and fails any answer to it. Make the kernel follow the amended spec and keep it exact and fast; a conservative test (declining a little more widely) is allowed, answering the class is not. You may restructure it as you like. You may read that file as well as the four kit files.
