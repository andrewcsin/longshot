# Vendored maths

These are the sources the offline compare compiles (`longshot-dev/libm-rewrite-tools/prove.py`).
`host/oot_libm.c` calls the renamed symbols. Nothing here is hooked unless that compare is clean.

## Arm Optimized Routines 23.01 (`or/`)

From the `v23.01` tag of https://github.com/ARM-software/optimized-routines, `math/`.

Single-precision `sinf`, `cosf`, `sincosf`, `powf`, `expf`, `exp2f`, `logf`, `log2f`, their tables and
`math_errf.c`. Copyright Arm Limited, MIT OR Apache-2.0 WITH LLVM-exception. The license text is
`LICENSE.arm-optimized-routines`. Each file keeps its SPDX header.

Built with `-O2 -march=x86-64-v3 -ffp-contract=on -fno-builtin -DHAVE_FAST_ROUND=1 -DHAVE_FAST_LROUND=1
-DUSE_GLIBC_ABI=0`. `prefix_or.h` renames the public symbols.

`math_config.h`: `roundtoint` and `converttoint` (used by `expf` and `powf`) are an inline exact round, ties away
from zero (trunc, then one step away from zero when the dropped fraction is at least a half), in place of calls to
the C runtime's `round` and `lround`. `round` is exactly specified, so the values are the same; with `-fno-builtin`
those were calls into the CRT, about 13 ns each on mingw. Marked `(longshot)` in the file.

## musl 1.2.5 (`musl/`)

From the `v1.2.5` tag of https://git.musl-libc.org/cgit/musl, `src/math/`.

`fmodf`, `log10f`, `acos`, `acosf`, `atan2f`, `atanf`. MIT, with the Sun Microsystems notice kept in the
files that carry it. `COPYRIGHT.musl` is musl's copyright file. `libm.h` is a short shim of the word macros
from musl's `src/internal/libm.h`, not a copy of that header. `sqrt`, `sqrtf` and `fabsf` are the CRT's.

`acosf.c` is musl's file with two shortcut returns changed: `|x| < 2^-26` returns `0x3fc90fdb` and `x = -1`
returns `0x40490fdb`. `pio2_hi` is still `0x3fc90fda`, so the polynomial paths are musl's.

Built with the Arm flags plus `-std=c99 -fno-strict-aliasing -frounding-math -fexcess-precision=standard`.
`prefix_musl.h` renames the public symbols. `atanf` is only there because `atan2f` calls it.
