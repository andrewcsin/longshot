"""The game's zstd sequence loop, natively (host/zstd_native.c, from ProjectReLink bec02c50), checked against libzstd.

The loop is f_801102e0's body: it decodes the sequences of a block and executes them, from the state the lifted code sets up
(the bit stream, the three FSE states, the repeat offsets, the literals) and in the context's fields it reads. Nothing of the
game is needed for this: the harness builds that state as the block decoder of libzstd 1.5.7 (third_party/zstd, included in
the harness, so its own state setup is used) leaves it, copies it into a guest window laid out as the native loop reads it,
runs seq_native on it, and then does what the lifted caller does after the loop (the repeat offsets back, the last literals
copied). Frames made here with python-zstandard (no game data): text, random bytes, zeros, mixed content, levels 1, 3 and 19,
a checksum, an empty frame, and one 1000-byte frame. The frame's output must equal libzstd's own decode, and the native loop
must have run on the blocks with sequences (and the executed sequences gone through the stand-in for ZSTD_execSequenceEnd,
the lifted function the loop calls near the end of a block).

A mutant of the loop (the match's start moved by one byte) must fail. HOS_ZSTD_SEQ_NATIVE is read as the kill switch says (the
mode 0 / 1 / 2 by its values), and nx2/oot_patches.py patch_zstd_seq puts the call once at the head of f_801102e0.

Byte-for-byte equality with the game's lifted f_801102e0 needs the game: not checked here. The two-run compare
(HOS_ZSTD_SEQ_NATIVE=2) and the timing (HOS_ZSTD_TIME) are not exercised here.

    python -I -B tests/test_zstd_native_seq.py [--cc gcc]
"""
import argparse
import os
import random
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ZSTD = ROOT / "third_party/zstd/lib"
# (zstd_decompress_block.c is not built on its own: the harness includes it, for libzstd's own block decoder)
SOURCES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c", "common/xxhash.c",
           "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c", "decompress/zstd_decompress.c"]
ENV_ON_H = ROOT / "gpu/vk/compat/longshot_env.h"
NATIVE = ROOT / "host/zstd_native.c"
# the mutant: the match's start one byte further on (the loop's `x17 = x4 + x20;`, every match)
MUTANT = ("    x17 = x4 + x20;\n", "    x17 = x4 + x20 + 1;\n")

HOS_H = r'''
#pragma once
#include "__ENV_ON_H__"
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef struct { uint64_t x[32]; } Ctx;
#define A64_NOESC
extern uint8_t *arena;   /* the guest window: guest address a is arena + a */
#define GP(a) ((void *)(arena + (uint64_t)(a)))
#define HOS_WRITTEN(p, n) ((void)0)
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
'''

