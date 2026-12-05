# Briefs of the sessions that wrote the kernel

The complete prompts the kernel's writers received (2026-12-05), first pass first. Each was given only the kit (`SPEC.md`, `INTERFACE.md`, `HARNESS.md`, the header) and the check's output; an amendment pass was also given the kernel the pass before it had written from the earlier wording of the same kit.

---

## codex_vbox-fresh-sol-189c3e94

Write `physics_vbox.c`, the host kernel for **a convex vertex set's box**, from the specification in this folder. The time box is four hours. When it ends, stop and report where you are.

**You may read only** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `physics_vbox.h` among the files supplied in your working folder. Do not open, list or search anything outside this folder. Do not consult repositories, notes, game files, earlier kernels or the web. Do not open `run_check.py` or what it runs. Only run it. Its output gives your feedback, including the inputs, expected bytes and actual bytes for mismatches.

Write the candidate in this folder, in your own structure and names. Implement the C interface in `physics_vbox.h` exactly as `INTERFACE.md` describes. Follow the formulas and rounding order in `SPEC.md`. Every result bit, flag report and decline must satisfy the specification. You may compute independent components together using SSE or AVX2 where the target supports them. Support x86-64-v3 and plain x86-64. Keep `-ffp-contract=off` semantics.

Implement the mandatory whole-call decline for the final narrowing boundary in SPEC.md, and the mandatory float decline for a product at the smallest single normal under flush-to-zero. Report its distinct reason and leave guest memory untouched so the translation supplies the box. The checker exercises matching geometries at both float settings.

**Speed is required.** Meet 281.9 ns per call on x86-64-v3 and 274.9 ns per call on plain x86-64, within noise, on the supplied bench. If the candidate stays slower, identify the part responsible and explain why.

    python run_check.py physics_vbox.c
    python run_check.py physics_vbox.c --bench

Use the Python on your path. The launcher selects the project's Python and writes `check.log` in this folder.

**Done means** `OVERALL: PASS` at the default size, four seeds of 20,000 cases each at both float modes and both high-address placements on every build, and both timing targets met.

**Report** in at most 300 words whether you finished, the check's summary line and answered/declined counts, the two bench results against their targets, the candidate's line count and the time taken. Quote anything in the spec you found ambiguous and state what you assumed.
