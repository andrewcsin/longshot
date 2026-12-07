# SDK maths

The Rust builder resolves the one wired SDK maths export, `expf`, in `host/sdk_maths.c` by name. Its entry hook passes the guest context and the resolved entry to this crate. Returning zero runs the lifted routine. The wired export returns its scalar answer in the FP return register.

`HOS_NATIVE_LIBM` defaults to on. Use `0` to leave the shared enable byte clear and run the lifted functions without a host call or `check` to compare each eligible native answer with the lifted result. The comparison runs on the original context, suppresses nested native maths on that guest context, and keeps the lifted result. The native candidate uses local outputs, so check mode never has to restore guest buffers. Check mode or `HOS_NATIVE_LIBM_LOG=1` enables per-export periodic and shutdown counters for answers, decline reasons, comparisons and mismatches. The first mismatch per export logs the input, FPCR and both results when it happens. Each thread adds its counts to the totals every 256 calls, and the final line adds only the shutting-down thread's, so it leaves out each other thread's last calls (fewer than 256). Check mode takes one process-wide lock twice per compared call to note the guest contexts being compared, which changes thread timing a little in that mode.

The builder emits each selected entry hook when it lifts the SDK. The switch is read later at startup. The SDK hook has no runtime uninstall operation, so the wired entry still loads the enable byte and branches with `HOS_NATIVE_LIBM=0`. The original fifteen-export measurement put the median off-minus-plain cost at 1.01 ns per call. The fourteen unwired entries have no enable-byte check in any mode.

The dispatcher checks x86-64-v3 support before calling the vendored code. It accepts FPCR zero or FZ alone and preserves MXCSR. The Rust lift leaves cumulative FPSR flags unchanged, so the hook preserves the incoming FPSR for every call. It declines NaNs, FZ subnormal inputs, and FZ results smaller in magnitude than twice the smallest normal (including zero and the entire bottom normal binade). This covers the tiny-before-rounding boundary where the Arm and lift can disagree. The symbol hook also declines the cheap shortcuts for powers with exponent ±1, logs of 1 and inverse cosine at ±1.

**Patched code.** A hook answers only for the game's own code (`native-hook`'s README, "Patched code runs translated"). The wired routine and its internal callees are in the SDK module (`sdk`), and no patch the build takes writes it: a mod's ExeFS patch file applies only when its build id is main's and every write falls inside main (`game_files::patches`), and a mod's replacement `sdk` is never loaded (`game_files::modules`). So the SDK's code is always the game's own, `exefs_ranges.txt` (offsets in main) never covers it, and the hook has no patch check. The entry hook sits on the SDK's own exports (`edits::entry_hooks::MODULE`): a mod module's function of the same name keeps its own code. When a mod redirects a call in main, that call bypasses the original SDK export and any native hook on it.

## Entry selection

Median nanoseconds per call on ordinary finite inputs, measured on one pinned Ryzen 9 5900X thread with FPCR.FZ against main at `7bc53f841323`. Each export ran 15 rounds of 1,048,576 calls per variant. All fifteen implementations remain buildable for a later quiet-PC comparison. The `powf`, `acos`, `log2f`, `log10f` and `tanf` rows give the later production-hook timing (ns per answered call, medians of three interleaved trials, every arm at the game thread's MXCSR): `main` @ `fe0f4577d` (#2235) made main's lifted float code faster, and the five, wired on the measurement above, are slower than it now.

| SDK export | Entry decision (native ns against pinned main ns) |
|---|---|
| `powf` | slower (47.71 against 17.26 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left unwired |
| `expf` | wired (19.41 against 27.82) |
| `exp2f` | slower (19.57 against 16.68), left unwired |
| `sinf` | slower (34.61 against 28.45), left unwired |
| `cosf` | slower (34.39 against 28.43), left unwired |
| `sincosf` | left unwired pending a hand check of one random-walk lead (43.67 against 44.60, within timing noise). |
| `acos` | slower (44.82 against 11.57 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left unwired |
| `acosf` | slower (35.74 against 28.05), left unwired |
| `atan2f` | left unwired (40.25 against 50.29). A later routine returns four stale stack bytes on a random-walk path. |
| `logf` | slower (33.86 against 29.98), left unwired |
| `log2f` | slower (20.28 against 16.98 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left unwired |
| `log10f` | slower (22.74 against 12.36 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left unwired |
| `atanf` | slower (34.06 against 33.16), left unwired |
| `tanf` | slower (14.39 against 5.35 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left unwired |
| `asinf` | slower (33.77 against 30.42), left unwired |

In game, at a 60 fps cap with the process's CPU time split by A/B side (A/A noise about ±1 %), the six hooks then wired (`powf`, `expf`, `acos`, `log2f`, `log10f`, `tanf`, against main before #2235) cut the process's CPU time by 0.53 % (3+3 separate runs). The in-game check run (2026-12-06: every native switch at `check`, child Market and child Kakariko, a few minutes each) found 0 mismatches. No Intel CPU has been measured yet. Every answered call writes MXCSR twice, and that cost differs between microarchitectures.

Correcting the caller's frame placement cleared the earlier data-path reads for `tanf`, `sincosf`, `sinf` and `asinf`. The corrected probe found no reader for `tanf`, `acos`, `expf` or `powf`. For `atan2f`, a hand check confirmed that a later routine returns four unwritten bytes in the upper half of a register. Whether a caller uses those bytes in play remains unknown. For `sincosf`, a random walk reached a stack-string read after stubbed calls. Only one of two test patterns changed a later write, so that lead remains open. Two random-walk leads also remain open for `sinf`. The timings keep both `sinf` and `asinf` unwired.

The probe surveyed 150 cases for each export where it found residue. For `tanf`, 38 of those cases left stack bytes. `exp2f`, `logf`, `log2f` and `log10f` left no stack bytes in 100 to 120 cases each. The follow-up compared 100 cases with unknown memory zeroed and 300 random-walk runs, sampling at most 40 caller sites. Each continuation stopped within three returns above the routine's caller or one million instructions, whichever came first. A rare reader outside the sampled paths or beyond that horizon could go undetected.

**Reads.** The wired `expf` hook reads no guest memory: it takes its argument from S0 and FPCR, and writes only the result register. So it cannot commit memory or fault where the routine would not, and it meets the read rule every native hook keeps (`native-hook`'s README: guest memory only on pages the routine reads on that call, or in the game image). The unwired `sincosf` writes its two four-byte results through its pointer arguments, where the routine writes them, and check mode reads them back there.

The scalar hooks write the result alone: S0 or D0, with the rest of V0 zeroed. Whatever else the routine leaves, in its scratch registers or in the stack below SP, keeps its earlier value under a hook. Those stack bytes lie on the stack page the routine touches; the hook neither reads nor writes them, so they are the one place its writes differ from the routine's. For `tanf` (now unwired) the probe found such stack bytes in 38 of 150 surveyed calls. The wiring rests on the probe: it found no reader of those bytes within its sampled paths and horizon. Check mode compares the result alone, so its count of mismatches says nothing about them.

The sources and licences are listed in [the provenance file](PROVENANCE.md). Run the game-free hook tests with `python -I scripts/dev.py cargo -- test -p longshot-libm`.
