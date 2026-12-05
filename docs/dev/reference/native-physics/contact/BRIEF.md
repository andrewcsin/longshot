# Briefs of the sessions that wrote the kernel

The complete prompts the kernel's writers received (2026-12-05), first pass first. Each was given only the kit (`SPEC.md`, `INTERFACE.md`, `HARNESS.md`, the header) and the check's output; an amendment pass was also given the kernel the pass before it had written from the earlier wording of the same kit.

---

## codex_contact-astra-b4e194c8

Write `physics_contact.c`, the host kernel for **the contact set-up of the physics solver** (from one contact manifold
and two bodies: the solver record's header, its normal rows, its friction rows and extra records, and the pair's
cache rows), from the specification in this folder. Time box: three hours; at the end of it, stop and report where
you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and
`physics_contact.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no
repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run
it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `physics_contact.h`
exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the
results must be bit-identical, including the declines. Where the spec computes several lanes together, you may compute
them together with SSE or AVX2 vectors (the file is built for x86-64-v3 and for plain x86-64, and must be exact in
both; SSE2 always, AVX2 behind `__AVX2__`); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec
says the result is fused).

**Speed is a requirement, not a bonus:** at or under **450 ns** a call on `--bench` (x86-64-v3; 600 for plain
x86-64), within noise. The reference's figure, 1,360 ns, is not enough: the code the game runs today may take less than
that, and a kernel that is not faster is not used. HARNESS.md section 2 says why a kernel written for speed comes in well
under it. If it stays slower, say which part and why.

Check with:

    python run_check.py physics_contact.c
    python run_check.py physics_contact.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes
`check.log` in this folder. `--seeds 11 --cases 2000 --builds v3` makes a quick round while you work.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, both builds, the
data at the game's high addresses), the line `declines of plain cases (no modifiers) with the gate open: {}` for every
seed and build (or each remaining decline explained), and the bench at or under the target.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined
counts; the bench against the target; the kernel's line count; the time taken; anything in the spec you found
ambiguous, quoted, with what you assumed.
