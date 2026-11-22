"""The unsafe tier's raw memory access (host/modapi/memory.c, longshot/memory) over pages with nothing behind them, without
a game.

A range can lie in a part of the game's memory (the heap as far as it has grown, an address region) and still have no
memory behind some of its pages now: on Windows the heap is reserved and committed as the game touches it, and pages the
game gives back (FreeMemoryPages, UnmapPhysicalMemory) are decommitted. The copy (host/hos_mem.c hos_mem_copy_out and
hos_mem_copy_in) says so: 0 for a page it could not read or write. memory.read must then refuse with a MemoryError
(reason "unmapped"), not hand the mod a buffer that was never filled; a queued memory.write whose pages have gone by the
frame's apply is dropped and logged, not logged as made.

memory.c's reads and writes (from its limits to the RomFS) are cut out of the source and compiled with stand-ins: a heap
part of four 4 KB pages, the third with nothing behind it.

    python -I -B tests/test_mod_memory_backing.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between  # noqa: E402

HARNESS = r"""
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (host/hos_mem_part.h's kinds) */
/* PARTS */

/* (host/modapi/longshot_api.h and modrt_internal.h: what the cut names) */
typedef enum { LSAPI_OK, LSAPI_E_ARGUMENT, LSAPI_E_MEMORY, LSAPI_E_LIMIT, LSAPI_E_UNKNOWN_NAME } lsapi_status;
typedef struct lsapi_bytes { const uint8_t *ptr; size_t len; } lsapi_bytes;
typedef enum { LSAPI_MEMORY_KIND_CODE, LSAPI_MEMORY_KIND_READ_ONLY, LSAPI_MEMORY_KIND_DATA, LSAPI_MEMORY_KIND_HEAP,
               LSAPI_MEMORY_KIND_REGION } lsapi_memory_kind;
typedef struct { int64_t start, size; lsapi_memory_kind kind; bool writable; } lsapi_memory_region;
typedef struct { const lsapi_memory_region *ptr; size_t len; } lsapi_memory_region_list;
#define LSAPI_INT_MAX 9007199254740991LL
typedef struct { const char *id; int stopped, writes; } ModRt;
typedef struct { ModRt *mod; } lsapi_ctx;
enum { MODRT_LOG_ERROR, MODRT_LOG_WARN, MODRT_LOG_INFO, MODRT_LOG_DEBUG };

static char reason[32], message[256], logged[256];
static int log_level = -1;
static void modrt_error_fields(lsapi_ctx *ctx, const char *first, const char *second) {
    (void)ctx, (void)first;
    snprintf(reason, sizeof reason, "%s", second);
}
static void modrt_message(lsapi_ctx *ctx, const char *fmt, ...) {
    (void)ctx;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
}
static void hos_log_at(int level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(logged, sizeof logged, fmt, ap);
    va_end(ap);
    log_level = level;
}

/* the heap: four pages, the third with nothing behind it (reserved, or decommitted since) */
#define HEAP_AT 0x1000000000ull
static uint8_t heap[0x4000];
static const int backed[4] = {1, 1, 0, 1};
int hos_mem_part(uint64_t addr, uint64_t n) {
    return n && addr >= HEAP_AT && addr + n <= HEAP_AT + sizeof heap ? HOS_MEM_PART_HEAP : HOS_MEM_PART_NONE;
}
int hos_mem_parts(uint64_t *start, uint64_t *size, int *kind, int cap) {
    if (cap > 0) start[0] = HEAP_AT, size[0] = sizeof heap, kind[0] = HOS_MEM_PART_HEAP;
    return 1;
}
static int all_backed(uint64_t a, uint64_t n) {
    for (uint64_t p = (a - HEAP_AT) >> 12; p <= (a - HEAP_AT + n - 1) >> 12; p++)
        if (!backed[p]) return 0;
    return 1;
}
/* (the copy as host/hos_mem.c makes it: 1 copied, 0 a page of the range has nothing behind it, nothing copied) */
int hos_mem_copy_out(uint64_t a, void *dst, uint64_t n) {
    if (!all_backed(a, n)) return 0;
    memcpy(dst, heap + (a - HEAP_AT), (size_t)n);
    return 1;
}
int hos_mem_copy_in(uint64_t a, const void *src, uint64_t n) {
    if (!all_backed(a, n)) return 0;
    memcpy(heap + (a - HEAP_AT), src, (size_t)n);
    return 1;
}

/* CUT */

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); failures++; } } while (0)

