# Briefs of the sessions that wrote the kernel

The complete prompts the kernel's writers received (2026-12-05), first pass first. Each was given only the kit (`SPEC.md`, `INTERFACE.md`, `HARNESS.md`, the header) and the check's output; an amendment pass was also given the kernel the pass before it had written from the earlier wording of the same kit.

---

## codex_worldbox-sol-2204fdd8

Write `physics_worldbox.c`, the host kernel for **a body's world box**, from the specification in this folder. Time box: one hour. At the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `physics_worldbox.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs. Only run it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `physics_worldbox.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly. The results must be bit-identical, including the float status bits and the declines. Where the spec computes several lanes together, you may compute them together with SSE or AVX2 vectors. Both x86-64-v3 and plain x86-64 are required. Use SSE2 on either and guard AVX2 with `__AVX2__`. Keep `-ffp-contract=off` semantics.

**Speed is a requirement.** Meet 139.0 ns a call on x86-64-v3 and 140.2 ns a call on plain x86-64 on `--bench`, within noise. If it stays slower, say which part and why.

Check with:

    python run_check.py physics_worldbox.c
    python run_check.py physics_worldbox.c --bench

`python` here is whatever Python is on your PATH. `run_check.py` finds the right one itself. Each run writes `check.log` in this folder.

**Done means** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, every build variant, the data at both high addresses), and the bench at or under the targets within noise.

**Report** in at most 300 words: done or not, the check's summary line and answered/declined counts, each bench against its target, the kernel's line count, time taken, and anything in the spec you found ambiguous, quoted, with what you assumed.
