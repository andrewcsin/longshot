# SDK maths

The Rust builder resolves the six wired SDK maths exports in `host/sdk_maths.c` by name. Its entry hook passes the guest context and the resolved entry to this crate. Returning zero runs the lifted routine. Each wired export returns its scalar answer in the FP return register.

`HOS_NATIVE_LIBM` defaults to on. Use `0` to leave the shared enable byte clear and run the lifted functions without a host call or `check` to compare each eligible native answer with the lifted result. The comparison runs on the original context, suppresses nested native maths on that guest context, and keeps the lifted result. The native candidate uses local outputs, so check mode never has to restore guest buffers. Check mode or `HOS_NATIVE_LIBM_LOG=1` enables per-export periodic and shutdown counters for answers, decline reasons, comparisons and mismatches. The first mismatch per export logs the input, FPCR and both results.

The builder emits each selected entry hook when it lifts the SDK. The switch is read later at startup. The SDK hook has no runtime uninstall operation, so the six wired entries still load the enable byte and branch with `HOS_NATIVE_LIBM=0`. The original fifteen-export measurement put the median off-minus-plain cost at 1.01 ns per call. The nine unwired entries have no enable-byte check in any mode.

The dispatcher checks x86-64-v3 support before calling the vendored code. It accepts FPCR zero or FZ alone and preserves MXCSR. The Rust lift leaves cumulative FPSR flags unchanged, so the hook preserves the incoming FPSR for every call. It declines NaNs, FZ subnormal inputs, and FZ results smaller in magnitude than twice the smallest normal (including zero and the entire bottom normal binade). This covers the tiny-before-rounding boundary where the Arm and lift can disagree. The symbol hook also declines the cheap shortcuts for powers with exponent ±1, logs of 1, inverse cosine at ±1 and atan2 with zero numerator.

Code mods can patch main. The SDK and its internal callees are outside that patchable range. When a mod redirects a call in main, that call bypasses the original SDK export and its native hook.

## Entry selection

Median nanoseconds per call on ordinary finite inputs, measured on one pinned Ryzen 9 5900X thread with FPCR.FZ against main at `7bc53f841323`. Each export ran 15 rounds of 1,048,576 calls per variant. All fifteen implementations remain buildable for a later quiet-PC comparison.

| SDK export | Entry decision (native ns against pinned main ns) |
|---|---|
| `powf` | wired (24.65 against 42.69) |
| `expf` | wired (19.41 against 27.82) |
| `exp2f` | slower (19.57 against 16.68), left unwired |
| `sinf` | slower (34.61 against 28.45), left unwired |
| `cosf` | slower (34.39 against 28.43), left unwired |
| `sincosf` | left unwired: a later reader of the frame the routine leaves (residue probe). 43.67 against 44.60, within timing noise. |
| `acos` | wired (37.49 against 49.61) |
| `acosf` | slower (35.74 against 28.05), left unwired |
| `atan2f` | wired (40.25 against 50.29) |
| `logf` | slower (33.86 against 29.98), left unwired |
| `log2f` | wired (36.88 against 57.61) |
| `log10f` | wired (38.60 against 49.67) |
| `atanf` | slower (34.06 against 33.16), left unwired |
| `tanf` | left unwired: a later reader of the frame the routine leaves (residue probe). 32.23 against 34.60. |
| `asinf` | slower (33.77 against 30.42), left unwired |

After `sincosf` and `tanf` returned, callers read stack bytes that the native implementations do not write. The probe also found later readers for `sinf` and `asinf`, both already unwired. It found no later reader for `powf` in the tested cases. `acos`, `atan2f` and `expf` remain wired while leads seen in walk mode or after a stubbed call are checked by hand.

The sources and licences are listed in [the provenance file](PROVENANCE.md). Run the game-free hook tests with `python -I scripts/dev.py cargo -- test -p longshot-libm`.
