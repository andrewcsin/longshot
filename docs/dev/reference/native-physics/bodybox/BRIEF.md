# Briefs of the sessions that wrote the kernel

The complete prompts the kernel's writers received (2026-12-05), first pass first. Each was given only the kit (`SPEC.md`, `INTERFACE.md`, `HARNESS.md`, the header) and the check's output; an amendment pass was also given the kernel the pass before it had written from the earlier wording of the same kit.

---

## codex_bodybox-sol-8e4c07c8

Write `physics_bodybox.c`, the host kernel for **the body box update in the physics solver's last substep**, from the specification in this folder. Time box: four hours; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `physics_bodybox.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `physics_bodybox.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be bit-identical, including the float status report and the declines. Where the spec computes several components together, you may compute them together with SSE or AVX2 vectors (the file is built for x86-64-v3 and for plain x86-64 and must be exact in both: SSE2 always, AVX2 behind `__AVX2__`); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

**Speed is a requirement, not a bonus:** at or under **330 ns** a call on x86-64-v3 and **350 ns** a call on plain x86-64 on `--bench`, within noise (a direct kernel of the spec's shape reaches that; the reference's 612 ns is not enough). If it stays slower, say which part and why.

Check with:

    python run_check.py physics_bodybox.c
    python run_check.py physics_bodybox.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes `check.log` in this folder. `--seeds 11 --cases 2000` makes a quick round while you work.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, both builds, the data at the game's high addresses), and the bench at or under both targets.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined counts; the bench against the targets; the kernel's line count; the time taken; anything in the spec you found ambiguous, quoted, with what you assumed.

---

## grok_bodybox-amend-grok-99c0a0c5

Write `physics_bodybox.c`, the host kernel for **the body box update in the physics solver's last substep**, from the specification in this folder. Time box: four hours; at the end of it, stop and report where you are. If this folder already holds a `physics_bodybox.c` from an earlier round, start from it: the specification has since gained the saturation flag (SPEC.md 6.3, INTERFACE.md "Float status"), and the check now compares it.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md` and `physics_bodybox.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, implementing the interface in `physics_bodybox.h` exactly as `INTERFACE.md` describes. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be bit-identical, including the float status report (the saturation flag of SPEC.md 6.3, reported as `INTERFACE.md` "Float status" says) and the declines. Where the spec computes several components together, you may compute them together with SSE or AVX2 vectors (the file is built for x86-64-v3 and for plain x86-64 and must be exact in both: SSE2 always, AVX2 behind `__AVX2__`); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

**Speed is a requirement, not a bonus:** at or under **330 ns** a call on x86-64-v3 and **350 ns** a call on plain x86-64 on `--bench`, within noise (a direct kernel of the spec's shape reaches that). If it stays slower, say which part and why.

Check with:

    python run_check.py physics_bodybox.c
    python run_check.py physics_bodybox.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes `check.log` in this folder. `--seeds 11 --cases 2000` makes a quick round while you work.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, both builds, the data at the game's high addresses), and the bench at or under both targets.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined counts; the bench against the targets; the kernel's line count; the time taken; anything in the spec you found ambiguous, quoted, with what you assumed.

**This is an amendment pass.** `physics_bodybox.c` in this folder is a kernel another session wrote from the previous version of this spec; it was exact on everything the old check compared. The spec now requires the kernel to report the saturation status (`PHYSICS_BODYBOX_QC`; see SPEC.md and INTERFACE.md) where the routine saturates, and the check now compares it. Make the kernel follow the amended spec and keep it exact and fast; you may restructure it as you like. You may read that file as well as the four kit files.
