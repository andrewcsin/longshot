Write `vfx_gravity.c`, the host kernel for **the particles' gravity and air-resistance step**, from the specification in this folder. Time box: one hour. At the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `vfx_gravity.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs. Only run it. Your feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `vfx_gravity.h` exactly as `INTERFACE.md` describes. Follow the formulas and float operation order in `SPEC.md`, including the declines, the bits of the four output words, and the float status contract. Where the spec computes several lanes together, you may use SSE or AVX2 vectors. The checker builds for x86-64-v3 and plain x86-64. Guard target-specific intrinsics with the compiler's feature macros. Keep `-ffp-contract=off` semantics. Use a fused operation only where the spec requires one.

**Speed is a requirement.** Reach **146.6 ns per call** or less on the benchmark's equal-weight mean, within measurement noise. If it stays slower, identify the part and explain why.

Check with:

    python run_check.py vfx_gravity.c
    python run_check.py vfx_gravity.c --bench

Use the Python on your PATH. The runner locates the kit Python and writes `check.log` in this folder. For a quick iteration add `--seeds 11 --cases 1000`.

**Done means** `OVERALL: PASS` at the default size of four seeds of 20,000 scenes, both float modes, both builds, both high-address placements, and the benchmark at or under the target within noise.

**Report** in at most 300 words: done or not, the check summary and answered/declined counts, the benchmark against its target, kernel line count, elapsed time, and any ambiguous spec wording quoted with what you assumed.


The flush-to-zero boundary in SPEC.md requires an untouched decline even when the eventual outputs would agree. The check counts calls in this class and fails an answer.

**This is an amendment pass.** The kernel source in this folder was written by another session from the previous version of this spec; it was exact on everything the old check compared. The spec now makes one class a **required decline**: under flush-to-zero, calls whose results can land just below the smallest normal and round up to it (see SPEC.md and INTERFACE.md for the class and its reason). The check generates that class and fails any answer to it. Make the kernel follow the amended spec and keep it exact and fast; a conservative test (declining a little more widely) is allowed, answering the class is not. You may restructure it as you like. You may read that file as well as the four kit files.