HARNESS = r'''
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"
#include "decompress/zstd_decompress_block.c"   /* libzstd's own block decoder: its state setup and its literals */
#include "zstd_native.c"                        /* the code under test (host/zstd_native.c, copied here) */

size_t ZSTD_decompressBegin(ZSTD_DCtx *dctx);

/* the guest layout: the state the loop reads and writes, its context's fields, the tables, the bit stream, the literals,
   the output (ARENA_OUT on); the guest stack at G_SP */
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
static long n_loops, n_seqs, n_seq_end, n_blocks;

void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (getenv("ZSTD_TEST_LOG")) {
        vfprintf(stderr, fmt, ap);
        fputc('\n', stderr);
    }
    va_end(ap);
}
int64_t hos_now_ns(void) { return 0; }

static void w64(uint64_t a, uint64_t v);
static uint64_t r64(uint64_t a);

/* the stand-in for f_834ab4a0 (the lifted ZSTD_execSequenceEnd): its arguments in x0..x7 as the native loop passes them, the
   sequence as three guest words at x2, the literals' pointer at x3 (a cell), libzstd's own ZSTD_execSequenceEnd does it */
void f_834ab4a0(Ctx *c) {
    seq_t s;
    s.litLength = ld64(c->x[2]);
    s.matchLength = ld64(c->x[2] + 8);
    s.offset = ld64(c->x[2] + 16);
    /* the literals' pointer: a guest address in the cell x3, a host pointer for libzstd, and back into the cell */
    const BYTE *lit = (const BYTE *)GP(r64(c->x[3]));
    c->x[0] = ZSTD_execSequenceEnd((BYTE *)GP(c->x[0]), (BYTE *)GP(c->x[1]), s, &lit,
                                   (const BYTE *)GP(c->x[4]), (const BYTE *)GP(c->x[5]), (const BYTE *)GP(c->x[6]),
                                   (const BYTE *)GP(c->x[7]));
    w64(c->x[3], (uint64_t)(lit - arena));
    n_seq_end++;
}

static void w64(uint64_t a, uint64_t v) { memcpy(GP(a), &v, 8); }
static void w32(uint64_t a, uint32_t v) { memcpy(GP(a), &v, 4); }
static uint64_t r64(uint64_t a) { uint64_t v; memcpy(&v, GP(a), 8); return v; }
static uint32_t r32(uint64_t a) { uint32_t v; memcpy(&v, GP(a), 4); return v; }

/* a table as libzstd made it (its header, tableLog, then the entries; the state's table pointer is the first entry): copied to
   the guest at g; the guest address of its first entry */
static uint64_t map_table(const ZSTD_seqSymbol *dt, uint64_t g) {
    const size_t n = ((size_t)1 << ((const ZSTD_seqSymbol_header *)dt)->tableLog) * sizeof(ZSTD_seqSymbol);
    memcpy(GP(g), dt, sizeof(ZSTD_seqSymbol_header) + n);
    return g + sizeof(ZSTD_seqSymbol_header);
}

static void fail_at(int line) {
    if (getenv("ZSTD_TEST_LOG")) fprintf(stderr, "harness: failed at line %d\n", line);
}
#define FAIL() (fail_at(__LINE__), 0)

/* one pass of the native loop over a block's sequences, from the state libzstd leaves (its repeat offsets written back into
   d): the block's output from op0 (the sequences, then the last literals) is its size in *size */
static int run_pass(ZSTD_DCtx *d, const uint8_t *sp, size_t seqSize, int nbSeq, size_t litSize, uint64_t op0, uint64_t oend,
                    size_t *size, size_t *tail_out) {
    BIT_DStream_t bit;
    if (ZSTD_isError(BIT_initDStream(&bit, sp, seqSize))) return FAIL();
    ZSTD_fseState LL, OF, ML;   /* (as ZSTD_decompressSequences: the bit stream first, then the three states) */
    ZSTD_initFseState(&LL, &bit, d->LLTptr);
    ZSTD_initFseState(&OF, &bit, d->OFTptr);
    ZSTD_initFseState(&ML, &bit, d->MLTptr);
    const uint64_t gLL = map_table(d->LLTptr, G_LLT), gOF = map_table(d->OFTptr, G_OFT), gML = map_table(d->MLTptr, G_MLT);
    memcpy(GP(G_BIT), sp, seqSize);
    memset(GP(G_BIT + seqSize), 0, 16);
    /* the state as the native loop reads it (zstd 1.4's seqState_t): bit stream 0x0-0x27, LL 0x28/0x30, OF 0x38/0x40, ML
       0x48/0x50, repeat offsets 0x58-0x68 */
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
    /* the context's fields the loop reads: prefixStart, virtualStart, dictEnd (no dictionary: the output's start), literals */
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
    memset(GP(oend), 0xA5, 64);   /* (a canary past the output's end: the loop must not write there) */
    const uint64_t r = seq_native(&c);
    n_loops++;
    for (int k = 0; k < 64; k++)
        if (arena[oend + k] != 0xA5) {
            if (getenv("ZSTD_TEST_LOG")) fprintf(stderr, "loop wrote past oend at +%d\n", k);
            return FAIL();
        }
    if (r > (uint64_t)-0x78) return FAIL();   /* (an error code) */
    if (r32(G_NB) != 0) return FAIL();        /* (every sequence done) */
    /* the lifted caller's part after the loop: the repeat offsets back, the last literals out */
    for (int i = 0; i < 3; i++) d->entropy.rep[i] = (U32)r64(G_S + 0x58 + 8 * i);
    const uint64_t lp = r64(G_LIT);
    if (lp < G_LITBUF || lp > G_LITBUF + litSize) return FAIL();
    const uint64_t tail = G_LITBUF + litSize - lp;
    memcpy(GP(op0 + r), GP(lp), tail);
    *size = r + tail;
    *tail_out = tail;
    return 1;
}

/* one compressed block: libzstd's literals and sequence headers, then the native loop on the rest. The loop runs twice: over the
   whole output's room (to learn the block's size), then with the output ending where the block's last sequence does (the
   literals after it are the lifted caller's), so the loop's end-of-output path (the stand-in) runs. 0 when anything fails */
static int decode_block(ZSTD_DCtx *d, const uint8_t *src, size_t srcSize, size_t *produced, uint64_t oend) {
    /* (room for the literals after the block: libzstd then keeps them in one piece, which the loop's body expects; a split
       between a buffer and the output is the other body's, refused below) */
    static uint8_t litbuf[2 * ZSTD_BLOCKSIZE_MAX + 256];
    const size_t lcs = ZSTD_decodeLiteralsBlock(d, src, srcSize, litbuf, sizeof litbuf, not_streaming);
    if (ZSTD_isError(lcs) || d->litSize > ZSTD_BLOCKSIZE_MAX || d->litBufferLocation == ZSTD_split) {
        if (getenv("ZSTD_TEST_LOG")) fprintf(stderr, "lit: %s src %zu litSize %zu\n", ZSTD_getErrorName(lcs), srcSize, d->litSize);
        return FAIL();
    }
    const size_t litSize = d->litSize;
    memcpy(GP(G_LITBUF), d->litPtr, litSize);
    n_blocks++;
    const uint8_t *sp = src + lcs;
    size_t seqSize = srcSize - lcs;
    int nbSeq = 0;
    const size_t hs = ZSTD_decodeSeqHeaders(d, &nbSeq, sp, seqSize);
    if (ZSTD_isError(hs) || hs > seqSize) {
        if (getenv("ZSTD_TEST_LOG")) fprintf(stderr, "seq headers: %s; src %zu lit %zu litSize %zu\n",
                                             ZSTD_isError(hs) ? ZSTD_getErrorName(hs) : "too long", srcSize, lcs, litSize);
        return FAIL();
    }
    sp += hs;
    seqSize -= hs;
    const uint64_t op0 = ARENA_OUT + *produced;
    if (nbSeq == 0) {   /* (no sequences: the literals are all there is) */
        memcpy(GP(op0), GP(G_LITBUF), litSize);
        *produced += litSize;
        return 1;
    }
    /* what the lifted body does before its loop, and the loop does not: dctx->fseEntropy (the next block's repeat tables need it) */
    d->fseEntropy = 1;
    U32 reps0[ZSTD_REP_NUM];
    memcpy(reps0, d->entropy.rep, sizeof reps0);
    size_t size1 = 0, size2 = 0, tail1 = 0, tail2 = 0;
    if (!run_pass(d, sp, seqSize, nbSeq, litSize, op0, oend, &size1, &tail1)) return FAIL();
    memcpy(d->entropy.rep, reps0, sizeof reps0);
    if (!run_pass(d, sp, seqSize, nbSeq, litSize, op0, op0 + size1 - tail1, &size2, &tail2) || size2 != size1) return FAIL();
    *produced += size1;
    n_seqs += nbSeq;
    return 1;
}

static int decode_frame(const char *name, const uint8_t *src, size_t srcSize) {
    const unsigned long long cap = ZSTD_getFrameContentSize(src, srcSize);
    if (cap == ZSTD_CONTENTSIZE_UNKNOWN || cap == ZSTD_CONTENTSIZE_ERROR) {
        printf("%s: FAIL no content size\n", name);
        return 0;
    }
    uint8_t *ref = malloc(cap + 1);
    const size_t rr = ZSTD_decompress(ref, cap + 1, src, srcSize);
    if (ZSTD_isError(rr) || rr != cap) {
        printf("%s: FAIL libzstd does not decode the frame\n", name);
        free(ref);
        return 0;
    }
    arena = calloc(1, ARENA_OUT + cap + 0x1000);
    ZSTD_DCtx *d = ZSTD_createDCtx();
    int ok = d != NULL && !ZSTD_isError(ZSTD_decompressBegin(d));
    const size_t hs = ZSTD_frameHeaderSize(src, srcSize);
    if (!ok || ZSTD_isError(hs) || hs > srcSize) ok = 0;
    /* the frame header's part libzstd's block decoder reads (its literals' buffer is sized by fParams.blockSizeMax, set by
       ZSTD_decodeFrameHeader, which is static: as it sets it here, the window's size, at most a block) */
    ZSTD_frameHeader fh;
    if (ok && ZSTD_getFrameHeader(&fh, src, srcSize) != 0) ok = 0;
    if (ok) {
        d->fParams = fh;
        d->fParams.blockSizeMax = (unsigned)(fh.windowSize < ZSTD_BLOCKSIZE_MAX ? fh.windowSize : ZSTD_BLOCKSIZE_MAX);
    }
    const uint8_t *ip = src + hs, *end = src + srcSize;
    size_t produced = 0;
    while (ok) {
        if (end - ip < 3) { ok = 0; break; }
        const uint32_t bh = ip[0] | (ip[1] << 8) | (ip[2] << 16);
        const int last = bh & 1;
        const unsigned type = (bh >> 1) & 3;
        const size_t bsize = bh >> 3;
        ip += 3;
        uint8_t *o = arena + ARENA_OUT + produced;
        if (type == 0) {   /* raw */
            if ((size_t)(end - ip) < bsize) { ok = 0; break; }
            memcpy(o, ip, bsize);
            ip += bsize;
            produced += bsize;
        } else if (type == 1) {   /* RLE */
            if (end - ip < 1) { ok = 0; break; }
            memset(o, ip[0], bsize);
            ip += 1;
            produced += bsize;
        } else if (type == 2) {   /* compressed */
            if ((size_t)(end - ip) < bsize || !decode_block(d, ip, bsize, &produced, ARENA_OUT + cap)) { ok = 0; break; }
            ip += bsize;
        } else {
            ok = 0;
            break;
        }
        if (last) break;
    }
    if (ok && produced == cap && memcmp(arena + ARENA_OUT, ref, cap) != 0) {
        size_t k = 0;
        while (arena[ARENA_OUT + k] == ref[k]) k++;
        printf("  first difference at %zu\n", k);
        ok = 0;
    }
    if (produced != cap) ok = 0;
    printf("%s: %s (%llu bytes)\n", name, ok ? "OK" : "FAIL", cap);
    ZSTD_freeDCtx(d);
    free(arena);
    free(ref);
    return ok;
}

int main(int argc, char **argv) {
    int bad = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc == 2 && strcmp(argv[1], "--mode") == 0) {   /* the switch as read from HOS_ZSTD_SEQ_NATIVE */
        printf("mode %d\n", zstd_mode());
        return 0;
    }
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        if (!f) { printf("%s: FAIL cannot open\n", argv[i]); bad++; continue; }
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *buf = malloc(n > 0 ? n : 1);
        if (fread(buf, 1, n, f) != (size_t)n) { printf("%s: FAIL read\n", argv[i]); bad++; fclose(f); continue; }
        fclose(f);
        if (!decode_frame(argv[i], buf, n)) bad++;
        free(buf);
    }
    printf("summary: %d failed of %d frames; compressed blocks %ld, native loops %ld, sequences %ld, stand-in ends %ld\n",
           bad, argc - 1, n_blocks, n_loops, n_seqs, n_seq_end);
    if (n_loops == 0 || n_seq_end == 0) {
        printf("FAIL: the native loop or the sequence end did not run\n");
        return 1;
    }
    return bad != 0;
}
'''


