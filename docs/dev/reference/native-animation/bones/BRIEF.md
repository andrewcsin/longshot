# Brief for the session that wrote the bone-matrices kernel

The complete prompt the implementing run received (its kernel is `game/crates/animation/kernels/anim_bones.c`). Its
working folder held this folder's `SPEC.md` and `INTERFACE.md` as they then were, the kernel's header, the check's
`HARNESS.md` and a runner for the check; the check and its harness need the game and are not in the repository
([README.md](../README.md), "How the kernels were made").

---

Write `anim_bones.c`, the host kernel for **bone records to matrices** (a skeletal animation library's routine that
turns a pose's blended bone records, each holding two blended rotation rows or a quaternion, into local bone records
with a 3x4 rotation matrix), from the specification in this folder. Time box: one hour; at the end of it, stop and
report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and
`anim_bones.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository,
no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only
feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `anim_bones.h` exactly
as `INTERFACE.md` describes: the one function `anim_bone_matrices`, both of the routine's ways (the two-row way is the
one the game takes in play). Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must
be bit-identical, including the fused steps and the declines. Where the spec computes several lanes together, you may
compute them together with SSE or AVX2 vectors (the file is built for x86-64-v3 and for plain x86-64, and must be exact
in both; SSE2 always, AVX2 and FMA behind `__AVX2__` and `__FMA__`); keep `-ffp-contract=off` semantics (no fused
multiply-add unless the spec says the result is fused).

**Speed is a requirement, not a bonus:** at or under **2,090 ns** a call for 130 two-row records (`two_row_130`), and
at or under the other rows of HARNESS.md section 2, on `--bench`, within noise. If one stays slower, say which part and
why.

Check with:

    python run_check.py anim_bones.c
    python run_check.py anim_bones.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes
`check.log` in this folder. `--seeds 11 --cases 2000` makes a quick round while you work.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, both builds, the data
at the game's high addresses), the line `declines of plain cases (kind/reason): {}` for every seed, and the bench at or
under the targets.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined
counts; the bench against the targets; the kernel's line count; the time taken; anything in the spec you found
ambiguous, quoted, with what you assumed.
