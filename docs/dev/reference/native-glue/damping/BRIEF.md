Write `glue_damping.c`, the host kernel for **the cloth damping loop** (a velocity damping pass over a cloth's particles, answered for as long as its two powers repeat), from the specification in this folder. Time box: three hours; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `glue_damping.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `glue_damping.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be bit-identical, including the declines and the number of particles answered. Where the spec computes several lanes together, you may compute them together with SSE or AVX2 vectors (SSE2 on the plain x86-64 build; AVX2 and FMA only behind the compiler's own `__AVX2__` / `__FMA__`); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

**Speed is a requirement, not a bonus:** at or under 939 ns a call on x86-64-v3 and 904 ns a call on plain x86-64 on `--bench` (about 40 ns a particle), within noise. If it stays slower, say which part and why.

Check with:

    python run_check.py glue_damping.c
    python run_check.py glue_damping.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes `check.log` in this folder.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, every build variant, the data at the game's high addresses), and the bench at or under the target.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined counts; the bench against the target; the kernel's line count; the time taken; anything in the spec you found ambiguous, quoted, with what you assumed.
