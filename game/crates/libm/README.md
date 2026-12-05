# SDK maths

The Rust builder resolves the fifteen SDK maths exports in `host/sdk_maths.c` by name. Its entry hook passes the guest context and the resolved entry to this crate. Returning zero runs the lifted routine. A scalar answer writes the FP return register. `sincosf` checks both four-byte guest ranges before writing or marking either and declines overlap between them or with any loaded image module.

`HOS_NATIVE_LIBM` defaults to on. Use `0` to leave the shared enable byte clear and run the lifted functions without a host call or `check` to compare each eligible native answer with the lifted result. The comparison runs on the original context, suppresses nested native maths on that guest context, and keeps the lifted result. The native candidate uses local outputs, so check mode never has to restore guest buffers. Check mode or `HOS_NATIVE_LIBM_LOG=1` enables per-export periodic and shutdown counters for answers, decline reasons, comparisons and mismatches. The first mismatch per export logs the input, FPCR and both results.

The dispatcher checks x86-64-v3 support before calling the vendored code. It accepts FPCR zero or FZ alone and preserves MXCSR. The Rust lift leaves cumulative FPSR flags unchanged, so the hook preserves the incoming FPSR for every call. It declines NaNs, FZ subnormal inputs, and FZ results smaller in magnitude than twice the smallest normal (including zero and the entire bottom normal binade). This covers the tiny-before-rounding boundary where the Arm and lift can disagree. The symbol hook also declines the cheap shortcuts for powers with exponent ±1, logs of 1, inverse cosine at ±1 and atan2 with zero numerator.

Code mods can patch main. The SDK and its internal callees are outside that patchable range. When a mod redirects a call in main, that call bypasses the original SDK export and its native hook.

The sources and licences are listed in [the provenance file](PROVENANCE.md). Run the game-free hook tests with `python -I scripts/dev.py cargo -- test -p longshot-libm`.
