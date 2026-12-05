# Briefs of the sessions that wrote the kernel

The complete prompts the kernel's writers received (2026-12-05), first pass first. Each was given only the kit (`SPEC.md`, `INTERFACE.md`, `HARNESS.md`, the header) and the check's output; an amendment pass was also given the kernel the pass before it had written from the earlier wording of the same kit.

---

## codex_epabox-sol-45dbf2ff

Write `physics_epabox.c`, the host kernel for **the EPA step that turns points into a box**, from the specification in this folder. The time box is three hours. When it ends, stop and report where you are.

**You may read only these files, all in your working folder**. Read `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `physics_epabox.h`. Do not open, list or search anything outside this folder. Do not consult repositories, notes, game files, earlier kernels or the web. Do not open `run_check.py` or what it runs. Run it for pass or fail and for mismatch diagnostics with the inputs, expected values and observed values.

Write the candidate in this folder, in your own structure and names. Implement the C interface in `physics_epabox.h` as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and rounding order, including every required decline and the zero-new-flags convention. You may compute independent components together using SSE or AVX2. Support x86-64-v3 and plain x86-64. Keep `-ffp-contract=off` semantics.

**Speed is required.** Meet 758.6 ns per call on x86-64-v3 and 776.2 ns on plain x86-64, within noise, by the fastest round of the supplied bench. If either build stays slower, say which part and why.

```text
python run_check.py physics_epabox.c
python run_check.py physics_epabox.c --bench
```

Use the Python on your path. The launcher selects the project's Python and writes `check.log` in this folder.

**Done means** `OVERALL: PASS` at the default size, four seeds of 20,000 cases each at both float modes and both high-address placements on both builds, and the bench targets met.

**Report** in at most 300 words whether you finished, the check's summary line and answered and declined counts, the two bench results against their targets, the candidate's line count and the time taken. Quote anything in the spec you found ambiguous and state what you assumed.
