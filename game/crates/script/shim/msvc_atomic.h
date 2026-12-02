/* Included first in every file of the crate's C when MSVC's cl compiles it (build.rs: a developer's longshot-builder on
   Windows' MSVC host). third_party/quickjs-ng/longshot_quickjs.c stores the interpreter's step count (a plain int) with
   GCC's and clang's __atomic_store_n, relaxed, which cl does not have: here it is Windows' own atomic store,
   _InterlockedExchange (an atomic write of the long the int is, on Windows' 32-bit long), not a plain volatile one. The
   interpreter's own decrement stays upstream's plain int on every compiler (quickjs.c is unmodified): a store that
   lands inside it is lost, which the watchdog allows for by storing again at each tick (longshot_quickjs.c). Never with
   GCC or clang's GCC-style driver, which have their own; clang-cl, MSVC-like, gets it too. */
#ifndef LONGSHOT_MSVC_ATOMIC_H
#define LONGSHOT_MSVC_ATOMIC_H
#include <intrin.h>
#define __ATOMIC_RELAXED 0
#define __atomic_store_n(p, v, order) ((void)(order), (void)_InterlockedExchange((volatile long *)(p), (long)(v)))
#endif