def make_frames(d):
    """python-zstandard's frames of the inputs named here, in d"""
    import zstandard
    rnd = random.Random(1514)
    words = [bytes(rnd.choice(b"abcdefghijklmnopqrstuvwxyz") for _ in range(rnd.randint(2, 9))) for _ in range(400)]
    text = b" ".join(rnd.choice(words) for _ in range(120000))
    noise = rnd.randbytes(300000)
    mixed = b"".join(text[i:i + 4000] + noise[i // 2:i // 2 + 2500] for i in range(0, 300000, 4000))
    cases = {"text": (text[:600000], (1, 3, 19)), "mixed": (mixed, (1, 3, 19)), "random": (noise, (3,)),
             "zeros": (bytes(400000), (3,)), "small": (text[:1000], (3,)), "empty": (b"", (3,))}
    names = []
    for name, (data, levels) in cases.items():
        for level in levels:
            p = d / ("%s-%d.zst" % (name, level))
            p.write_bytes(zstandard.ZstdCompressor(level=level).compress(data))
            names.append(p)
    p = d / "text-checksum.zst"
    p.write_bytes(zstandard.ZstdCompressor(level=3, write_checksum=True).compress(text[:200000]))
    names.append(p)
    return names


def build(cc, tmp, native_text, env_h=ENV_ON_H):
    """the harness with the code under test (native_text) and libzstd's objects, in tmp: the exe's path"""
    tmp = Path(tmp)
    tmp.mkdir(parents=True, exist_ok=True)
    (tmp / "zstd_native.c").write_text(native_text, encoding="utf-8")
    (tmp / "hos.h").write_text(HOS_H.replace("__ENV_ON_H__", str(env_h)), encoding="utf-8")
    (tmp / "harness.c").write_text(HARNESS, encoding="utf-8")
    flags = ["-O1", "-g", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I" + str(ZSTD),
             "-I" + str(ZSTD / "decompress"), "-I" + str(ZSTD / "common"), "-I" + str(tmp)]
    objs = []
    for i, f in enumerate(SOURCES):
        o = tmp / ("z%d.o" % i)
        subprocess.run([cc, "-c", str(ZSTD / f), "-o", str(o), "-w"] + flags, check=True)
        objs.append(str(o))
    exe = tmp / "harness"
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-function", "-include", str(env_h),
                    "-I" + str(tmp), str(tmp / "harness.c"), "-o", str(exe)] + flags + objs, check=True)
    return exe


