Write `reverb_kernel.c`, the host kernel for **the two-, four- and six-channel reverb buffer processor**, from the specification in this folder. Time box: 45 minutes; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `reverb_kernel.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `reverb_kernel.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be bit-identical, including the float status bits and the declines. Where the spec computes several lanes together, you may compute them together with SSE or AVX2 vectors (x86-64-v3 with AVX2 and FMA, plus a plain x86-64 build); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

**Speed is a requirement, not a bonus:** at or under 12,000 ns a call on the six-channel, 240-sample row of `--bench` under FZ (the game runs every call with flush-to-zero on), and at or under 10,318 ns under FPCR 0, within noise. Where SPEC.md's flush-to-zero rules agree with the host's own flush-to-zero and denormals-are-zero modes, you may use those modes; the spec says where they do not. HARNESS.md gives the other row targets and the required coverage. If it stays slower, say which part and why.

Check with:

    python run_check.py reverb_kernel.c
    python run_check.py reverb_kernel.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes `check.log` in this folder.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, every build variant, the data at the game's high addresses), and the bench at or under the target.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined counts; the bench against the target; the kernel's line count; the time taken; anything in the spec you found ambiguous, quoted, with what you assumed.
