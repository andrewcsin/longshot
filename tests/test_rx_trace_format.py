"""A trace of HOS_RX_TRACE reads back as it was written (host/rx_trace_format.h), with no game and no Vulkan.

The recorder (host/rx_trace.c) and the player (host/rx_trace_play.c, longshot --play-trace) share one header for the
file: its structs, the writer and the two readers. The fixture includes that header as it is, writes a header and one
record of every kind the way the recorder does (a struct, then what follows it, sizes that are no multiple of 8
among them), and reads the file back both ways the player does: record by record from the file (the snapshot), and
from memory (the frame, whose submits are handed to the renderer in place). Every record must come back with its kind,
order, tick and bytes, each payload in memory at a multiple of 8, and a submit's recordings where its sizes say. A file
cut short and a record of no kind are refused, and so is a header of another renderer interface, struct layout,
guest window or format, each for its own reason with both values in the message; a header of another build
is not (it plays, which is how a change to the renderer is judged). An image the GPU wrote (the renderer's description of it,
gpu/vk/vk_api.h MkwVkTraceImage, then its texels) and one it could not read back are records like the others.

A recording's texture pointers are the recording process's own heap addresses (host/nvn_native.c tex_copy), so the
recorder writes each as a tag and a place and the player puts an address there: both find them with rx_trace_walk, which
the fixture runs over a recording with every command that holds a pointer (the textures of a render target set, of the
copies and of a clear, and a bound program), and over one cut short and one with no such command.

Then the source: every call into the recorder from host/rx_backend.c stands behind `if (rx_trace_on)`, so a run that
does not record pays that one test per call; longshot_env.txt cannot set HOS_RX_TRACE (it names a file to write); and
host/hos_main.c hands --play-trace to the player.

python -I -B tests/test_rx_trace_format.py [--cc gcc]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

FIXTURE = r"""
#include "host/rx_trace_format.h"
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

enum { MAX_RECORDS = 32 };
static struct { uint32_t kind; uint64_t size; uint8_t *bytes; } wrote[MAX_RECORDS];
static int n_wrote;
static const uint32_t thread = 7;

/* (a record written as the recorder's put does, and kept to compare with what is read) */
static void emit(FILE *f, uint32_t kind, const void *head, size_t nhead, const void *data, size_t ndata) {
    CHECK(n_wrote < MAX_RECORDS);
    uint8_t *all = (uint8_t *)malloc(nhead + ndata + 1);
    CHECK(all);
    if (nhead) memcpy(all, head, nhead);
    if (ndata) memcpy(all + nhead, data, ndata);
    wrote[n_wrote].kind = kind, wrote[n_wrote].size = nhead + ndata, wrote[n_wrote].bytes = all;
    n_wrote++;
    CHECK(rx_trace_write(f, kind, thread, (uint64_t)n_wrote, 1000 + (uint64_t)n_wrote, head, nhead, data, ndata));
}
static void same(int i, const RxTraceRecord *r, const uint8_t *payload) {
    CHECK(i < n_wrote);
    CHECK(r->kind == wrote[i].kind && r->size == wrote[i].size && r->thread == thread);
    CHECK(r->seq == (uint64_t)i + 1 && r->tick == 1001 + (uint64_t)i);
    CHECK(!r->size || !memcmp(payload, wrote[i].bytes, (size_t)r->size));
}

/* (a recording: NOP_BEGIN, n draws, NOP_END) */
static size_t recording(uint8_t *to, int draws) {
    uint8_t *p = to;
    nvn_op_hdr h = {NOP_BEGIN, 8};
    memcpy(p, &h, 8), p += 8;
    for (int i = 0; i < draws; i++) {
        nvn_p_draw d = {4, i, 3, 0, 1};
        h.op = NOP_DRAW, h.size = (uint32_t)((8 + sizeof d + 7) & ~7u);
        memset(p, 0, h.size);
        memcpy(p, &h, 8), memcpy(p + 8, &d, sizeof d), p += h.size;
    }
    h.op = NOP_END, h.size = 8;
    memcpy(p, &h, 8), p += 8;
    return (size_t)(p - to);
}

