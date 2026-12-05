# Vendored maths

The sources in `or/` come from Arm optimized-routines release 23.01, `math/`. Each file retains its Arm copyright and SPDX notice (MIT OR Apache-2.0 WITH LLVM-exception). The accompanying licence is `LICENSE.arm-optimized-routines`. The prefix header gives the functions and tables private names. The local `math_config.h` implements ties-away rounding inline for `roundtoint` and `converttoint`.

The sources in `musl/` come from musl 1.2.5, `src/math/`. They retain their original notices, including the Sun Microsystems notices. See `COPYRIGHT.musl`. The prefix header gives these functions private names. The local `libm.h` supplies the word operations and declarations they use. In `acosf.c` the small-input and negative-endpoint shortcuts round π/2 and π to binary32. The polynomial retains musl's split constant.

The vendored polynomial and range-reduction expressions that used clang's in-expression contraction in the November build now call explicit fused multiply-add builtins. This preserves each single rounding while the crate builds with automatic contraction disabled.

The Longshot integration carries these files from the November native maths branch. The SDK entry shims, CPU and float-mode checks, and guest memory integration are Longshot code. The notices above accompany redistribution.
