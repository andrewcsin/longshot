# Briefs of the sessions that wrote the kernel

The complete prompts the kernel's writers received (2026-12-05), first pass first. Each was given only the kit (`SPEC.md`, `INTERFACE.md`, `HARNESS.md`, the header) and the check's output; an amendment pass was also given the kernel the pass before it had written from the earlier wording of the same kit.

---

## grok_support-grok-06a5f1a7

Write `physics_support.c`, the host kernel for **the support point of a small convex shape**, from the specification in this folder. The time box is three hours. At the end, stop and report where you are.

**You may read only the four supplied files** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `physics_support.h` in your working folder. Do not open, list or search anything outside this folder. Do not consult repositories, notes, game files, earlier kernels or the web. Do not open `run_check.py` or what it runs. Only run it. Use its output for pass/fail feedback, timing and the inputs, expected bytes and actual bytes of mismatches.

Write the candidate in this folder, in your own structure and names. Implement the C entry point in `physics_support.h` as `INTERFACE.md` describes. Follow the selection rules and order of floating-point operations in `SPEC.md`. Result bits, status reporting and declines must satisfy the specification. You may evaluate independent positions with SSE or AVX2 where the target supports them. Support x86-64-v3 and plain x86-64 with `-ffp-contract=off` semantics.

**Speed is required.** Meet 58.1 ns per call on x86-64-v3 and 52.0 ns per call on plain x86-64, within measurement noise. If the candidate stays slower, identify the part responsible and explain why.

    python run_check.py physics_support.c
    python run_check.py physics_support.c --bench

Use the Python on your path. The launcher selects the project Python and writes `check.log` in this folder.

**Done means** `OVERALL: PASS` at the default size, four seeds of 20,000 inputs at both float settings, both high-address placements and both build variants, with both benchmark targets met.

**Report** in at most 300 words whether you finished, the check's summary line and answered/declined counts, each benchmark against its target, the candidate's line count and the time taken. Quote any specification detail you found ambiguous and state what you assumed.

---

## grok_support-amend-grok-a1d04731

Write `physics_support.c`, the host kernel for **the support point of a small convex shape**, from the specification in this folder. The time box is three hours. At the end, stop and report where you are.

**You may read only the four supplied files** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `physics_support.h` in your working folder. Do not open, list or search anything outside this folder. Do not consult repositories, notes, game files, earlier kernels or the web. Do not open `run_check.py` or what it runs. Only run it. Use its output for pass/fail feedback, timing and the inputs, expected bytes and actual bytes of mismatches.

Write the candidate in this folder, in your own structure and names. Implement the C entry point in `physics_support.h` as `INTERFACE.md` describes. Follow the selection rules and order of floating-point operations in `SPEC.md`. Result bits, status reporting and declines must satisfy the specification, including the float decline that SPEC.md requires under flush-to-zero for a projection product at the smallest single normal. You may evaluate independent positions with SSE or AVX2 where the target supports them. Support x86-64-v3 and plain x86-64 with `-ffp-contract=off` semantics.

**Speed is required.** Meet 58.1 ns per call on x86-64-v3 and 52.0 ns per call on plain x86-64, within measurement noise. If the candidate stays slower, identify the part responsible and explain why.

    python run_check.py physics_support.c
    python run_check.py physics_support.c --bench

Use the Python on your path. The launcher selects the project Python and writes `check.log` in this folder.

**Done means** `OVERALL: PASS` at the default size, four seeds of 20,000 inputs at both float settings, both high-address placements and both build variants, with both benchmark targets met.

**Report** in at most 300 words whether you finished, the check's summary line and answered/declined counts, each benchmark against its target, the candidate's line count and the time taken. Quote any specification detail you found ambiguous and state what you assumed.

**This is an amendment pass.** The kernel source in this folder was written by another session from the previous version of this spec; it was exact on everything the old check compared. The spec now makes one class a **required decline**: under flush-to-zero, calls whose results can land just below the smallest normal and round up to it (see SPEC.md and INTERFACE.md for the class and its reason). The check generates that class and fails any answer to it. Make the kernel follow the amended spec and keep it exact and fast; a conservative test (declining a little more widely) is allowed, answering the class is not. You may restructure it as you like. You may read that file as well as the four kit files.
