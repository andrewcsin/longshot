/* (longshot, AArch64) The cloth kernels' x86 intrinsics on NEON: the build puts kernels/neon before the compiler's own
   headers on AArch64 alone (game/crates/cloth/build.rs), so the kernels compile unchanged. */
#pragma once
#if defined(__aarch64__)
#include "../cloth_sse_neon.hpp"
#else
#include_next <emmintrin.h>
#endif
