# Briefs of the sessions that wrote the kernel

The complete prompts the kernel's writers received (2026-12-05), first pass first. Each was given only the kit (`SPEC.md`, `INTERFACE.md`, `HARNESS.md`, the header) and the check's output; an amendment pass was also given the kernel the pass before it had written from the earlier wording of the same kit.

---

## grok_relxf-grok-ba57f375

Write `physics_relxf.c`, the host kernel for **the relative placement of two transforms**, from the specification in this folder. The time box is three hours. At the end, stop and report where you are.

**You may read only these four files in your working folder** — `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `physics_relxf.h`. Do not open, list or search anything outside this folder. Do not consult a repository, notes, game files, an earlier kernel or the web. Do not open `run_check.py` or what it runs. Only run it. Its output provides your pass/fail feedback and, for a mismatch, the case's inputs, expected bytes and yours.

Write the candidate in this folder, in your own structure and names. Implement the entry point in `physics_relxf.h` exactly as INTERFACE.md describes. Follow SPEC.md's formulas, rounding points and operand order. The output bytes, reported status and declines must meet the specification. Where several lanes can be computed together, you may use SSE or AVX2 as supported by the target. Support x86-64-v3 and plain x86-64 with `-ffp-contract=off` semantics.

**Speed is required.** Meet 76.5 ns per call on x86-64-v3 and 81.1 ns per call on plain x86-64, within measurement noise. If a build stays slower, identify which part is responsible and why.

    python run_check.py physics_relxf.c
    python run_check.py physics_relxf.c --bench

Use the Python on your path. The launcher selects the project Python and writes `check.log` in this folder.

**Done means** `OVERALL: PASS` at the default size of four seeds of 20,000 inputs, with both float settings, both high guest placements and both builds, and both benchmark targets met.

**Report** in at most 300 words whether you finished, the check's summary and answered/declined counts, both bench numbers against their targets, the kernel's line count and the time taken. Quote any specification detail you found ambiguous and state what you assumed.

---

## grok_relxf-amend-grok-7d2de32b

Write `physics_relxf.c`, the host kernel for **the relative placement of two transforms**, from the specification in this folder. The time box is three hours. At the end, stop and report where you are.

**You may read only these four files in your working folder** — `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `physics_relxf.h`. Do not open, list or search anything outside this folder. Do not consult a repository, notes, game files, an earlier kernel or the web. Do not open `run_check.py` or what it runs. Only run it. Its output provides your pass/fail feedback and, for a mismatch, the case's inputs, expected bytes and yours.

Write the candidate in this folder, in your own structure and names. Implement the entry point in `physics_relxf.h` exactly as INTERFACE.md describes. Follow SPEC.md's formulas, rounding points and operand order. The output bytes, reported status and declines must meet the specification, including the float decline that SPEC.md requires under flush-to-zero at the smallest single normal. Where several lanes can be computed together, you may use SSE or AVX2 as supported by the target. Support x86-64-v3 and plain x86-64 with `-ffp-contract=off` semantics.

**Speed is required.** Meet 76.5 ns per call on x86-64-v3 and 81.1 ns per call on plain x86-64, within measurement noise. If a build stays slower, identify which part is responsible and why.

    python run_check.py physics_relxf.c
    python run_check.py physics_relxf.c --bench

Use the Python on your path. The launcher selects the project Python and writes `check.log` in this folder.

**Done means** `OVERALL: PASS` at the default size of four seeds of 20,000 inputs, with both float settings, both high guest placements and both builds, and both benchmark targets met.

**Report** in at most 300 words whether you finished, the check's summary and answered/declined counts, both bench numbers against their targets, the kernel's line count and the time taken. Quote any specification detail you found ambiguous and state what you assumed.

**This is an amendment pass.** The kernel source in this folder was written by another session from the previous version of this spec; it was exact on everything the old check compared. The spec now makes one class a **required decline**: under flush-to-zero, calls whose results can land just below the smallest normal and round up to it (see SPEC.md and INTERFACE.md for the class and its reason). The check generates that class and fails any answer to it. Make the kernel follow the amended spec and keep it exact and fast; a conservative test (declining a little more widely) is allowed, answering the class is not. You may restructure it as you like. You may read that file as well as the four kit files.
