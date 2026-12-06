# Model-box speed pass

Write `bounds_kernels.c`, the host kernel for **a model's bounding box from its meshes' boxes (a speed pass)**, from the specification in this folder. Time box: ninety minutes; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md`, `bounds_kernels.h` and the starting kernel `bounds_kernels.c`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

**This is a speed pass.** `bounds_kernels.c` in this folder is a kernel another session wrote from this same spec: it passes the check exactly, but measured against the game's lifted routine it is about ten times slower. Make it faster than the lifted routine, and meet the targets, while it stays exact. You may restructure it as you like; keep it a file of your own structure and names, implementing the interface in `bounds_kernels.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be bit-identical, including the float status bits and the declines. Where the spec computes several lanes together, you may compute them together with SSE or AVX2 vectors (SSE4.1 and AVX2 with FMA only where the spec says a result is fused (the file is built for x86-64-v3 and plain x86-64 and must be exact in both)); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

**Speed is a requirement, not a bonus:** on `--bench`, under the lifted routine's ns a call on every row, and at or under the reference column of `HARNESS.md` section 2, row by row, within noise. If it stays slower, say which part and why.

Check with:

    python run_check.py bounds_kernels.c
    python run_check.py bounds_kernels.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes `check.log` in this folder.)

Use `--cases 2000 --seeds 11` for quick rounds while you work.

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, every build variant, the data at the game's high addresses), and the bench at or under the target.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined counts; the bench against the target; the kernel's line count; the time taken; anything in the spec you found ambiguous, quoted, with what you assumed.