/* ---- a recording's pointers: the walk the recorder tags the textures with and the player places them with ---- */
#define TEX(k) ((const nvn_tex *)(uintptr_t)(0x7f0000000000ull + (uint64_t)(k) * 0x100))   /* (a host-heap address) */
#define PROG ((const nvn_prog *)(uintptr_t)0x100000001000ull)                              /* (a guest window address) */
static uint8_t *op(uint8_t *p, uint32_t code, const void *payload, size_t n) {
    nvn_op_hdr h;
    h.op = code, h.size = (uint32_t)((8 + n + 7) & ~(size_t)7);
    memset(p, 0, h.size);
    memcpy(p, &h, 8);
    if (n) memcpy(p + 8, payload, n);
    return p + h.size;
}
typedef struct { uint64_t value[16]; int program[16]; int n, stop_at; } Seen;
static int see(void *ctx, uint8_t *field, int is_program) {
    Seen *s = (Seen *)ctx;
    CHECK(s->n < 16);
    memcpy(&s->value[s->n], field, 8);
    s->program[s->n] = is_program;
    return s->n++ != s->stop_at;
}
static int tag(void *ctx, uint8_t *field, int is_program) {   /* (as the recorder: a texture by its place) */
    uint64_t v;
    uint32_t *next = (uint32_t *)ctx;
    memcpy(&v, field, 8);
    if (!v || is_program) return 1;
    v = RX_TRACE_TEX_TAG | (*next)++;
    memcpy(field, &v, 8);
    return 1;
}
static void walk_check(void) {
    static uint64_t words[512];
    uint8_t *start = (uint8_t *)words, *p = start;
    p = op(p, NOP_BEGIN, NULL, 0);
    nvn_p_set_rt rt;
    memset(&rt, 0, sizeof rt);
    rt.n = 2, rt.color[0] = TEX(1), rt.color[1] = TEX(2), rt.color[5] = TEX(9), rt.depth = TEX(3);   /* (5: past n, not one) */
    p = op(p, NOP_SET_RT, &rt, sizeof rt);
    nvn_p_bind_program bp;
    memset(&bp, 0, sizeof bp);
    bp.prog = PROG, bp.stages = 3;
    p = op(p, NOP_BIND_PROGRAM, &bp, sizeof bp);
    nvn_p_draw d = {4, 0, 3, 0, 1};
    p = op(p, NOP_DRAW, &d, sizeof d);
    nvn_p_copy_tt tt;
    memset(&tt, 0, sizeof tt);
    tt.src = TEX(4), tt.dst = TEX(1);
    p = op(p, NOP_COPY_T2T, &tt, sizeof tt);
    nvn_p_clear_tex ct;
    memset(&ct, 0, sizeof ct);
    ct.tex = TEX(5);
    p = op(p, NOP_CLEAR_TEX, &ct, sizeof ct);
    nvn_p_copy_bt bt;
    memset(&bt, 0, sizeof bt);   /* (no texture: the walk still says where the pointer is) */
    p = op(p, NOP_COPY_B2T, &bt, sizeof bt);
    bt.tex = TEX(6);
    p = op(p, NOP_COPY_T2B, &bt, sizeof bt);
    p = op(p, NOP_END, NULL, 0);
    const uint64_t n = (uint64_t)(p - start);
    CHECK(n % 8 == 0 && n < sizeof words);
    CHECK(rx_trace_walk(start, 0, NULL, NULL) == n && rx_trace_walk(start, n, NULL, NULL) == n);
    CHECK(rx_trace_walk(start, n - 8, NULL, NULL) == 0 && rx_trace_walk(start, 12, NULL, NULL) == 0);

    const uint64_t want[9] = {(uint64_t)(uintptr_t)TEX(1), (uint64_t)(uintptr_t)TEX(2), (uint64_t)(uintptr_t)TEX(3),
                              (uint64_t)(uintptr_t)PROG, (uint64_t)(uintptr_t)TEX(4), (uint64_t)(uintptr_t)TEX(1),
                              (uint64_t)(uintptr_t)TEX(5), 0, (uint64_t)(uintptr_t)TEX(6)};
    Seen seen;
    memset(&seen, 0, sizeof seen);
    seen.stop_at = -1;
    CHECK(rx_trace_walk(start, n, see, &seen) == n && seen.n == 9);
    for (int i = 0; i < 9; i++) CHECK(seen.value[i] == want[i] && seen.program[i] == (i == 3));
    memset(&seen, 0, sizeof seen);
    seen.stop_at = 4;   /* (the caller stops the walk: no recording to hand over) */
    CHECK(rx_trace_walk(start, n, see, &seen) == 0 && seen.n == 5);

    uint32_t next = 0;
    CHECK(rx_trace_walk(start, n, tag, &next) == n && next == 7);
    memset(&seen, 0, sizeof seen);
    seen.stop_at = -1;
    CHECK(rx_trace_walk(start, n, see, &seen) == n && seen.n == 9);
    uint32_t place = 0;
    for (int i = 0; i < 9; i++) {
        if (i == 3) CHECK(seen.value[i] == want[i]);   /* (the program: as it was) */
        else if (i == 7) CHECK(seen.value[i] == 0);
        else CHECK((seen.value[i] & RX_TRACE_TEX_MASK) == RX_TRACE_TEX_TAG && (uint32_t)seen.value[i] == place++);
    }
    CHECK((want[0] & RX_TRACE_TEX_MASK) != RX_TRACE_TEX_TAG && (want[3] & RX_TRACE_TEX_MASK) != RX_TRACE_TEX_TAG);
    nvn_op_hdr bad = {NOP_COUNT_, 8};   /* (no command: no recording) */
    memcpy(start + 8, &bad, 8);
    CHECK(rx_trace_walk(start, n, NULL, NULL) == 0 && rx_trace_walk(start, 0, NULL, NULL) == 0);
}