def run(exe, files):
    r = subprocess.run([str(exe)] + [str(f) for f in files], capture_output=True, text=True, timeout=600)
    return r.returncode, r.stdout + r.stderr


def check_mode(cc, tmp):
    """HOS_ZSTD_SEQ_NATIVE as read: unset or empty 0 (lifted, off by default), 0/off/false/no 0 (lifted), 2 both, anything else 1"""
    exe = build(cc, Path(tmp) / "mode", NATIVE.read_text(encoding="utf-8"))
    want = {None: 0, "": 0, "0": 0, "off": 0, "FALSE": 0, "no": 0, "1": 1, "2": 2, "yes": 1, "junk": 1}
    for value, mode in want.items():
        env = dict(os.environ)
        env.pop("HOS_ZSTD_SEQ_NATIVE", None)
        if value is not None:
            env["HOS_ZSTD_SEQ_NATIVE"] = value
        r = subprocess.run([str(exe), "--mode"], capture_output=True, text=True, env=env)
        got = r.stdout.strip()
        if got != "mode %d" % mode:
            raise SystemExit("FAIL: HOS_ZSTD_SEQ_NATIVE=%r gives %r, want mode %d" % (value, got, mode))
    return "switch: HOS_ZSTD_SEQ_NATIVE unset/0/off/2/junk as the kill switch reads them"


