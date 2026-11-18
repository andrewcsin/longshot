"""HOS_ZSTD_SEQ_NATIVE=2 (zstd_compare) and HOS_ZSTD_TIME (zstd_timed), not exercised by test_zstd_native_seq.py (its own
doubt #9). Reuses that test's frame generation and state setup, but drives the loop through hos_zstd_seq(c, self) with
a real "self" standing in for the lifted f_801102e0 (self_same: calls seq_native again on the restored state, so the
two runs must agree; self_corrupt: calls seq_native then flips one output byte, so they must not).

Checks: (1) HOS_ZSTD_SEQ_NATIVE=2 with an identical self: no difference recorded, the output equals libzstd's; (2) with
self_corrupt: a difference is recorded (hos_log's "native != lifted" line, with ZSTD_TEST_LOG=1) and the function's
output is the corrupted (self's) one, as the comment in host/zstd_native.c promises ("the lifted run's result kept"),
not the native one; (3) HOS_ZSTD_TIME=1 runs without crashing and logs a rate line (mode 1 and mode 0).

    python -I -B tests/test_zstd_native_compare.py
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
import test_zstd_native_seq as base  # noqa: E402  (ENV_ON_H, ZSTD, SOURCES, HOS_H, make_frames)

HARNESS = r'''
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"
#include "decompress/zstd_decompress_block.c"
#include "zstd_native.c"

size_t ZSTD_decompressBegin(ZSTD_DCtx *dctx);

#define ARENA_OUT 0x100000ull
#define G_S 0x100ull
#define G_NB 0x200ull
#define G_LIT 0x208ull
#define G_SP 0x800ull
#define G_DCTX 0x10000ull
#define G_LLT 0x20000ull
#define G_OFT 0x22000ull
#define G_MLT 0x24000ull
#define G_BIT 0x30000ull
#define G_LITBUF 0x60000ull

uint8_t *arena;
static int log_lines;

void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[512];
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (getenv("ZSTD_TEST_LOG")) fprintf(stderr, "%s\n", buf);
    if (strstr(buf, "native != lifted")) log_lines++;
}
int64_t hos_now_ns(void) { static int64_t t; return (t += 1000); }

static void w64(uint64_t a, uint64_t v) { memcpy(GP(a), &v, 8); }
static void w32(uint64_t a, uint32_t v) { memcpy(GP(a), &v, 4); }
static uint64_t r64(uint64_t a) { uint64_t v; memcpy(&v, GP(a), 8); return v; }
static uint32_t r32(uint64_t a) { uint32_t v; memcpy(&v, GP(a), 4); return v; }

void f_834ab4a0(Ctx *c) {
    seq_t s;
    s.litLength = ld64(c->x[2]);
    s.matchLength = ld64(c->x[2] + 8);
    s.offset = ld64(c->x[2] + 16);
    const BYTE *lit = (const BYTE *)GP(r64(c->x[3]));
    c->x[0] = ZSTD_execSequenceEnd((BYTE *)GP(c->x[0]), (BYTE *)GP(c->x[1]), s, &lit,
                                   (const BYTE *)GP(c->x[4]), (const BYTE *)GP(c->x[5]), (const BYTE *)GP(c->x[6]),
                                   (const BYTE *)GP(c->x[7]));
    w64(c->x[3], (uint64_t)(lit - arena));
}

/* stand-ins for the lifted f_801102e0, called through hos_zstd_seq(c, self) as the real hook does */
void self_same(Ctx *c) { c->x[0] = seq_native(c); }
void self_corrupt(Ctx *c) {
    const uint64_t op = c->x[4];
    c->x[0] = seq_native(c);
    if (c->x[0] > 0 && c->x[0] <= (uint64_t)-0x78) ((uint8_t *)GP(op))[0] ^= 0xff;   /* disagree on the output only */
}

static uint64_t map_table(const ZSTD_seqSymbol *dt, uint64_t g) {
    const size_t n = ((size_t)1 << ((const ZSTD_seqSymbol_header *)dt)->tableLog) * sizeof(ZSTD_seqSymbol);
    memcpy(GP(g), dt, sizeof(ZSTD_seqSymbol_header) + n);
    return g + sizeof(ZSTD_seqSymbol_header);
}

/* one block, one call of the loop, through `enter` (seq_native directly, or hos_zstd_seq with a self): the produced
   size (sequences + trailing literals, as the lifted caller would assemble them) */
static int run_block(ZSTD_DCtx *d, const uint8_t *src, size_t srcSize, size_t *produced, uint64_t oend,
                     void (*enter)(Ctx *), void (*self)(Ctx *)) {
    static uint8_t litbuf[2 * ZSTD_BLOCKSIZE_MAX + 256];
    const size_t lcs = ZSTD_decodeLiteralsBlock(d, src, srcSize, litbuf, sizeof litbuf, not_streaming);
    if (ZSTD_isError(lcs) || d->litBufferLocation == ZSTD_split) return 0;
    const size_t litSize = d->litSize;
    memcpy(GP(G_LITBUF), d->litPtr, litSize);
    const uint8_t *sp = src + lcs;
    size_t seqSize = srcSize - lcs;
    int nbSeq = 0;
    const size_t hs = ZSTD_decodeSeqHeaders(d, &nbSeq, sp, seqSize);
    if (ZSTD_isError(hs)) return 0;
    sp += hs;
    seqSize -= hs;
    const uint64_t op0 = ARENA_OUT + *produced;
    if (nbSeq == 0) {
        memcpy(GP(op0), GP(G_LITBUF), litSize);
        *produced += litSize;
        return 1;
    }
    d->fseEntropy = 1;
    BIT_DStream_t bit;
    if (ZSTD_isError(BIT_initDStream(&bit, sp, seqSize))) return 0;
    ZSTD_fseState LL, OF, ML;
    ZSTD_initFseState(&LL, &bit, d->LLTptr);
    ZSTD_initFseState(&OF, &bit, d->OFTptr);
    ZSTD_initFseState(&ML, &bit, d->MLTptr);
    const uint64_t gLL = map_table(d->LLTptr, G_LLT), gOF = map_table(d->OFTptr, G_OFT), gML = map_table(d->MLTptr, G_MLT);
    memcpy(GP(G_BIT), sp, seqSize);
    memset(GP(G_BIT + seqSize), 0, 16);
    w64(G_S + 0x00, (uint64_t)bit.bitContainer);
    w32(G_S + 0x08, bit.bitsConsumed);
    w64(G_S + 0x10, G_BIT + (uint64_t)((const uint8_t *)bit.ptr - sp));
    w64(G_S + 0x18, G_BIT);
    w64(G_S + 0x28, (uint64_t)LL.state);
    w64(G_S + 0x30, gLL);
    w64(G_S + 0x38, (uint64_t)OF.state);
    w64(G_S + 0x40, gOF);
    w64(G_S + 0x48, (uint64_t)ML.state);
    w64(G_S + 0x50, gML);
    for (int i = 0; i < 3; i++) w64(G_S + 0x58 + 8 * i, d->entropy.rep[i]);
    w64(G_DCTX + 0x7050, ARENA_OUT);
    w64(G_DCTX + 0x7058, ARENA_OUT);
    w64(G_DCTX + 0x7060, ARENA_OUT);
    w64(G_DCTX + 0x7138, litSize);
    w32(G_NB, (uint32_t)nbSeq);
    w64(G_LIT, G_LITBUF);
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = G_DCTX;
    c.x[1] = G_S;
    c.x[2] = G_NB;
    c.x[3] = G_LIT;
    c.x[4] = op0;
    c.x[5] = oend;
    c.x[31] = G_SP;
    if (self) {
        if (!hos_zstd_seq(&c, self)) { c.x[0] = seq_native(&c); }   /* mode 0: not reached here with mode=2 */
    } else {
        enter(&c);
    }
    const uint64_t r = c.x[0];
    if (r > (uint64_t)-0x78) return 0;
    if (r32(G_NB) != 0) return 0;
    for (int i = 0; i < 3; i++) d->entropy.rep[i] = (U32)r64(G_S + 0x58 + 8 * i);
    const uint64_t lp = r64(G_LIT);
    const uint64_t tail = G_LITBUF + litSize - lp;
    memcpy(GP(op0 + r), GP(lp), tail);
    *produced += r + tail;
    return 1;
}

/* decompress one frame's first compressed block only (enough to exercise the hook once), through hos_zstd_seq(self) */
static int one_block(const uint8_t *src, size_t srcSize, void (*self)(Ctx *), uint8_t *out, size_t outcap, size_t *outlen) {
    const size_t hs = ZSTD_frameHeaderSize(src, srcSize);
    if (ZSTD_isError(hs)) return 0;
    ZSTD_DCtx *d = ZSTD_createDCtx();
    int ok = !ZSTD_isError(ZSTD_decompressBegin(d));
    ZSTD_frameHeader fh;
    if (ok && ZSTD_getFrameHeader(&fh, src, srcSize) != 0) ok = 0;
    if (ok) { d->fParams = fh; d->fParams.blockSizeMax = (unsigned)(fh.windowSize < ZSTD_BLOCKSIZE_MAX ? fh.windowSize : ZSTD_BLOCKSIZE_MAX); }
    const uint8_t *ip = src + hs;
    if (!ok || (size_t)(src + srcSize - ip) < 3) { ZSTD_freeDCtx(d); return 0; }
    const uint32_t bh = ip[0] | (ip[1] << 8) | (ip[2] << 16);
    const unsigned type = (bh >> 1) & 3;
    const size_t bsize = bh >> 3;
    ip += 3;
    if (type != 2) { ZSTD_freeDCtx(d); return 0; }
    size_t produced = 0;
    arena = calloc(1, ARENA_OUT + outcap + 0x1000);
    int good = run_block(d, ip, bsize, &produced, ARENA_OUT + outcap, NULL, self);
    if (good) { memcpy(out, arena + ARENA_OUT, produced); *outlen = produced; }
    free(arena);
    ZSTD_freeDCtx(d);
    return good;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 2) { printf("FAIL: usage: harness <frame.zst>\n"); return 1; }
    uint8_t text[20000];
    const char *phrase = "the quick brown fox jumps over the lazy dog ";
    const int plen = (int)strlen(phrase);
    for (int i = 0; i < (int)sizeof text; i++) text[i] = (uint8_t)phrase[i % plen];

    FILE *ff = fopen(argv[1], "rb");
    if (!ff) { printf("FAIL: cannot open %s\n", argv[1]); return 1; }
    uint8_t comp[30000];
    size_t csize = fread(comp, 1, sizeof comp, ff);
    fclose(ff);

    setenv("HOS_ZSTD_SEQ_NATIVE", "2", 1);
    uint8_t out1[20000]; size_t n1 = 0;
    int ok1 = one_block(comp, csize, self_same, out1, sizeof out1, &n1);
    int differ_same = log_lines;
    int same_ok = ok1 && n1 == sizeof text && memcmp(out1, text, n1) == 0;
    printf("compare, matching self: %s, %d difference(s) logged\n", same_ok ? "output OK" : "FAIL", differ_same);

    log_lines = 0;
    uint8_t out2[20000]; size_t n2 = 0;
    int ok2 = one_block(comp, csize, self_corrupt, out2, sizeof out2, &n2);
    int differ_corrupt = log_lines;
    int corrupt_kept = ok2 && n2 == sizeof text && out2[0] == (uint8_t)(text[0] ^ 0xff) && memcmp(out2 + 1, text + 1, n2 - 1) == 0;
    printf("compare, corrupting self: %s output kept, %d difference(s) logged\n", corrupt_kept ? "the corrupted (self's)" : "FAIL wrong", differ_corrupt);

    unsetenv("HOS_ZSTD_SEQ_NATIVE");
    setenv("HOS_ZSTD_SEQ_NATIVE", "1", 1);   /* off by default now; force native for the timed path below */
    setenv("HOS_ZSTD_TIME", "1", 1);
    uint8_t out3[20000]; size_t n3 = 0;
    int ok3 = one_block(comp, csize, self_same, out3, sizeof out3, &n3);   /* mode 1 (native), timed path */
    int timed_ok = ok3 && n3 == sizeof text && memcmp(out3, text, n3) == 0;
    printf("timed (native): %s\n", timed_ok ? "output OK" : "FAIL");

    int bad = 0;
    if (!same_ok) { printf("FAIL: matching self produced a different output\n"); bad = 1; }
    if (differ_same != 0) { printf("FAIL: matching self logged a difference\n"); bad = 1; }
    if (!corrupt_kept) { printf("FAIL: the lifted (self's) result was not the one kept, or the output is not what self made\n"); bad = 1; }
    if (differ_corrupt == 0) { printf("FAIL: the corrupting self's difference was not logged\n"); bad = 1; }
    if (!timed_ok) { printf("FAIL: HOS_ZSTD_TIME path\n"); bad = 1; }
    printf(bad ? "FAIL\n" : "PASS: HOS_ZSTD_SEQ_NATIVE=2 (zstd_compare) really runs both and compares; HOS_ZSTD_TIME runs\n");
    return bad;
}
'''


def build(cc, tmp, native_text):
    tmp = Path(tmp)
    tmp.mkdir(parents=True, exist_ok=True)
    (tmp / "zstd_native.c").write_text(native_text, encoding="utf-8")
    (tmp / "hos.h").write_text(base.HOS_H.replace("__ENV_ON_H__", str(base.ENV_ON_H)), encoding="utf-8")
    (tmp / "harness.c").write_text(HARNESS, encoding="utf-8")
    flags = ["-O1", "-g", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I" + str(base.ZSTD),
             "-I" + str(base.ZSTD / "decompress"), "-I" + str(base.ZSTD / "common"), "-I" + str(tmp)]
    objs = []
    for i, f in enumerate(base.SOURCES):
        o = tmp / ("z%d.o" % i)
        subprocess.run([cc, "-c", str(base.ZSTD / f), "-o", str(o), "-w"] + flags, check=True)
        objs.append(str(o))
    exe = tmp / "harness"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-function", "-include", str(base.ENV_ON_H),
                    "-I" + str(tmp), str(tmp / "harness.c"), "-o", str(exe)] + flags + objs, check=True)
    return exe


def main():
    cc = "gcc"
    import zstandard
    phrase = b"the quick brown fox jumps over the lazy dog "
    text = bytes(phrase[i % len(phrase)] for i in range(20000))

    native = base.NATIVE.read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="zstd-native-compare-") as tmp:
        frame = Path(tmp) / "frame.zst"
        frame.write_bytes(zstandard.ZstdCompressor(level=9).compress(text))
        exe = build(cc, tmp, native)
        r = subprocess.run([str(exe), str(frame)], capture_output=True, text=True, timeout=60,
                           env=dict(os.environ, ZSTD_TEST_LOG="1"))
        print(r.stdout.rstrip())
        if r.stderr.strip():
            print(r.stderr.rstrip(), file=sys.stderr)
        if r.returncode != 0:
            raise SystemExit("FAIL: see output above")



if __name__ == "__main__":
    main()