static void header(RxTraceHeader *h) {
    memset(h, 0, sizeof *h);
    memcpy(h->magic, RX_TRACE_MAGIC, sizeof h->magic);
    h->format = RX_TRACE_VERSION, h->api = 29, h->structs = rx_trace_struct_check();
    h->guest_base = 0x100000000000ull, h->guest_size = 1ull << 39;
    h->vbase = 0x10000000000ull, h->vpage = 0x10000, h->present = 1800;
    h->aspect_ratio = 2.3889f, h->wide_margin = 0.125f, h->depth_minus_w = 1;
    snprintf(h->build, sizeof h->build, "%s", "v0.0-test fingerprint 0123abcd");
}
static const char *refusal(const RxTraceHeader *h) {
    static char buf[400];
    return rx_trace_refusal(h, 29, rx_trace_struct_check(), 0x100000000000ull, 1ull << 39, buf, sizeof buf);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    walk_check();
    RxTraceHeader head;
    header(&head);

    /* ---- written ---- */
    FILE *f = fopen(argv[1], "wb");
    CHECK(f);
    CHECK(rx_trace_write_header(f, &head));
    {
        RxTracePools h = {5, 2};
        const uint64_t pools[2][2] = {{0x1000000000ull, 0x200000}, {0x1000400000ull, 0x10000}};
        emit(f, RX_TRACE_POOLS, &h, sizeof h, pools, sizeof pools);
    }
    {
        RxTraceVmaps h = {9, 2};   /* (a pool of three pages, the middle one not mapped, and one of one page) */
        const uint64_t words[] = {0x10000000000ull, 0x30000, 0x1000000000ull, 0, 0x1000010000ull,
                                  0x10000030000ull, 0x10000, 0x1000400000ull};
        emit(f, RX_TRACE_VMAPS, &h, sizeof h, words, sizeof words);
    }
    {
        RxTraceMem m = {0x1000000000ull};
        static uint8_t pages[2 * 4096];
        for (size_t i = 0; i < sizeof pages; i++) pages[i] = (uint8_t)(i * 7 + (i >> 8));
        emit(f, RX_TRACE_MEM, &m, sizeof m, pages, sizeof pages);
    }
    {
        RxTraceSpan s = {0x1000400000ull, 0x10000};
        emit(f, RX_TRACE_POOL_CREATED, &s, sizeof s, NULL, 0);
    }
    {
        RxTraceRegSampler s;
        memset(&s, 0, sizeof s);
        s.slot = 258, s.par.minf = 1, s.par.magf = 2, s.par.lod_max = 12.5f, s.par.border[3] = 1.0f;
        emit(f, RX_TRACE_REG_SAMPLER, &s, sizeof s, NULL, 0);
    }
    nvn_tex tex;
    memset(&tex, 0, sizeof tex);
    tex.magic = NVN_MAGIC('T', 'E', 'X', 0), tex.d.width = 1920, tex.d.height = 1080, tex.d.levels = 1;
    tex.gpu = 0x1000001000ull, tex.L.size = 0x7e9000, tex.serial = 4242;
    emit(f, RX_TRACE_TEX_CREATED, &tex, sizeof tex, NULL, 0);
    {
        RxTraceRegTexture s;
        memset(&s, 0, sizeof s);
        s.slot = 0x102, s.has_view = 1, s.view.base_level = 2, s.view.nlevels = 3, s.tex = tex;
        emit(f, RX_TRACE_REG_TEXTURE, &s, sizeof s, NULL, 0);
    }
    {   /* (an image the GPU wrote, its texels after the renderer's description of it, and one it could not read back) */
        MkwVkTraceImage m;
        static uint8_t texels[48];
        for (size_t k = 0; k < sizeof texels; k++) texels[k] = (uint8_t)(200 - k);
        memset(&m, 0, sizeof m);
        m.tex = tex, m.format = 109, m.aspect = 1, m.type = 1, m.samples = 1;
        m.width = 4, m.height = 2, m.depth = 1, m.levels = 2, m.layers = 1, m.bytes = sizeof texels;
        CHECK(sizeof m % 8 == 0);   /* (the texels follow it at a multiple of 8) */
        emit(f, RX_TRACE_IMAGE, &m, sizeof m, texels, sizeof texels);
        m.samples = 4, m.flags = MKWVK_TRACE_IMAGE_NOT_READ, m.bytes = 0;
        emit(f, RX_TRACE_IMAGE, &m, sizeof m, NULL, 0);
    }
    emit(f, RX_TRACE_FRAME_BEGIN, NULL, 0, NULL, 0);
    const int frame_first = n_wrote;
    {
        RxTraceMem m = {0x1000001ff8ull};   /* (an object's bytes: a size that is no multiple of 8) */
        const uint8_t bytes[11] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
        emit(f, RX_TRACE_MEM, &m, sizeof m, bytes, sizeof bytes);
    }
    static uint8_t body[4096];
    uint64_t sizes[2];
    {
        RxTraceSubmit s = {0x1234567800ull, 2, 1, 0, 0};
        sizes[0] = recording(body + 16, 3);
        sizes[1] = recording(body + 16 + sizes[0], 0);
        memcpy(body, sizes, 16);
        emit(f, RX_TRACE_SUBMIT, &s, sizeof s, body, (size_t)(16 + sizes[0] + sizes[1]));
    }
    {
        RxTraceEvent e = {0x1000000040ull, 3, 0};
        emit(f, RX_TRACE_EVENT_SIGNAL, &e, sizeof e, NULL, 0);
    }
    {
        RxTraceSpan s = {0x1000000000ull, 0x2000};
        emit(f, RX_TRACE_INVALIDATE, &s, sizeof s, NULL, 0);
        emit(f, RX_TRACE_VMAP_CHANGING, &s, sizeof s, NULL, 0);
        emit(f, RX_TRACE_ZERO, &s, sizeof s, NULL, 0);
    }
    {
        nvn_prog prog;
        memset(&prog, 0, sizeof prog);
        prog.magic = NVN_MAGIC('P', 'R', 'O', 'G'), prog.nstage = 2, prog.serial = 77;
        prog.sd[1].data = 0x1000002000ull, prog.sd[1].control = 0x2000000000ull;
        emit(f, RX_TRACE_PROG_CREATED, &prog, sizeof prog, NULL, 0);
        emit(f, RX_TRACE_PROG_RELEASED, &prog, sizeof prog, NULL, 0);
    }
    {
        RxTraceTexels x;
        const uint8_t texels[7] = {9, 8, 7, 6, 5, 4, 3};
        memset(&x, 0, sizeof x);
        x.tex = tex, x.level = 1, x.r.width = 7, x.r.height = 1, x.r.depth = 1, x.row = 7, x.img = 7, x.bytes = sizeof texels;
        emit(f, RX_TRACE_WRITE_TEXELS, &x, sizeof x, texels, sizeof texels);
        x.bytes = 0, x.guest = 0x3000000000ull;
        emit(f, RX_TRACE_READ_TEXELS, &x, sizeof x, NULL, 0);
    }
    emit(f, RX_TRACE_TEX_RELEASED, &tex, sizeof tex, NULL, 0);
    emit(f, RX_TRACE_FINISH, NULL, 0, NULL, 0);
    {
        RxTracePresent p;
        memset(&p, 0, sizeof p);
        p.has_tex = 1, p.has_crop = 1, p.crop[2] = 1920, p.crop[3] = 1080, p.tex = tex;
        emit(f, RX_TRACE_PRESENT, &p, sizeof p, NULL, 0);
    }
    emit(f, RX_TRACE_FRAME_END, NULL, 0, NULL, 0);
    CHECK(fclose(f) == 0);

    /* ---- the header: read, and refused when its layouts or interface are not this build's ---- */
    f = fopen(argv[1], "rb");
    CHECK(f);
    RxTraceHeader got;
    CHECK(rx_trace_read_header(f, &got));
    CHECK(!memcmp(&got, &head, sizeof got));
    CHECK(refusal(&got) == NULL);
    {
        const char *why[5];
        char keep[5][400];
        RxTraceHeader h = got;
        h.magic[0] = 'X', why[0] = refusal(&h), strcpy(keep[0], why[0]), h = got;
        h.format++, why[1] = refusal(&h), strcpy(keep[1], why[1]), h = got;
        h.api++, why[2] = refusal(&h), strcpy(keep[2], why[2]), h = got;
        h.structs ^= 1, why[3] = refusal(&h), strcpy(keep[3], why[3]), h = got;
        h.guest_base += 0x1000, why[4] = refusal(&h), strcpy(keep[4], why[4]), h = got;
        for (int i = 0; i < 5; i++) {
            CHECK(why[i] != NULL);
            for (int k = 0; k < i; k++) CHECK(strcmp(keep[i], keep[k]));   /* (each for its own reason) */
        }
        CHECK(strstr(keep[1], "format") && strstr(keep[2], "interface version 30") && strstr(keep[2], "has 29"));
        CHECK(strstr(keep[3], "layouts") && strstr(keep[4], "guest window"));
        h.guest_size >>= 1;
        CHECK(refusal(&h) != NULL);
        h = got;
        /* ANOTHER BUILD plays: the build string is not compared, a trace of one commit plays on another with the same
           layouts (that is how a change to the renderer is judged) */
        snprintf(h.build, sizeof h.build, "%s", "v9.9-another-commit deadbeef");
        CHECK(refusal(&h) == NULL);
        memset(h.build, 'a', sizeof h.build);   /* (not even one with no end) */
        CHECK(refusal(&h) == NULL);
    }

    /* ---- record by record from the file, as the player reads the snapshot ---- */
    RxTraceRecord r;
    int i = 0, state;
    static uint8_t payload[1 << 16];
    while ((state = rx_trace_read(f, &r)) == 1) {
        CHECK(r.size <= sizeof payload);
        if (r.kind == RX_TRACE_MEM) {   /* (the player reads a MEM record's address, then its bytes straight to their place) */
            RxTraceMem m;
            CHECK(rx_trace_read_bytes(f, &m, sizeof m));
            memcpy(payload, &m, sizeof m);
            CHECK(rx_trace_read_bytes(f, payload + sizeof m, r.size - sizeof m));
        } else {
            CHECK(rx_trace_read_bytes(f, payload, r.size));
        }
        CHECK(rx_trace_read_fill(f, &r));
        same(i++, &r, payload);
    }
    CHECK(state == 0 && i == n_wrote);
    CHECK(wrote[frame_first - 1].kind == RX_TRACE_FRAME_BEGIN && wrote[n_wrote - 1].kind == RX_TRACE_FRAME_END);

    /* ---- from memory, as the player reads the frame ---- */
    CHECK(fseek(f, (long)sizeof head, SEEK_SET) == 0);
    static uint64_t aligned[1 << 14];   /* (64-bit words: a buffer at a multiple of 8, as malloc gives the player) */
    uint8_t *buf = (uint8_t *)aligned;
    const uint64_t len = fread(buf, 1, sizeof aligned, f);
    CHECK(len > 0 && len < sizeof aligned && len % 8 == 0);
    fclose(f);
    uint64_t at = 0;
    const uint8_t *p;
    i = 0;
    while ((state = rx_trace_next(buf, len, &at, &r, &p)) == 1) {
        CHECK(((uintptr_t)p & 7) == 0);
        same(i, &r, p);
        if (r.kind == RX_TRACE_IMAGE) {   /* (as the player keeps one: the description, then its texels, or none) */
            const MkwVkTraceImage *m = (const MkwVkTraceImage *)p;
            CHECK(r.size >= sizeof *m && m->tex.serial == 4242 && m->width == 4);
            if (m->flags & MKWVK_TRACE_IMAGE_NOT_READ) CHECK(r.size == sizeof *m && m->bytes == 0);
            else CHECK(m->bytes == r.size - sizeof *m && ((const uint8_t *)(m + 1))[47] == 200 - 47);
        }
        if (r.kind == RX_TRACE_SUBMIT) {   /* (the handles the player gives the renderer: each recording, whole) */
            const RxTraceSubmit *s = (const RxTraceSubmit *)p;
            const uint64_t *n = (const uint64_t *)(s + 1);
            const uint8_t *rec = (const uint8_t *)(n + s->n);
            CHECK(s->n == 2 && s->with_queue == 1 && s->queue == 0x1234567800ull);
            CHECK(sizeof *s + 16 + n[0] + n[1] == r.size && n[0] == sizes[0] && n[1] == sizes[1]);
            for (uint32_t k = 0; k < s->n; rec += n[k], k++) {
                nvn_op_hdr first, last;
                memcpy(&first, rec, 8), memcpy(&last, rec + n[k] - 8, 8);
                CHECK(((uintptr_t)rec & 7) == 0 && first.op == NOP_BEGIN && last.op == NOP_END);
            }
        }
        i++;
    }
    CHECK(state == 0 && i == n_wrote && at == len);

    /* ---- cut short, or no record: refused, never read past ---- */
    for (uint64_t cut = 1; cut < 64; cut += 5) {
        at = 0, state = 1;
        while (state == 1) state = rx_trace_next(buf, len - cut, &at, &r, &p);
        CHECK(state == -1);
    }
    at = 0;
    CHECK(rx_trace_next(buf, 0, &at, &r, &p) == 0);
    memset(buf, 0, 4);   /* (kind 0) */
    at = 0;
    CHECK(rx_trace_next(buf, len, &at, &r, &p) == -1);
    r.kind = RX_TRACE_KINDS_, r.thread = 0, r.size = 0, r.seq = 1, r.tick = 0;
    memcpy(buf, &r, sizeof r);
    at = 0;
    CHECK(rx_trace_next(buf, len, &at, &r, &p) == -1);
    r.kind = RX_TRACE_MEM, r.size = ~0ull;   /* (a size past the end, and one that wraps when filled up to 8) */
    memcpy(buf, &r, sizeof r);
    at = 0;
    CHECK(rx_trace_next(buf, len, &at, &r, &p) == -1);

    f = fopen(argv[1], "wb");   /* (a file that ends inside a record's head) */
    CHECK(f && rx_trace_write_header(f, &head) && fwrite(&r, 1, 12, f) == 12 && fclose(f) == 0);
    f = fopen(argv[1], "rb");
    CHECK(f && rx_trace_read_header(f, &got) && rx_trace_read(f, &r) == -1);
    fclose(f);
    f = fopen(argv[1], "wb");   /* (and one shorter than a header) */
    CHECK(f && fwrite(&head, 1, 100, f) == 100 && fclose(f) == 0);
    f = fopen(argv[1], "rb");
    CHECK(f && !rx_trace_read_header(f, &got));
    fclose(f);

    CHECK(rx_trace_padded(0) == 0 && rx_trace_padded(1) == 8 && rx_trace_padded(8) == 8 && rx_trace_padded(9) == 16);
    printf("%d records round-tripped\n", n_wrote);
    return 0;
}
"""


def check_source():
    backend = (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    calls = 0
    for number, line in enumerate(backend.splitlines(), 1):
        names = [n for n in re.findall(r"\brx_trace_(\w+)\(", line) if n not in ("init", "collect", "images")]
        if not names:
            continue
        calls += len(names)
        if len(names) != 1 or not line.strip().startswith("if (rx_trace_on) rx_trace_" + names[0] + "("):
            raise SystemExit("host/rx_backend.c:%d calls the recorder without `if (rx_trace_on)` before it: a run that "
                             "does not record pays for it" % number)
    if calls < 15:
        raise SystemExit("host/rx_backend.c: only %d calls into the recorder (the check reads the wrong text?)" % calls)
    if "rx_trace_init();" not in block(backend, "int rx_start(void *hwnd) {"):
        raise SystemExit("rx_start does not ask whether the run records before it hands the kept calls over")
    main_c = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    if '"HOS_RX_TRACE"' not in block(main_c, "static int env_line_allowed("):
        raise SystemExit("longshot_env.txt can set HOS_RX_TRACE, a file to write")
    if 'rx_trace_play(play_trace' not in main_c or '"--play-trace"' not in main_c:
        raise SystemExit("host/hos_main.c does not hand --play-trace to the player")
    recorder = (ROOT / "host" / "rx_trace.c").read_text(encoding="utf-8")
    player = (ROOT / "host" / "rx_trace_play.c").read_text(encoding="utf-8")
    for name, text in (("host/rx_trace.c", recorder), ("host/rx_trace_play.c", player)):
        if '#include "rx_trace_format.h"' not in text:
            raise SystemExit(name + " does not read the trace's layout from host/rx_trace_format.h")
    if "rx_trace_write(" not in recorder or "rx_trace_refusal(" not in player or "rx_trace_next(" not in player:
        raise SystemExit("the recorder or the player has a writer, a reader or a header check of its own")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="rx-trace-format-") as tmp:
        c, exe = Path(tmp) / "fixture.c", Path(tmp) / "fixture.exe"
        c.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([a.cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), str(c), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe), str(Path(tmp) / "trace.bin")], check=True, timeout=60)
    print("ok: a trace reads back as written; a cut file and a header of other layouts are refused; another build's plays")


if __name__ == "__main__":
    main()
