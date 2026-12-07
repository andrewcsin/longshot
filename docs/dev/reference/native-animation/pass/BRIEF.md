Write `anim_pass.c`, the host kernel for **a model's whole skeletal animation pass**, from the specification in this folder. Time box: four hours; at the end of it, stop and report where you are.

**You may read only these files, all in your working folder:** `SPEC.md`, `INTERFACE.md`, `HARNESS.md`, `anim_pass.h`, `anim_curves.h`, `anim_rotations.h` and `anim_bones.h`. Do not open, list or search anything outside this folder: no other folder on this PC, no repository, no notes, no game files, no earlier kernel, no web. Do not open `run_check.py` or what it runs; only run it. Your only feedback is its output: pass or fail, and for a mismatch the case's inputs, the expected bytes and yours.

Write the file in this folder, in your own structure and names, defining the entry in `anim_pass.h` exactly as `INTERFACE.md` describes. The checker links the functions declared by the other three headers. Follow `SPEC.md`'s formulas and its order of float operations exactly: the results must be bit-identical, including the float status bits and the declines. Exact also means the bytes written and the pages read: the run list you return holds exactly the bytes the pass writes on that call, and your views stay on pages the pass reads or writes (`INTERFACE.md`, "Reads" and "Writes"). Where the spec computes several lanes together, you may compute them together with SSE or AVX2 vectors (x86-64-v3 for the release target, plain x86-64 for the other build); keep `-ffp-contract=off` semantics (no fused multiply-add unless the spec says the result is fused).

**The interface is built for bulk access:** a pass should cross to the caller a few dozen times (views), not once per field. Read through your own bookkeeping over the spans you hold, keep your writes in private storage, see your own writes there, and hand the supplied operations your own resolver. You may also compute the curve, blend, row and matrix steps yourself from the appendices instead of calling the supplied operations; the check compares results, not calls. The check prints your views a call and runs listed; `--bench` prints them per family.

**Speed is the point of this kernel, not a bonus.** On `--bench`, 13,289.49 ns a call on freshly sampled models and 3,998.34 ns on already sampled ones are the most it may cost; a kernel at those figures only breaks even once it is wired. Aim for 12,000 ns and 3,300 ns or better, and take every nanosecond you can find below that: once the check passes, spend the rest of your time box on speed, and re-run the full check after every change. Run `--bench` when nothing else of yours is running, and run it twice before you believe a figure. If it stays slower than the first pair, say which part and why; in any case say where your kernel's time goes.

Check with:

    python run_check.py anim_pass.c
    python run_check.py anim_pass.c --bench

(`python` here is whatever Python is on your PATH; `run_check.py` finds the right one itself. Each run writes `check.log` in this folder.)

**Done means:** `OVERALL: PASS` at the default size (four seeds of 20,000 cases, FPCR 0 and FZ, every build variant, the data at the game's high addresses), and the bench at or under the targets.

**Report** (your last message, at most 300 words): done or not; the check's summary line and the answered/declined counts; the bench against the targets (both families) and your views a pass; the kernel's line count; the time taken; anything in the spec you found ambiguous, quoted, with what you assumed.
