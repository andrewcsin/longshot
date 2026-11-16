#include "hos.h"
#include <stdlib.h>
#include <string.h>
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

/* The SDK's memcpy, memmove, memset, memcmp, strlen and strcmp done by the host's: ENTRY_HOOK_SYMs, spliced at the entry of the
   SDK's own functions by the standalone lift (nx2/entry_hooks.py), which stay behind them. Each does what the SDK's does for
   every call it takes (tests/test_libc_hooks.py): memcpy is the SDK's memmove-safe one (overlapping copies come out as
   memmove's), memcpy, memmove and memset return the destination as they found it in x0, memcmp and strcmp the difference of
   the first unequal bytes (unsigned) as a 32-bit int, zero-extended in x0 as the SDK's leaves it. What they write is marked
   for the GPU mirror's scan as the lifted stores mark it: every 4 KB page of the range, after the data (HOS_WRITTEN).
   HOS_GUEST_LIBC=1: every call is the game's own (lifted) code, for an A/B on one build. The first call logs which it is */
static int guest_libc(void) {
    static int v = -1;
    int on = __atomic_load_n(&v, __ATOMIC_RELAXED);
    if (__builtin_expect(on < 0, 0)) {
        static int said;
        on = env_on("HOS_GUEST_LIBC");
        if (!__atomic_exchange_n(&said, 1, __ATOMIC_RELAXED))
            hos_log(on ? "libc: HOS_GUEST_LIBC=1: memcpy, memmove, memset, memcmp, strlen and strcmp are the game's own"
                       : "libc: memcpy, memmove, memset, memcmp, strlen and strcmp are the host's (HOS_GUEST_LIBC=1: the game's own)");
        __atomic_store_n(&v, on, __ATOMIC_RELAXED);
    }
    return on;
}

#if defined(RX_WEB_MT) && RX_WEB_MT
void rx_wait_writebacks_reading(const void *p, uint64_t n);   /* gpu/render/rx_nvn.h */
#define WAIT_WRITEBACKS(p, n) rx_wait_writebacks_reading(p, n)
#else
#define WAIT_WRITEBACKS(p, n) ((void)0)
#endif

ENTRY_HOOK_SYM(memcpy) {
    if (guest_libc()) return 0;
    const uint64_t n = ARG(2);
    if (!hos_guest_range(ARG(0), n) || !hos_guest_range(ARG(1), n)) return 0;   /* (longshot: past the guest window, the game's own copy) */
    if (n) {
        WAIT_WRITEBACKS(GP(ARG(1)), n);   /* (TOTK copies some rendered maps with the CPU) */
        memmove(GP(ARG(0)), GP(ARG(1)), (size_t)n);
        HOS_WRITTEN(GP(ARG(0)), (size_t)n);
    }
    return 1;
}

ENTRY_HOOK_SYM(memmove) {
    if (guest_libc()) return 0;
    const uint64_t n = ARG(2);
    if (!hos_guest_range(ARG(0), n) || !hos_guest_range(ARG(1), n)) return 0;   /* (longshot: past the guest window, the game's own copy) */
    if (n) {
        WAIT_WRITEBACKS(GP(ARG(1)), n);
        memmove(GP(ARG(0)), GP(ARG(1)), (size_t)n);
        HOS_WRITTEN(GP(ARG(0)), (size_t)n);
    }
    return 1;
}

ENTRY_HOOK_SYM(memset) {
    if (guest_libc()) return 0;
    const uint64_t n = ARG(2);
    if (!hos_guest_range(ARG(0), n)) return 0;   /* (longshot: past the guest window, the game's own copy) */
    if (n) {
        memset(GP(ARG(0)), (int)(uint8_t)ARG(1), (size_t)n);
        HOS_WRITTEN(GP(ARG(0)), (size_t)n);
    }
    return 1;
}

ENTRY_HOOK_SYM(memcmp) {
    if (guest_libc()) return 0;
    const uint8_t *a = (const uint8_t *)GP(ARG(0)), *b = (const uint8_t *)GP(ARG(1));
    const size_t n = (size_t)ARG(2);
    int r = 0;
    if (n && memcmp(a, b, n)) {
        size_t i = 0;
        while (a[i] == b[i]) i++;
        r = (int)a[i] - (int)b[i];
    }
    RET((uint32_t)r);   /* (w0: the SDK's leaves x0's upper half 0) */
    return 1;
}

ENTRY_HOOK_SYM(strlen) {
    if (guest_libc()) return 0;
    RET(strlen((const char *)GP(ARG(0))));
    return 1;
}

ENTRY_HOOK_SYM(strcmp) {
    if (guest_libc()) return 0;
    const uint8_t *a = (const uint8_t *)GP(ARG(0)), *b = (const uint8_t *)GP(ARG(1));
    int r = 0;
    if (strcmp((const char *)a, (const char *)b)) {
        size_t i = 0;
        while (a[i] && a[i] == b[i]) i++;
        r = (int)a[i] - (int)b[i];
    }
    RET((uint32_t)r);   /* (w0: the SDK's leaves x0's upper half 0) */
    return 1;
}