def check_patch():
    """nx2/oot_patches.py: the call at the head of f_801102e0 and its declaration, once, and not on another function"""
    sys.path.insert(0, str(ROOT / "nx2"))
    import oot_patches as op
    lifted = '#include "a64.h"\nvoid f_801102e0(Ctx *__restrict A64_NOESC c) {\n    c->x[0]=1;\n}\n'
    out = op.patch_zstd_seq(lifted)
    assert out is not None and out.count(op.ZSTD_SEQ_CALL) == 1, "the call is not made once"
    assert "int hos_zstd_seq(Ctx *c, void (*self)(Ctx *));" in out, "no declaration after a64.h"
    assert out.index(op.ZSTD_SEQ_CALL) < out.index("c->x[0]=1"), "the call is not the function's first statement"
    assert op.patch_zstd_seq(out) == out, "a file patched before changes"
    assert op.patch_zstd_seq('#include "a64.h"\nvoid f_80115c80(Ctx *__restrict A64_NOESC c) {\n}\n') is None
    counts = op.patch_file(lifted, "code_test.c", protect_hearts=True)[1]
    assert counts["zstd sequence loop hook"] == 1, counts
    return "patch: f_801102e0's call made once, first in the function, and not on other functions"


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    native = NATIVE.read_text(encoding="utf-8")
    assert native.count(MUTANT[0]) == 1, "the mutant's line is not in host/zstd_native.c once"
    with tempfile.TemporaryDirectory(prefix="zstd-native-seq-") as tmp:
        frames = make_frames(Path(tmp))
        exe = build(a.cc, Path(tmp) / "ok", native)
        rc, out = run(exe, frames)
        print(out.rstrip())
        if rc != 0:
            raise SystemExit("FAIL: the native loop's output differs from libzstd's (or did not run)")
        mexe = build(a.cc, Path(tmp) / "mutant", native.replace(MUTANT[0], MUTANT[1], 1))
        mrc, mout = run(mexe, frames)
        if mrc == 0:
            raise SystemExit("FAIL: the mutant passed: the frames do not check the loop\n" + mout)
        print("mutant: rejected (exit %d)" % mrc)
        print(check_mode(a.cc, tmp))
    print(check_patch())
    print("PASS: the native sequence loop decodes the frames as libzstd does, and the mutant fails")


if __name__ == "__main__":
    main()
