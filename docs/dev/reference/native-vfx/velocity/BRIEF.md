# Implementer brief

Write `vfx_velocity.c`, the host kernel for **a new particle's initial velocity**, from the specification in this folder. You have four hours. At the end of that time, stop and report where you are.

**Read only these four files in your working folder** — `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `vfx_velocity.h`. Do not open, list or search anything outside this folder, including repositories, notes, game files, earlier kernels or the web. Run `run_check.py` without opening it or what it runs. Its output gives you pass or fail, and for a mismatch the case's inputs, expected values and yours.

Write the one C file here, in your own structure and names. Implement the interface in `vfx_velocity.h` exactly as INTERFACE.md describes. Follow SPEC.md's formulas and their floating-point order, including payload selection, flushing, the cumulative status contract, generator advancement and untouched declines. You may calculate independent lanes together using SSE or AVX2. Guard target-specific intrinsics for the two builds, x86-64-v3 and plain x86-64. Preserve `-ffp-contract=off` semantics. Fuse only where the specification requires a fused result.

**Meet 180.0 ns per call** on the benchmark's equal-weight mean, within measurement noise. If it stays slower, identify the part and explain why.

Run both commands.

    python run_check.py vfx_velocity.c
    python run_check.py vfx_velocity.c --no-exact --bench

The runner locates the required Python and writes `check.log` here. For a short iteration use `--seeds 11 --cases 512`. The full check covers four seeds of 20,000 inputs, both high-address placements, both float-control settings and both builds. Finish with `OVERALL: PASS` at default size and a benchmark meeting the target.

Your final report is at most 300 words. Include completion status, the full check's summary line and answer/decline counts, the benchmark against target, your kernel's line count and elapsed time. Quote anything ambiguous in the specification and say what you assumed.

The flush-to-zero boundary in SPEC.md requires an untouched decline even when the eventual outputs would agree. The check counts calls in this class and fails an answer.
