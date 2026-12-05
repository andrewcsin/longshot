# Arm power helper

The gravity power calculation in `kernels/gravity_library_power.c` derives from Arm optimized-routines v23.01. Its upstream inputs are `math/powf.c`, `math/powf_log2_data.c`, `math/exp2f_data.c`, `math/math_errf.c`, and `math/math_config.h`. The repository keeps the unmodified sources, their archive checksum and the license in [third_party/arm-optimized-routines](../../../third_party/arm-optimized-routines/PROVENANCE.md). The adapted unit retains Arm's copyright and MIT notice.

The gravity kit combines those sources into one C translation unit, gives the function, tables and error helpers private names, disables errno and glibc aliases, and supplies explicit fused binary64 operations where the algorithm needs one rounding. Other operations compile with contraction disabled. The system math header is included before the private `powf` rename so glibc can declare its SIMD symbols. The kit supplies this library helper separately from the independently implemented particle kernel.

A small visitor exposes each required library table and the overflow threshold for comparison with the player's current guest data. It reads the expected values from Arm's library objects. The host callback checks the complete ranges before offering an ordinary power calculation.