int main(void) {
    ModRt mod = {"t/raw", 0, 0};
    lsapi_ctx ctx = {&mod};
    lsapi_bytes out = {0, 0};
    for (size_t i = 0; i < sizeof heap; i++) heap[i] = (uint8_t)(i * 7);

    /* a backed page: its bytes */
    CHECK(lsapi_impl_memory_read(&ctx, (int64_t)(HEAP_AT + 0x1010), 16, &out) == LSAPI_OK && out.len == 16 &&
          !memcmp(out.ptr, heap + 0x1010, 16));
    /* the third page, or a range into it: a MemoryError, not a buffer nothing filled */
    memset(read_buf, 0xee, 64);
    reason[0] = 0;
    CHECK(lsapi_impl_memory_read(&ctx, (int64_t)(HEAP_AT + 0x2100), 64, &out) == LSAPI_E_MEMORY && !strcmp(reason, "unmapped"));
    reason[0] = 0;
    CHECK(lsapi_impl_memory_read(&ctx, (int64_t)(HEAP_AT + 0x1ff0), 32, &out) == LSAPI_E_MEMORY && !strcmp(reason, "unmapped"));

    /* writes: the backed one made, the other dropped and logged at the apply */
    const uint8_t bytes[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(lsapi_impl_memory_write(&ctx, (int64_t)(HEAP_AT + 0x3000), (lsapi_bytes){bytes, 8}) == LSAPI_OK);
    modrt_memory_apply();
    CHECK(!memcmp(heap + 0x3000, bytes, 8) && mod.writes == 1 && log_level == MODRT_LOG_INFO);
    CHECK(lsapi_impl_memory_write(&ctx, (int64_t)(HEAP_AT + 0x2008), (lsapi_bytes){bytes, 8}) == LSAPI_OK);
    log_level = -1;
    modrt_memory_apply();
    CHECK(mod.writes == 1 && log_level == MODRT_LOG_WARN && strstr(logged, "dropped"));
    if (failures) fprintf(stderr, "(the last line logged: %s)\n", logged);
    return failures ? 1 : 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    memory = (ROOT / "host" / "modapi" / "memory.c").read_text(encoding="utf-8")
    parts = (ROOT / "host" / "hos_mem_part.h").read_text(encoding="utf-8")
    cut = between(memory, "#define MODMEM_READ_MAX", "/* ---- the RomFS ---- */")
    kinds = between(parts, "enum {", "/* The part [addr, addr + n)")
    src_text = HARNESS.replace("/* PARTS */", kinds).replace("/* CUT */", cut)
    with tempfile.TemporaryDirectory(prefix="mod-memory-") as tmp:
        tmp = Path(tmp)
        src, exe = tmp / "memory_backing.c", tmp / ("memory_backing.exe" if os.name == "nt" else "memory_backing")
        src.write_text(src_text, encoding="utf-8")
        build = subprocess.run([a.cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror",
                                str(src), "-o", str(exe)])
        if build.returncode:
            raise SystemExit("FAIL: the cut of host/modapi/memory.c did not compile: see above")
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout + r.stderr, end="")
        if r.returncode:
            raise SystemExit("FAIL: memory.read or memory.write over a page with nothing behind it (above)")
    print("PASS: a read of a page with nothing behind it is a MemoryError, and a write there is dropped, not made")


if __name__ == "__main__":
    main()
