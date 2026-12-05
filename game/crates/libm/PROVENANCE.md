# SDK maths sources

The unmodified sources and licences are in [Arm optimized-routines 23.01](../../../third_party/arm-optimized-routines/PROVENANCE.md) and [musl 1.2.5](../../../third_party/musl/PROVENANCE.md). We use Arm’s MIT option. The musl files retain their individual notices, including the Sun Microsystems grants. The builder ships both libraries’ notices under `data/licenses/`.

The files under `vendor/` are the local overrides and integration headers. The build takes every other translation unit from the corresponding upstream directory. These deliberate changes make the host compute the same results as the game’s maths routines. They were checked against both the Rust lift and the original routines.

- Arm `exp2f.c`, `expf.c`, `log2f.c`, `logf.c`, `powf.c`, and `sincosf.h` explicitly fuse the multiply-add expressions that Clang contracted within expressions in the November build. Each fused operation rounds once. All other expressions compile with contraction disabled.
- musl `__rem_pio2_large.c`, `__rem_pio2f.c`, `__tandf.c`, `acos.c`, `acosf.c`, `asinf.c`, `atanf.c`, and `log10f.c` use explicit fused operations for the same reason. The polynomial in `acos.c` spells its Horner steps separately.
- For tiny arguments `acosf.c` returns correctly rounded binary32 π/2, as musl’s FreeBSD source does by adding the two parts of π/2. FreeBSD likewise adds the low part for π at −1. The hook declines both endpoints, so their musl code is unmodified. [FreeBSD msun e_acosf.c](https://github.com/freebsd/freebsd-src/blob/releng/13.2/lib/msun/src/e_acosf.c)
- Arm uses its upstream AArch64 `TOINT_INTRINSICS` configuration. The local `math_config.h` implements round-half-away-from-zero inline over the documented integer range to remove runtime calls.
- `prefix_or.h` and `prefix_musl.h` give internal symbols private names. The musl prefix maps square roots, magnitude and floor to compiler builtins and selects musl’s unmodified `scalbn.c` for power-of-two scaling. The build disables math errno for these operations. The local `musl/libm.h` supplies the word operations, declarations and force-evaluation macros the retained sources need.
