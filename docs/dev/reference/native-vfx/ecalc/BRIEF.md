Write `vfx_ecalc.c`, the host kernel for the particle emitter's clock and live-list bookkeeping, from the specification in this folder. Time box five hours. At the end, stop and report where you are.

**You may read only these four files in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `vfx_ecalc.h`. Do not open, list or search anything outside this folder, including repositories, notes, game files, earlier kernels or the web. Run `run_check.py` without opening it or anything it runs. Its output is your only feedback, including pass or fail, mismatch inputs and expected and actual bytes.

Write the single C file in this folder using your own structure and names. Implement the interface in `vfx_ecalc.h` exactly as INTERFACE.md describes. Follow the formulas, rounding points, NaN selection, flush-to-zero rules and decline conditions in SPEC.md. Use `-ffp-contract=off` semantics. Plain x86-64 and x86-64-v3 must both work. Use SSE or AVX2 where appropriate for the build.

**Speed is a requirement.** On x86-64-v3 meet 20.7 ns per clock pass and 56.6 ns per live-list pass, within noise. HARNESS.md gives the plain-build targets. If a pass stays slower, say which pass and why.

```text
python run_check.py vfx_ecalc.c
python run_check.py vfx_ecalc.c --bench --no-exact
```

Use the Python on your PATH. The launcher selects the environment and writes `check.log` in this folder.

**Done means** `OVERALL: PASS` at the default size, four seeds of 20,000 cases at FPCR zero and FZ, both high address placements and both builds, with benchmark results at or under the targets within noise.

**Report** in at most 300 words. Include completion status, the check's summary line, answered and declined counts by pass, both timings against target, kernel line count, time taken and any ambiguity in the specification. Quote the ambiguous passage and state what you assumed.
