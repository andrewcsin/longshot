Write `visibility_kernels.c`, the host kernel for **one routine of a game's render calculation, the box-against-view test (can a model's box be seen through the view's culling volume, a box and up to six planes); implement `vis_box_80029240` and `vis_box_80029240_scalar`**, from the specification in this folder. Time box: 45 minutes; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `visibility_kernels.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `visibility_kernels.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be bit-identical, including the float status bits and the declines: a call you cannot answer exactly is declined. Where the spec computes several lanes together, you may compute them together with SSE or AVX2 vectors (SSE4.1); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

The usual call tests six planes with ordinary values: make that path short (the four lanes of a plane, or several planes at once).

**Speed is a requirement, not a bonus:** at or under 32.8 (the bench's `=> mean` over its 14 rows, kernel alone; HARNESS.md), with no row much slower than the reference's row ns a call on `--bench`, within noise. If it stays slower, say which part and why.

Check with:

    python run_check.py visibility_kernels.c
    python run_check.py visibility_kernels.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes `check.log` in this folder.)

Use `--cases 2000 --seeds 11` for quick rounds while you work.

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, every build variant, the data at the game's high addresses), the line `declines of plain view tests ...: 0 with a plane count 1 to 6` for every build, and the bench at or under the target.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined counts; the bench against the target; the kernel's line count; the time taken; anything in the spec you found ambiguous, quoted, with what you assumed.
