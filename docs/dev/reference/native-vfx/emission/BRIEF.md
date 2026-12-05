Write `vfx_emission.c`, the host kernel for the four arithmetic passes of the emitter's emission step, from the specification in this folder. Your time box is three hours. At the end, stop and report where you are.

You may read only `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `vfx_emission.h`, all in your working folder. Do not open, list or search anything outside this folder, including repositories, notes, game files, earlier kernels or the web. Do not open `run_check.py` or what it runs. Only run it. Its output is your feedback, including the case inputs and expected and actual bytes for mismatches.

Write the single C11 source file in this folder, in your own structure and names. Implement the public header exactly as INTERFACE.md describes. Follow SPEC.md's formulas and order of floating-point operations. Results, status handling and declines must be bit-identical. You may compute lanes with SSE or with AVX2 on x86-64-v3. The plain x86-64 build must work too. Use contraction-off semantics and fuse only operations marked fused.

Meet each pass's ns/call target within measurement noise. In count, packet, reschedule, advance order, the x86-64-v3 targets are 294.3, 493.8, 52.9 and 26.2. The plain x86-64 targets are 302.7, 497.7, 62.1 and 26.6. If a pass stays slower, identify the pass and explain why.

```
python run_check.py vfx_emission.c
python run_check.py vfx_emission.c --bench
```

Use the Python on your PATH. The launcher finds the kit environment and writes `check.log` in this folder.

Done means `OVERALL: PASS` at the default size (four seeds of 20,000 cases for each pass, both placements, FPCR zero and FZ, both builds), and benchmarks at or under target.

Report in at most 300 words. Include completion status, the checker summary and answered/declined counts, the bench results against target, the kernel's line count and elapsed time. Quote anything ambiguous in the specification and say what you assumed.

Implement EMISSION_FZ_ROUNDUP for the count, packet and reschedule operations as specified. The required decline precedes publication even when a subsequent rounding or selection absorbs the difference.

**This is an amendment pass.** The kernel source in this folder was written by another session from the previous version of this spec; it was exact on everything the old check compared. The spec now makes one class a **required decline**: under flush-to-zero, calls whose results can land just below the smallest normal and round up to it (see SPEC.md and INTERFACE.md for the class and its reason). The check generates that class and fails any answer to it. Make the kernel follow the amended spec and keep it exact and fast; a conservative test (declining a little more widely) is allowed, answering the class is not. You may restructure it as you like. You may read that file as well as the four kit files.
