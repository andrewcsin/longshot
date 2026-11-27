/* tests/test_posix_guest_window.py's program: host/posix/win32_posix.c's memory calls against the guest window the
   "executable" (this program) says it has, as host/hos_main.c says it: WINDOW_LOW at 0x70000000 (Linux's base),
   WINDOW_HIGH at 16 TB, WINDOW_NONE no window at all. Nothing is mapped there: inside the window the calls must not ask
   the kernel. Exit 0 when every check holds; else the first that did not, on stdout. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LOW 0x70000000ULL
#define HIGH 0x100000000000ULL
#define SPACE (1ULL << 39)

#if defined(WINDOW_LOW) || defined(WINDOW_HIGH)
void hos_posix_guest_window(uintptr_t *lo, uintptr_t *hi) {
#ifdef WINDOW_LOW
    *lo = (uintptr_t)LOW;
#else
    *lo = (uintptr_t)HIGH;
#endif
    *hi = *lo + (uintptr_t)SPACE;
}
#endif
/* (the window's discard, host/hos_main.c's: counted, the range kept) */
static int discards;
static uintptr_t discard_at;
static size_t discard_n;
int hos_posix_guest_discard(void *p, size_t n) {
    discards++, discard_at = (uintptr_t)p, discard_n = n;
    return 0;
}

#define CHECK(cond, ...) do { if (!(cond)) { printf(__VA_ARGS__); printf("\n"); return 1; } } while (0)

/* `in` is in the window, `out` is not: what each call does with each */
static int window_at(uintptr_t in, uintptr_t out, uintptr_t base) {
    MEMORY_BASIC_INFORMATION m;
    CHECK(VirtualQuery((void *)(in + 0x1234), &m, sizeof m) == sizeof m, "VirtualQuery of the window answers nothing");
    CHECK(m.State == MEM_COMMIT && (uintptr_t)m.AllocationBase == base && (uintptr_t)m.BaseAddress == in + 0x1000,
          "%#lx in the window: state %#lx, allocation base %#lx (the window is at %#lx)", (unsigned long)(in + 0x1234),
          (unsigned long)m.State, (unsigned long)(uintptr_t)m.AllocationBase, (unsigned long)base);
    CHECK((uintptr_t)m.BaseAddress + m.RegionSize == base + SPACE, "the window's region does not end at its end");
    CHECK(VirtualQuery((void *)out, &m, sizeof m) == sizeof m && m.State == MEM_FREE,
          "%#lx outside the window: state %#lx, not free", (unsigned long)out, (unsigned long)m.State);
    CHECK(VirtualAlloc((void *)in, 0x2000, MEM_COMMIT, PAGE_READWRITE) == (void *)in, "a commit in the window refused");
    CHECK(VirtualAlloc((void *)out, 0x2000, MEM_COMMIT, PAGE_READWRITE) == NULL,
          "a commit of unmapped memory outside the window taken as the window's");
    discards = 0;
    VirtualFree((void *)(in + 0x10000), 0x3000, MEM_DECOMMIT);
    CHECK(discards == 1 && discard_at == in + 0x10000 && discard_n == 0x3000,
          "a decommit in the window: %d discards of the window (at %#lx, %#lx bytes)", discards,
          (unsigned long)discard_at, (unsigned long)discard_n);
    VirtualAlloc((void *)(in + 0x20000), 0x4000, MEM_RESET, PAGE_READWRITE);
    CHECK(discards == 2 && discard_at == in + 0x20000, "a MEM_RESET in the window is not the window's discard");
    VirtualFree((void *)out, 0x3000, MEM_DECOMMIT);
    CHECK(discards == 2, "a decommit outside the window went through the window's discard");
    /* (a range that runs past the window's end is not the window's) */
    VirtualFree((void *)(base + SPACE - 0x1000), 0x2000, MEM_DECOMMIT);
    CHECK(discards == 2, "a decommit across the window's end went through the window's discard");
    return 0;
}

int main(int argc, char **argv) {
    const char *c = argc > 1 ? argv[1] : "";
    if (!strcmp(c, "low")) return window_at(LOW + 0x40000000ULL, HIGH + 0x40000000ULL, LOW);
    if (!strcmp(c, "high")) return window_at(HIGH + 0x40000000ULL, LOW + 0x40000000ULL, HIGH);
    if (!strcmp(c, "none")) {
        MEMORY_BASIC_INFORMATION m;
        for (int k = 0; k < 2; k++) {
            const uintptr_t a = (k ? HIGH : LOW) + 0x40000000ULL;
            CHECK(VirtualQuery((void *)a, &m, sizeof m) == sizeof m && m.State == MEM_FREE,
                  "no window, yet %#lx reads as committed", (unsigned long)a);
            discards = 0;
            VirtualFree((void *)a, 0x1000, MEM_DECOMMIT);
            CHECK(discards == 0, "no window, yet a decommit at %#lx went through the window's discard", (unsigned long)a);
        }
        return 0;
    }
    printf("case low, high or none\n");
    return 2;
}
