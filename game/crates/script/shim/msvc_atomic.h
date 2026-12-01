/* Included first in every file of the crate's C when MSVC's cl compiles it (build.rs: a developer's longshot-builder on
   Windows' MSVC host). third_party/quickjs-ng/longshot_quickjs.c stores the interpreter's step count (a plain int) with
   GCC's and clang's __atomic_store_n, relaxed, which cl does not have: here it is that store for an aligned int, a
   volatile one (what a relaxed store of it is on x86-64 and Arm64). Never with GCC or clang's GCC-style driver, which
   have their own; clang-cl, MSVC-like, gets it too (its own __ATOMIC_RELAXED is the same 0). */
#ifndef LONGSHOT_MSVC_ATOMIC_H
#define LONGSHOT_MSVC_ATOMIC_H
#define __ATOMIC_RELAXED 0
#define __atomic_store_n(p, v, order) ((void)(order), *(volatile int *)(p) = (v))
#endif
