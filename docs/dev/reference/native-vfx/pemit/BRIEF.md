# Implementer brief

Write `vfx_pemit.c`, implementing `vfx_pemit` for a particle emitter's per-frame buffer update and draw constants.
You have 90 minutes. Report your result when you finish or reach the time limit.

Read only `SPEC.md`, `INTERFACE.md`, `HARNESS.md`, `vfx_pemit.h` and `pemit_arm.h` in your working folder. Keep
all reads and writes inside the folder. Run `run_check.py` for feedback without opening it or the files it runs.

Follow `SPEC.md`'s formulas and operand order. The kernel returns a validated plan and leaves guest memory
untouched. A time word that feeds only the payload of one active copy is an ordinary case. The caller publishes
the word before applying the copy. Follow the required declines in the spec, including the FZ round-up interval,
and preserve host MXCSR.

Use `pemit_arm.h` directly or implement an equivalent faster path. The file is built for x86-64-v3 and plain
x86-64. SSE2 is available in both. Guard optional intrinsics with the compiler's `__SSE4_1__`, `__AVX2__` and
`__FMA__` macros as appropriate. Keep `-ffp-contract=off` semantics and round a fused operation only once.

Use the commands below. `--seeds 11 --cases 2000` gives a quick exactness run while you work. Each run writes
`check.log` in your folder.

```text
python run_check.py vfx_pemit.c
python run_check.py vfx_pemit.c --no-exact --bench
```

Done means `OVERALL: PASS` with the default four seeds of 20,000 cases, both builds, both float controls and both
high guest placements. Every required time publication must be answered, every forced FZ boundary must decline,
and `declines of plain cases` should be `{}` for each seed. Meet the x86-64-v3 full-routine target in HARNESS.md
within timing noise. If it stays slower, identify the part that costs the time.

Report in at most 300 words. Include the check summary, answer and decline counts, bench against the target,
source line count, elapsed time and any interpretation you had to make about the specification.
