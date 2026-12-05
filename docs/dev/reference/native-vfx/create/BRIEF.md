Write `vfx_create.c`, the host kernel for **the effect resource's set-up arrays** (two routines of the particle
system: the placement index, which collects an item list's distinct keys, sorts them and records the first position
of each, and the entry table, which collects and sorts the same way into an owner's table), from the specification in
this folder. Time box: two hours; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and
`vfx_create.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository,
no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only
feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `vfx_create.h` exactly
as `INTERFACE.md` describes: the two functions `vfx_create_index` and `vfx_create_entries`, in the one file. Follow
`SPEC.md`'s rules exactly: the bytes written must be identical, including the declines (a declined call writes
nothing). There is no float arithmetic in either routine. You may use SSE or AVX2 where it helps (the file is built
for x86-64-v3 and for plain x86-64, and must be exact in both; SSE2 always, AVX2 behind `__AVX2__`); keep
`-ffp-contract=off` semantics.

**Speed is a requirement, not a bonus:** at or under **458 ns** a call for the placement index and
**487 ns** for the entry table on `--bench` (x86-64-v3), within noise. If one stays slower, say which part
and why.

Check with:

    python run_check.py vfx_create.c
    python run_check.py vfx_create.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes
`check.log` in this folder. `--seeds 11 --cases 2000 --data high --fpcr 0` makes a quick round while you work.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases a routine, FPCR 0 and FZ, both builds,
the data at the game's high addresses), the line `declines of plain cases (must stay empty): {}` for both routines,
and the bench at or under the targets.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined
counts; the bench against the targets; the kernel's line count; the time taken; anything in the spec you found
ambiguous, quoted, with what you assumed.
