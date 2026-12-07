/* anim_pass.c: host kernel for one model's whole skeletal animation pass (SPEC.md, INTERFACE.md).

   Memory model: every guest data page the pass touches is viewed once, whole (one crossing a page). The first
   write to a page copies it into the call's store together with a bitmap of the bytes written; later reads of the
   page come from the copy, so the pass sees its own writes (the pages of the output bones, written almost whole,
   skip the copy: see bone_page). The answer's runs are the bitmap's runs of set bits. */
#include "anim_pass.h"
#include <string.h>
#include <setjmp.h>
#include <emmintrin.h>
#if defined(__FMA__) && defined(__SSE4_1__) && defined(__AVX2__)
#include <immintrin.h>
#define HAVE_FUSED 1
#else
#define HAVE_FUSED 0
#endif

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define NOINLINE __attribute__((noinline))
#define INLINE static inline __attribute__((always_inline))

#define PAGE 4096u
#define SLOT (PAGE + 512u)            /* a private page and its written-bytes bitmap */
#define MAX_PAGES 227u
#define TAB 64u
#define MAX_OCC 2048u
#define THRESH 0x3727c5acu            /* 1e-5 as binary32 */

typedef struct Pg {
    uint64_t pn;       /* guest page number */
    uint8_t *cur;      /* the page's current bytes: the view until the first write, then the private copy */
    uint64_t *bits;    /* written-bytes bitmap (NULL while the page is not private) */
    const uint8_t *view;   /* the page as the call began */
    uint32_t sparse;   /* private without the copy: only the marked bytes of cur are current (see bone_page) */
} Pg;

typedef struct Ctx {
    Pg *tab[TAB];
    const uint8_t *img;
    uint64_t img_base, img_bytes;
    const AnimPassCall *call;
    const AnimPassLibrary *lib;
    uint64_t state;
    uint8_t *store_next, *store_end;
    Pg *bp[2];         /* the two bone pages used last (private), most recent first */
    uint64_t clr_lo, clr_hi;   /* the pose records zeroed by this group: every byte of them is marked */
    uint32_t npages;
    int fz;
    int reason;
    uint8_t srch[8];   /* cached search-table decodes (image only): 0 unknown */
    uint8_t evl[3][4]; /* cached evaluator decodes (image only): 0 unknown */
    jmp_buf jb;
    Pg dummy;
    Pg pages[MAX_PAGES];
} Ctx;

static NOINLINE __attribute__((noreturn)) void fail(Ctx *c, int reason)
{
    c->reason = reason;
    longjmp(c->jb, 1);
}

/* ---- unaligned scalars ---- */
INLINE uint64_t ld64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
INLINE uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
INLINE uint32_t ld16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
INLINE float ldf(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }
INLINE void st32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
INLINE void stf(uint8_t *p, float v) { memcpy(p, &v, 4); }
INLINE uint32_t fbits(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
INLINE float bitsf(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }

/* ---- pages ---- */
/* complete a sparse page: its unmarked bytes come from the view */
static NOINLINE void densify(Pg *p)
{
    uint32_t w, i;
    for (w = 0; w < 64; w++) {
        uint64_t m = p->bits[w];
        uint8_t *d = p->cur + 64 * w;
        const uint8_t *v = p->view + 64 * w;
        if (m == ~0ull) continue;
#if HAVE_FUSED
        for (i = 0; i < 64; i += 32) {
            const __m256i bit = _mm256_set1_epi64x((long long)0x8040201008040201ull);
            __m256i bm = _mm256_shuffle_epi8(_mm256_set1_epi32((int)(uint32_t)(m >> i)),
                _mm256_setr_epi64x(0, 0x0101010101010101ll, 0x0202020202020202ll, 0x0303030303030303ll));
            __m256i sel = _mm256_cmpeq_epi8(_mm256_and_si256(bm, bit), bit);
            __m256i x = _mm256_blendv_epi8(_mm256_loadu_si256((const __m256i *)(const void *)(v + i)),
                                           _mm256_loadu_si256((const __m256i *)(const void *)(d + i)), sel);
            _mm256_storeu_si256((__m256i *)(void *)(d + i), x);
        }
#else
        for (i = 0; i < 64; i++) if (!((m >> i) & 1)) d[i] = v[i];
#endif
    }
    p->sparse = 0;
}

static NOINLINE Pg *pg_slow(Ctx *c, uint64_t pn)
{
    Pg *p = c->pages;
    uint32_t i, n = c->npages;
    uint64_t at = pn << 12;
    const void *v;
    for (i = 0; i < n; i++, p++)
        if (p->pn == pn) {
            if (UNLIKELY(p->sparse)) densify(p);
            c->tab[pn & (TAB - 1)] = p;
            return p;
        }
    if (pn >> 52) fail(c, ANIM_PASS_RANGE);
    if (at - c->img_base < c->img_bytes || c->img_base - at < PAGE) fail(c, ANIM_PASS_RANGE);
    if (n == MAX_PAGES) fail(c, ANIM_PASS_ROOM);
    v = c->call->view(at, PAGE);
    if (!v) fail(c, ANIM_PASS_RANGE);
    p->pn = pn; p->cur = (uint8_t *)(uintptr_t)v; p->bits = NULL;
    p->view = (const uint8_t *)v; p->sparse = 0;
    c->npages = n + 1;
    c->tab[pn & (TAB - 1)] = p;
    return p;
}

INLINE Pg *pg(Ctx *c, uint64_t pn)
{
    Pg *p = c->tab[pn & (TAB - 1)];
    if (LIKELY(p->pn == pn)) return p;
    return pg_slow(c, pn);
}

INLINE void copy_bytes(uint8_t *d, const uint8_t *s, uint32_t n)   /* n a multiple of 64 */
{
#if HAVE_FUSED
    uint32_t i;
    for (i = 0; i < n; i += 64) {
        __m256i a = _mm256_loadu_si256((const __m256i *)(const void *)(s + i));
        __m256i b = _mm256_loadu_si256((const __m256i *)(const void *)(s + i + 32));
        _mm256_storeu_si256((__m256i *)(void *)(d + i), a);
        _mm256_storeu_si256((__m256i *)(void *)(d + i + 32), b);
    }
#else
    memcpy(d, s, n);
#endif
}

/* make a page private. The bytes [zo, zo + zn) are about to be overwritten whole: they are not copied */
static NOINLINE void pg_private_z(Ctx *c, Pg *p, uint32_t zo, uint32_t zn)
{
    uint8_t *m = c->store_next;
    uint32_t a = zo & ~63u, b = (zo + zn + 63) & ~63u;
    if ((size_t)(c->store_end - m) < SLOT) fail(c, ANIM_PASS_ROOM);
    c->store_next = m + SLOT;
    if (zn < 256) copy_bytes(m, p->cur, PAGE);
    else {
        copy_bytes(m, p->cur, a + 64);
        copy_bytes(m + b - 64, p->cur + b - 64, PAGE - (b - 64));
    }
    memset(m + PAGE, 0, 512);
    p->cur = m;
    p->bits = (uint64_t *)(void *)(m + PAGE);
}

static NOINLINE void pg_private(Ctx *c, Pg *p) { pg_private_z(c, p, 0, 0); }

INLINE void markbits(uint64_t *b, uint32_t o, uint32_t n)
{
    uint32_t e = o + n - 1, w0 = o >> 6, w1 = e >> 6;
    uint64_t m0 = ~0ull << (o & 63), m1 = ~0ull >> (63 - (e & 63));
    if (LIKELY(w0 == w1)) b[w0] |= m0 & m1;
    else {
        b[w0] |= m0;
        for (w0++; w0 < w1; w0++) b[w0] = ~0ull;
        b[w1] |= m1;
    }
}

/* mark the bytes of mask m (bit i: byte o + i), all inside the page */
INLINE void markmask(uint64_t *b, uint32_t o, uint32_t m)
{
    uint32_t w = o >> 6, sh = o & 63;
    b[w] |= (uint64_t)m << sh;
    if (sh > 32) b[w + 1] |= (uint64_t)m >> (64 - sh);
}

/* mark a 96-byte span's bytes by pattern (bit i of hi:lo is byte o + i), all inside the page */
INLINE void mark96(uint64_t *b, uint32_t o, uint64_t lo, uint64_t hi)
{
    uint32_t w = o >> 6, sh = o & 63;
    unsigned __int128 m = (((unsigned __int128)hi << 64) | lo) << sh;
    b[w] |= (uint64_t)m;
    b[w + 1] |= (uint64_t)(m >> 64);
    if (sh > 32) b[w + 2] |= hi >> (64 - sh);
}
#define BONE_LO 0xffffffffffff000full   /* an output bone's bytes [0, 4) and [16, 96) */
#define BONE_HI 0x00000000ffffffffull
#define BONE0_LO 0x00000000ffff000full  /* the same without the rows: [0, 4), [16, 32), [80, 96) */
#define BONE0_HI 0x00000000ffff0000ull

/* ---- output bones: a pass writes 84 of a bone's 96 bytes and reads only its flags word. Their pages turn private
   without the copy ("sparse": the unmarked bytes are still in the view only) and stay out of the lookup table, so
   every other access reaches them through pg_slow, which completes them first ---- */
static NOINLINE Pg *bone_page(Ctx *c, uint64_t pn)
{
    Pg *p = c->pages;
    uint32_t i, n = c->npages;
    for (i = 0; i < n; i++, p++) if (p->pn == pn) break;
    if (i == n) p = pg_slow(c, pn);
    if (!p->bits) {
        uint8_t *m = c->store_next;
        if ((size_t)(c->store_end - m) < SLOT) fail(c, ANIM_PASS_ROOM);
        c->store_next = m + SLOT;
        memset(m + PAGE, 0, 512);
        p->cur = m;
        p->bits = (uint64_t *)(void *)(m + PAGE);
        p->sparse = 1;
        if (c->tab[pn & (TAB - 1)] == p) c->tab[pn & (TAB - 1)] = &c->dummy;
    }
    c->bp[1] = c->bp[0]; c->bp[0] = p;
    return p;
}

INLINE Pg *bone_pg(Ctx *c, uint64_t pn)
{
    Pg *p = c->bp[0], *q = c->bp[1];
    if (LIKELY(p->pn == pn)) return p;
    if (LIKELY(q->pn == pn)) { c->bp[0] = q; c->bp[1] = p; return q; }
    return bone_page(c, pn);
}

/* the current flags word of the bone at offset o of its page */
INLINE uint32_t bone_word(Pg *p, uint32_t o)
{
    if (LIKELY(p->sparse)) {
        uint32_t w = o >> 6, sh = o & 63, m = (uint32_t)(p->bits[w] >> sh);
        if (UNLIKELY(sh > 60)) m |= (uint32_t)(p->bits[w + 1] << (64 - sh));
        m &= 15;
        if (LIKELY(m == 0)) return ld32(p->view + o);
        if (UNLIKELY(m != 15)) densify(p);
    }
    return ld32(p->cur + o);
}

/* a bone that crosses pages: its flags word, and its bytes stored piece by piece */
static NOINLINE uint32_t bone_word_x(Ctx *c, uint64_t a)
{
    uint8_t t[4];
    uint32_t i;
    for (i = 0; i < 4; i++) {
        uint64_t x = a + i;
        uint32_t o = (uint32_t)x & (PAGE - 1);
        Pg *p = bone_pg(c, x >> 12);
        t[i] = (!p->sparse || ((p->bits[o >> 6] >> (o & 63)) & 1)) ? p->cur[o] : p->view[o];
    }
    return ld32(t);
}

static NOINLINE void bone_put(Ctx *c, uint64_t a, const uint8_t *src, uint32_t n)
{
    while (n) {
        uint32_t o = (uint32_t)a & (PAGE - 1), k = PAGE - o < n ? PAGE - o : n;
        Pg *p = bone_pg(c, a >> 12);
        memcpy(p->cur + o, src, k);
        markbits(p->bits, o, k);
        a += k; src += k; n -= k;
    }
}

/* ---- reads: the current bytes [a, a+n); tmp receives a span that crosses pages ---- */
static NOINLINE const uint8_t *rd_slow(Ctx *c, uint64_t a, uint32_t n, uint8_t *tmp)
{
    uint64_t io = a - c->img_base;
    uint32_t o = (uint32_t)a & (PAGE - 1), done;
    if (io < c->img_bytes) {
        if (c->img_bytes - io < n) fail(c, ANIM_PASS_RANGE);
        return c->img + io;
    }
    if (o + n <= PAGE) return pg(c, a >> 12)->cur + o;
    for (done = 0; done < n;) {
        uint64_t x = a + done;
        uint32_t k;
        o = (uint32_t)x & (PAGE - 1);
        k = PAGE - o < n - done ? PAGE - o : n - done;
        memcpy(tmp + done, pg(c, x >> 12)->cur + o, k);
        done += k;
    }
    return tmp;
}

INLINE const uint8_t *rd(Ctx *c, uint64_t a, uint32_t n, uint8_t *tmp)
{
    Pg *p = c->tab[(a >> 12) & (TAB - 1)];
    uint32_t o = (uint32_t)a & (PAGE - 1);
    if (LIKELY(p->pn == a >> 12 && o + n <= PAGE)) return p->cur + o;
    return rd_slow(c, a, n, tmp);
}

/* a pointer only when the span sits in one page (or the image); NULL when it crosses pages (nothing is touched) */
INLINE const uint8_t *rd1(Ctx *c, uint64_t a, uint32_t n)
{
    Pg *p = c->tab[(a >> 12) & (TAB - 1)];
    uint32_t o = (uint32_t)a & (PAGE - 1);
    if (LIKELY(p->pn == a >> 12 && o + n <= PAGE)) return p->cur + o;
    if (o + n > PAGE && a - c->img_base >= c->img_bytes) return NULL;
    return rd_slow(c, a, n, NULL);
}

INLINE uint64_t rd64(Ctx *c, uint64_t a) { uint8_t t[8]; return ld64(rd(c, a, 8, t)); }
INLINE uint32_t rd32(Ctx *c, uint64_t a) { uint8_t t[4]; return ld32(rd(c, a, 4, t)); }
INLINE uint32_t rd16(Ctx *c, uint64_t a) { uint8_t t[2]; return ld16(rd(c, a, 2, t)); }
INLINE uint32_t rd8(Ctx *c, uint64_t a) { uint8_t t[1]; return *rd(c, a, 1, t); }
INLINE float rdf(Ctx *c, uint64_t a) { uint8_t t[4]; return ldf(rd(c, a, 4, t)); }

/* a library cell or method table word: in the image as a rule */
INLINE uint64_t rimg64(Ctx *c, uint64_t a)
{
    uint64_t o = a - c->img_base;
    if (LIKELY(o < c->img_bytes && c->img_bytes - o >= 8)) return ld64(c->img + o);
    return rd64(c, a);
}

/* host bytes of an image span, or NULL when it is not all in the image */
INLINE const uint8_t *img_span(Ctx *c, uint64_t a, uint64_t n)
{
    uint64_t o = a - c->img_base;
    if (o < c->img_bytes && c->img_bytes - o >= n) return c->img + o;
    return NULL;
}

/* ---- writes ---- */
static NOINLINE void wr_slow(Ctx *c, uint64_t a, const void *src, uint32_t n)
{
    const uint8_t *s = (const uint8_t *)src;
    while (n) {
        uint32_t o = (uint32_t)a & (PAGE - 1), k = PAGE - o < n ? PAGE - o : n;
        Pg *p = pg(c, a >> 12);
        if (!p->bits) pg_private_z(c, p, o, k);
        if (s) { memcpy(p->cur + o, s, k); s += k; }
        else memset(p->cur + o, 0, k);
        markbits(p->bits, o, k);
        a += k; n -= k;
    }
}

INLINE void wr(Ctx *c, uint64_t a, const void *src, uint32_t n)
{
    Pg *p = c->tab[(a >> 12) & (TAB - 1)];
    uint32_t o = (uint32_t)a & (PAGE - 1);
    if (LIKELY(p->pn == a >> 12 && p->bits && o + n <= PAGE)) {
        memcpy(p->cur + o, src, n);
        markbits(p->bits, o, n);
        return;
    }
    wr_slow(c, a, src, n);
}

INLINE void wr32(Ctx *c, uint64_t a, uint32_t v) { wr(c, a, &v, 4); }
INLINE void wr16(Ctx *c, uint64_t a, uint32_t v) { uint16_t x = (uint16_t)v; wr(c, a, &x, 2); }
INLINE void wr8(Ctx *c, uint64_t a, uint32_t v) { uint8_t x = (uint8_t)v; wr(c, a, &x, 1); }
INLINE void wr64(Ctx *c, uint64_t a, uint64_t v) { wr(c, a, &v, 8); }

static NOINLINE Pg *pgw_slow(Ctx *c, uint64_t a, uint32_t n)
{
    Pg *p;
    if (((uint32_t)a & (PAGE - 1)) + n > PAGE) return NULL;
    p = pg(c, a >> 12);
    if (!p->bits) pg_private(c, p);
    return p;
}

/* the private page holding all of [a, a+n) (edit at cur + offset, mark in bits); NULL when the span crosses pages */
INLINE Pg *pgw(Ctx *c, uint64_t a, uint32_t n)
{
    Pg *p = c->tab[(a >> 12) & (TAB - 1)];
    if (LIKELY(p->pn == a >> 12 && p->bits && ((uint32_t)a & (PAGE - 1)) + n <= PAGE)) return p;
    return pgw_slow(c, a, n);
}

INLINE int overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a < b + bn && b < a + an; }

/* ---- float admission (Appendices A and B, normalization) ---- */
INLINE int okf(float x)
{
    uint32_t a = fbits(x) & 0x7fffffffu;
    return a == 0 || a - 0x01000000u < 0x7e800000u;
}
#define CHK(x) do { if (UNLIKELY(!okf(x))) fail(c, ANIM_PASS_VALUE); } while (0)

#if HAVE_FUSED
INLINE float addc(Ctx *c, float a, float b) { float r = a + b; CHK(r); return r; }
INLINE float subc(Ctx *c, float a, float b) { float r = a - b; CHK(r); return r; }
INLINE float mulc(Ctx *c, float a, float b)
{
    float r = a * b;
    if (UNLIKELY(!okf(r) || (r == 0 && a != 0 && b != 0))) fail(c, ANIM_PASS_VALUE);
    return r;
}
INLINE float divc(Ctx *c, float a, float b)
{
    float r;
    if (UNLIKELY(b == 0)) fail(c, ANIM_PASS_VALUE);
    r = a / b;
    if (UNLIKELY(!okf(r) || (r == 0 && a != 0))) fail(c, ANIM_PASS_VALUE);
    return r;
}
INLINE float fmac(Ctx *c, float a, float b, float d)
{
    float r = __builtin_fmaf(a, b, d);
    if (UNLIKELY(!okf(r))) fail(c, ANIM_PASS_VALUE);
    if (UNLIKELY(r == 0) && (double)a * (double)b + (double)d != 0) fail(c, ANIM_PASS_VALUE);
    return r;
}
INLINE int32_t trunc32(Ctx *c, float x)
{
    if (UNLIKELY(!(__builtin_fabsf(x) < 2147483648.0f))) fail(c, ANIM_PASS_VALUE);
    return (int32_t)x;
}
INLINE int32_t floor32(Ctx *c, float x)
{
    int32_t i;
    if (UNLIKELY(!(__builtin_fabsf(x) < 2147483648.0f))) fail(c, ANIM_PASS_VALUE);
    i = (int32_t)x;
    if ((float)i > x) i--;
    return i;
}

/* ---- Appendix A: one bone's curves ---- */
/* Admission checks gathered four values at a time and looked at once, at the end of the bone: a value that fails
   declines the pass, so nothing computed after it is kept. mn: the least (abs bits - 1), mx: the greatest abs bits */
typedef struct Acc { __m128i mn, mx; } Acc;
INLINE void acc4(Acc *k, __m128 v)
{
    __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
    k->mn = _mm_min_epu32(k->mn, _mm_sub_epi32(a, _mm_set1_epi32(1)));
    k->mx = _mm_max_epu32(k->mx, a);
}
INLINE __m128 pack4(float a, float b, float d, float e)
{
    return _mm_movelh_ps(_mm_unpacklo_ps(_mm_set_ss(a), _mm_set_ss(b)), _mm_unpacklo_ps(_mm_set_ss(d), _mm_set_ss(e)));
}
INLINE int acc_bad(const Acc *k)
{
    __m128i lo = _mm_set1_epi32(0x00ffffff), hi = _mm_set1_epi32(0x7f7fffff);
    return _mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi32(_mm_min_epu32(k->mn, lo), lo),
                                           _mm_cmpeq_epi32(_mm_max_epu32(k->mx, hi), hi))) != 0xffff;
}
/* a product and a quotient under the zero rules only (their values go to a gathered check) */
INLINE float mulz(Ctx *c, float a, float b)
{
    float r = a * b;
    if (UNLIKELY(r == 0) && a != 0 && b != 0) fail(c, ANIM_PASS_VALUE);
    return r;
}
INLINE float divz(Ctx *c, float a, float b)
{
    float r;
    if (UNLIKELY(b == 0)) fail(c, ANIM_PASS_VALUE);
    r = a / b;
    if (UNLIKELY(r == 0) && a != 0) fail(c, ANIM_PASS_VALUE);
    return r;
}
typedef struct CRef { const uint8_t *p; uint64_t a; } CRef;
INLINE uint32_t c32(Ctx *c, const CRef *r, uint32_t o) { return LIKELY(r->p != NULL) ? ld32(r->p + o) : rd32(c, r->a + o); }
INLINE uint32_t c16(Ctx *c, const CRef *r, uint32_t o) { return LIKELY(r->p != NULL) ? ld16(r->p + o) : rd16(c, r->a + o); }
INLINE uint64_t c64(Ctx *c, const CRef *r, uint32_t o) { return LIKELY(r->p != NULL) ? ld64(r->p + o) : rd64(c, r->a + o); }
INLINE float cf(Ctx *c, const CRef *r, uint32_t o) { return bitsf(c32(c, r, o)); }

/* the bone's written ranges: records [s1, e1), result [s2, e2); [lo, hi) spans both */
typedef struct Wr { uint64_t s1, e1, s2, e2, lo, hi; } Wr;
INLINE void chkrd(Ctx *c, const Wr *w, uint64_t a, uint64_t n)
{
    uint64_t e = a + n;
    if (UNLIKELY(a < w->hi && w->lo < e) && ((a < w->e1 && w->s1 < e) || (a < w->e2 && w->s2 < e)))
        fail(c, ANIM_PASS_ALIAS);
}

/* a table's function word at byte offset o; *inimg: both words came from the image */
static uint64_t table_word(Ctx *c, const Wr *w, uint64_t cell, uint32_t o, int *inimg)
{
    uint64_t t, f;
    const uint8_t *p = img_span(c, cell, 8);
    *inimg = 1;
    if (p) t = ld64(p); else { *inimg = 0; chkrd(c, w, cell, 8); t = rd64(c, cell); }
    p = img_span(c, t + o, 8);
    if (p) f = ld64(p); else { *inimg = 0; chkrd(c, w, t + o, 8); f = rd64(c, t + o); }
    return f;
}

static NOINLINE uint32_t search_kind(Ctx *c, const Wr *w, uint32_t slot)
{
    const AnimCurveLib *l = &c->lib->curves;
    int inimg;
    uint64_t f = table_word(c, w, l->search_table, 16 * slot, &inimg);
    uint32_t k = f == l->search_f32 ? 1 : f == l->search_s16 ? 2 : f == l->search_u8 ? 3 : 0;
    if (!k) fail(c, ANIM_PASS_VALUE);
    if (inimg) c->srch[slot] = (uint8_t)k;
    return k;
}

/* evaluator code: family (0 cubic, 1 linear, 2 step) * 4 + key kind (0 float, 1 u16, 2 u8) + 1 */
static NOINLINE uint32_t eval_kind(Ctx *c, const Wr *w, uint32_t tbl, uint32_t ktype)
{
    const AnimCurveLib *l = &c->lib->curves;
    int inimg;
    uint64_t cell = tbl == 0 ? l->cubic_table : tbl == 1 ? l->linear_table : l->step_table;
    uint64_t f = table_word(c, w, cell, 16 * ktype, &inimg);
    uint32_t k = f == l->cubic_f32 ? 1 : f == l->cubic_u16 ? 2 : f == l->cubic_u8 ? 3
               : f == l->linear_f32 ? 5 : f == l->linear_u16 ? 6 : f == l->linear_u8 ? 7
               : f == l->step_f32 ? 9 : f == l->step_u16 ? 10 : f == l->step_u8 ? 11 : 0;
    if (!k) fail(c, ANIM_PASS_VALUE);
    if (inimg) c->evl[tbl][ktype] = (uint8_t)k;
    return k;
}

/* linear / step key k (kind 0 float, 1 u16, 2 u8), CHECKED */
INLINE float lin_key(Ctx *c, const CRef *cr, uint64_t keys, const uint8_t *kp, uint32_t kind, int32_t k)
{
    if (kind == 0) { float v = kp ? ldf(kp + 4 * (uint32_t)k) : rdf(c, keys + 4ull * (uint32_t)k); CHK(v); return v; }
    else {
        float vs = cf(c, cr, 0x24), vo = cf(c, cr, 0x28);
        float code = kind == 1 ? (float)(kp ? ld16(kp + 2 * (uint32_t)k) : rd16(c, keys + 2ull * (uint32_t)k))
                               : (float)(kp ? kp[(uint32_t)k] : rd8(c, keys + (uint32_t)k));
        CHK(vs); CHK(vo);
        return fmac(c, code, vs, vo);
    }
}

#define ACC1(x) acc4(ak, _mm_set_ss(x))
#define ACC2(x, y) acc4(ak, _mm_unpacklo_ps(_mm_set_ss(x), _mm_set_ss(y)))
/* ak: the clip's gathered checks (the frame's own is the caller's); rpp: the record page in hand. The curve count */
INLINE uint32_t bone_curves(Ctx *c, uint64_t anim, const uint8_t *hp, uint64_t result, uint64_t cache, float frame,
                            Acc *ak, Pg **rpp)
{
    uint32_t n = hp ? hp[0x2e] : rd8(c, anim + 0x2e), i, minoff = ~0u, maxoff = 0, ro;
    uint64_t curves;
    const uint8_t *cvp;
    Pg *resp;
    Wr w;
    if (!n) return 0;
    curves = hp ? ld64(hp + 8) : rd64(c, anim + 8);
    w.s1 = cache; w.e1 = cache + 32ull * n; w.s2 = result; w.e2 = result + 48;
    if (w.e1 < w.s1 || w.e2 < w.s2 || curves + 0x30ull * n < curves) fail(c, ANIM_PASS_RANGE);
    w.lo = w.s1 < w.s2 ? w.s1 : w.s2; w.hi = w.e1 > w.e2 ? w.e1 : w.e2;
    /* (the header itself: the caller holds the whole header array against every result and record of the clip) */
    chkrd(c, &w, curves, 0x30ull * n);
    cvp = rd1(c, curves, 0x30 * n);
    resp = pgw(c, result, 48);          /* every curve stores a value there */
    ro = (uint32_t)result & (PAGE - 1);
    for (i = 0; i < n; i++) {
        uint64_t ra = cache + 32ull * i;
        CRef cr;
        uint8_t tmp[32];
        const uint8_t *r;       /* the record's current bytes */
        uint8_t *rw = NULL;     /* the record, editable (once something is stored) */
        const uint8_t *kp = NULL;
        Pg *rp;
        uint32_t rof = (uint32_t)ra & (PAGE - 1);
        int local;
        uint32_t flags, ctype, nk = 0, off, searched = 0, fill = 0, code;
        float start, end, fw, acc = 0.0f, f0, f1, v;
        uint64_t keys;
        int32_t idx, last;

        cr.a = curves + 0x30ull * i;
        cr.p = LIKELY(cvp != NULL) ? cvp + 0x30 * i : rd1(c, cr.a, 0x30);
        flags = c16(c, &cr, 0x10);
        if (i == 0 && (flags & 0x80)) fail(c, ANIM_PASS_VALUE);
        if (!(flags & 0x4000)) fail(c, ANIM_PASS_VALUE);
        ctype = (flags >> 4) & 15;
        if (ctype > 3) fail(c, ANIM_PASS_VALUE);
        off = c32(c, &cr, 0x14);
        if (off > 44) fail(c, ANIM_PASS_ALIAS);
        start = cf(c, &cr, 0x18); end = cf(c, &cr, 0x1c);

        /* the wrap */
        fw = frame;
        if (frame > end || frame < start) {
            int after = frame > end;
            float len = subc(c, end, start);
            float d = after ? subc(c, frame, start) : subc(c, start, frame);
            float q = divc(c, d, len);
            int32_t p = trunc32(c, q);
            float pf = (float)p;
            float rem = fmac(c, -len, pf, d);
            uint32_t m = after ? (flags >> 12) & 3 : (flags >> 8) & 3;
            if (m == 0) fw = after ? end : start;
            else if (m == 2) {
                float fa = addc(c, start, rem), fb = subc(c, end, rem);
                fw = (p & 1) ? fb : fa;
            } else {
                if (m == 3) {
                    float delta = cf(c, &cr, 0x2c), k;
                    CHK(delta);
                    k = after ? pf : (float)(int32_t)(-p - 1);
                    acc = addc(c, mulc(c, delta, k), 0.0f);
                }
                fw = after ? addc(c, start, rem) : subc(c, end, rem);
            }
        }

        /* the record */
        local = 0;
        if (LIKELY(rof + 32 <= PAGE)) {
            rp = *rpp;
            if (UNLIKELY(rp->pn != ra >> 12)) *rpp = rp = pg(c, ra >> 12);
            r = rp->cur + rof;
        }
        else { rp = NULL; local = 1; memset(tmp, 0, 32); memcpy(tmp, rd(c, ra, 29, tmp), 29); r = rw = tmp; }
#define NEEDW() do { if (!rw) { if (!rp->bits) pg_private(c, rp); rw = rp->cur + rof; r = rw; } } while (0)

        f1 = ldf(r + 4);
        acc4(ak, pack4(start, end, f1, 0.0f));
        {
            int current = 0;
            if (f1 > fw) { f0 = ldf(r); CHK(f0); current = fw >= f0; }
            if (!current) {
                float nf0, nf1;
                int32_t nidx;
                uint32_t nvalid = 0;
                searched = 1;
                if (ctype == 2) {
                    float t = subc(c, fw, start);
                    int32_t j = trunc32(c, t);
                    float s = addc(c, start, (float)j);
                    nidx = j; nf0 = s; nf1 = addc(c, s, 1.0f);
                } else {
                    uint32_t slot = (flags & 3) + 3 * ((flags >> 10) & 1);
                    uint32_t sk = c->srch[slot];
                    uint64_t fr;
                    if (UNLIKELY(!sk)) sk = search_kind(c, &w, slot);
                    nk = c16(c, &cr, 0x12);
                    fr = c64(c, &cr, 0);
                    if (nk == 0) fail(c, ANIM_PASS_VALUE);
                    last = (int32_t)nk - 1;
                    if (sk == 1) {
#define FE(k) (fp ? ldf(fp + 4 * (uint32_t)(k)) : rdf(c, fr + 4ull * (uint32_t)(k)))
                        float Fl, F0;
                        const uint8_t *fp;
                        chkrd(c, &w, fr, 4ull * (nk + 1));
                        fp = rd1(c, fr, 4 * (nk + 1));
                        Fl = FE(last);
                        if (fw >= Fl) { ACC1(Fl); nidx = last; nf0 = Fl; nf1 = addc(c, Fl, 1.0f); goto found; }
                        F0 = FE(0); ACC2(Fl, F0);
                        if (r[0x1c] == 1) {
                            int32_t k = (int32_t)ld32(r + 8);
                            float Fi;
                            if (k < 0 || k > (int32_t)nk) fail(c, ANIM_PASS_VALUE);
                            Fi = FE(k); CHK(Fi);
                            if (Fi >= fw) {
                                if (k - 1 >= 0) {
                                    float Fm = FE(k - 1); CHK(Fm);
                                    if (fw >= Fm) { nf1 = ldf(r); nidx = k - 1; nf0 = Fm; goto found; }
                                }
                            } else if (k < last) {
                                float Fp = FE(k + 2); CHK(Fp);
                                if (!(Fp <= fw)) { nf0 = ldf(r + 4); nidx = k + 1; nf1 = Fp; goto found; }
                            }
                        }
                        {
                            float s1 = fw - F0, num = mulz(c, s1, (float)nk);
                            float den = Fl - F0, qq = divz(c, num, den);
                            int32_t e, k;
                            acc4(ak, pack4(s1, num, den, qq));
                            e = trunc32(c, qq);
                            if (e >= (int32_t)nk) {
                                float en = cf(c, &cr, 0x1c); CHK(en);
                                nidx = last; nf0 = en; nf1 = addc(c, en, 1.0f); goto found;
                            }
                            if (e < 0) fail(c, ANIM_PASS_VALUE);
                            k = e;
                            {   /* F(k) and F(k + 1) stay in hand: each goes to the gathered check when it is read */
                                float Fk = FE(k), Fh;
                                ACC1(Fk);
                                if (fw >= Fk) {
                                    for (;;) {
                                        if (k + 1 > last) fail(c, ANIM_PASS_VALUE);
                                        Fh = FE(k + 1); ACC1(Fh);
                                        if (Fh <= fw) { k++; Fk = Fh; } else break;
                                    }
                                } else {
                                    do {
                                        if (k == 0) fail(c, ANIM_PASS_VALUE);
                                        k--;
                                        Fh = Fk;
                                        Fk = FE(k); ACC1(Fk);
                                    } while (fw < Fk);
                                }
                                nidx = k; nf0 = Fk; nf1 = Fh;
                            }
                        }
#undef FE
                    } else {
                        int is16 = sk == 2;
#define EI(k) (is16 ? (int32_t)(int16_t)(fp ? ld16(fp + 2 * (uint32_t)(k)) : rd16(c, fr + 2ull * (uint32_t)(k))) \
                    : (int32_t)(fp ? fp[(uint32_t)(k)] : rd8(c, fr + (uint32_t)(k))))
#define LE(a, b) (is16 ? (a) <= (b) : (uint32_t)(a) <= (uint32_t)(b))
#define FR(x) (is16 ? (float)(x) / 32.0f : (float)(x))
                        float x = is16 ? mulc(c, fw, 32.0f) : fw;
                        int32_t wv = floor32(c, x), el, e0;
                        const uint8_t *fp;
                        chkrd(c, &w, fr, (is16 ? 2ull : 1ull) * (nk + 1));
                        fp = rd1(c, fr, (is16 ? 2u : 1u) * (nk + 1));
                        el = EI(last);
                        if (LE(el, wv)) { nidx = last; nf0 = FR(el); nf1 = addc(c, nf0, 1.0f); goto found; }
                        if (r[0x1c] == 1) {
                            int32_t k = (int32_t)ld32(r + 8), ek;
                            if (k < 0 || k > (int32_t)nk) fail(c, ANIM_PASS_VALUE);
                            ek = EI(k);
                            if (ek == wv || !LE(ek, wv)) {
                                if (k - 1 >= 0) {
                                    int32_t em = EI(k - 1);
                                    if (LE(em, wv)) { nf1 = ldf(r); nidx = k - 1; nf0 = FR(em); goto found; }
                                }
                            } else if (k < last) {
                                int32_t ep = EI(k + 2);
                                if (!LE(ep, wv)) { nf0 = ldf(r + 4); nidx = k + 1; nf1 = FR(ep); goto found; }
                            }
                        }
                        e0 = EI(0);
                        {
                            int32_t num = (int32_t)(((uint32_t)wv - (uint32_t)e0) * nk);
                            int32_t den = (int32_t)((uint32_t)el - (uint32_t)e0);
                            int32_t e = den == 0 ? 0 : (den == -1 ? (int32_t)(0u - (uint32_t)num) : num / den), k, ek;
                            if (e >= (int32_t)nk) {
                                float en = cf(c, &cr, 0x1c); CHK(en);
                                nidx = last; nf0 = en; nf1 = addc(c, en, 1.0f); goto found;
                            }
                            if (e < 0) fail(c, ANIM_PASS_VALUE);
                            k = e;
                            ek = EI(k);
                            if (LE(ek, wv)) {
                                while (k + 1 <= last) {
                                    int32_t en = EI(k + 1);
                                    if (LE(en, wv)) k++; else break;
                                }
                            } else {
                                do {
                                    if (k == 0) fail(c, ANIM_PASS_VALUE);
                                    k--;
                                    ek = EI(k);
                                } while (!LE(ek, wv));
                            }
                            nidx = k;
                            ek = EI(k); nf0 = FR(ek);
                            ek = EI(k + 1); nf1 = FR(ek);
                        }
#undef EI
#undef LE
#undef FR
                    }
                }
            found:
                NEEDW();
                stf(rw, nf0); stf(rw + 4, nf1); st32(rw + 8, (uint32_t)nidx); rw[0x1c] = (uint8_t)nvalid;
            }
        }

        /* the value */
        if (ctype == 2) code = 5;
        else {
            uint32_t tbl = ctype == 3 ? 2 : ctype, kt = (flags >> 2) & 3;
            code = c->evl[tbl][kt];
            if (UNLIKELY(!code)) code = eval_kind(c, &w, tbl, kt);
        }
        code -= 1;
        {
            uint32_t fam = code >> 2, kind = code & 3;
            if (fam == 0) {
                float len, A0, A1, A2, A3, t, B, C;
                f0 = ldf(r); f1 = ldf(r + 4);
                CHK(f0); CHK(f1);
                len = subc(c, f1, f0);
                if (r[0x1c]) {
                    A0 = ldf(r + 0x0c); A1 = ldf(r + 0x10); A2 = ldf(r + 0x14); A3 = ldf(r + 0x18);
                    CHK(A0); CHK(A1); CHK(A2); CHK(A3);
                } else {
                    float val0, val1, sl0, sl1, dv;
                    uint64_t ksz;
                    nk = c16(c, &cr, 0x12);
                    idx = (int32_t)ld32(r + 8); last = (int32_t)nk - 1;
                    if (idx < 0 || idx > last) fail(c, ANIM_PASS_VALUE);
                    keys = c64(c, &cr, 8);
                    ksz = kind == 0 ? 8ull * nk : kind == 1 ? 8 + 4ull * nk : 8 + 2ull * nk;
                    chkrd(c, &w, keys, ksz);
                    kp = rd1(c, keys, (uint32_t)ksz);
                    if (kind == 0) {
                        uint64_t ka = keys + 8ull * (uint32_t)idx;
                        const uint8_t *kq = kp ? kp + 8 * (uint32_t)idx : NULL;
                        val0 = kq ? ldf(kq) : rdf(c, ka); CHK(val0);
                        if (idx == last) { v = val0; goto value; }
                        if (kq) { sl0 = ldf(kq + 4); val1 = ldf(kq + 8); sl1 = ldf(kq + 12); }
                        else { sl0 = rdf(c, ka + 4); val1 = rdf(c, ka + 8); sl1 = rdf(c, ka + 12); }
                        CHK(sl0); CHK(val1); CHK(sl1);
                    } else {
                        float vs = cf(c, &cr, 0x24), vo = cf(c, &cr, 0x28), ss, so;
                        uint32_t st = kind == 1 ? 4 : 2;
                        uint64_t ka = keys + 8 + (uint64_t)st * (uint32_t)idx;
                        const uint8_t *kq = kp ? kp + 8 + st * (uint32_t)idx : NULL;
#define KC(o) (kind == 1 ? (float)(kq ? ld16(kq + (o)) : rd16(c, ka + (o))) : (float)(kq ? kq[o] : rd8(c, ka + (o))))
                        CHK(vs); CHK(vo);
                        val0 = fmac(c, KC(0), vs, vo);
                        if (idx == last) { v = val0; goto value; }
                        if (kp) { ss = ldf(kp); so = ldf(kp + 4); } else { ss = rdf(c, keys); so = rdf(c, keys + 4); }
                        CHK(ss); CHK(so);
                        sl0 = fmac(c, KC(st / 2), ss, so);
                        val1 = fmac(c, KC(st), vs, vo);
                        sl1 = fmac(c, KC(st + st / 2), ss, so);
#undef KC
                    }
                    dv = subc(c, val1, val0);
                    A3 = fmac(c, dv, -2.0f, mulc(c, len, addc(c, sl0, sl1)));
                    A2 = fmac(c, dv, 3.0f, -mulc(c, len, fmac(c, sl0, 2.0f, sl1)));
                    A1 = mulc(c, len, sl0);
                    A0 = val0;
                    NEEDW();
                    rw[0x1c] = 1;
                    stf(rw + 0x0c, A0); stf(rw + 0x10, A1); stf(rw + 0x14, A2); stf(rw + 0x18, A3);
                    fill = 16;
                }
                t = divc(c, subc(c, fw, f0), len);
                B = fmac(c, A3, t, A2);
                C = fmac(c, A1, t, A0);
                v = fmac(c, mulc(c, t, B), t, C);
            } else if (fam == 1) {
                float g, h, k2 = 0.0f;   /* g, h and the next key k2 go to the gathered check below */
                if (r[0x1c]) { g = ldf(r + 0x0c); h = ldf(r + 0x10); }
                else {
                    nk = c16(c, &cr, 0x12);
                    idx = (int32_t)ld32(r + 8); last = (int32_t)nk - 1;
                    if (idx < 0 || idx > last) fail(c, ANIM_PASS_VALUE);
                    keys = c64(c, &cr, 8);
                    chkrd(c, &w, keys, (kind == 0 ? 4ull : kind == 1 ? 2ull : 1ull) * nk);
                    kp = rd1(c, keys, (kind == 0 ? 4u : kind == 1 ? 2u : 1u) * nk);
                    if (kind == 0) {
                        g = kp ? ldf(kp + 4 * (uint32_t)idx) : rdf(c, keys + 4ull * (uint32_t)idx);
                        if (idx == last) { ACC1(g); v = g; goto value; }
                        k2 = kp ? ldf(kp + 4 * (uint32_t)idx + 4) : rdf(c, keys + 4ull * (uint32_t)idx + 4);
                    } else {
                        g = lin_key(c, &cr, keys, kp, kind, idx);
                        if (idx == last) { v = g; goto value; }
                        k2 = lin_key(c, &cr, keys, kp, kind, idx + 1);
                    }
                    h = k2 - g;
                    NEEDW();
                    stf(rw + 0x0c, g); stf(rw + 0x10, h); rw[0x1c] = 1;
                    fill = 8;
                }
                f0 = ldf(r); f1 = ldf(r + 4);
                {
                    float d1 = fw - f0, m = mulz(c, h, d1), d2 = f1 - f0, qv = divz(c, m, d2);
                    v = g + qv;
                    acc4(ak, pack4(d1, m, d2, qv));
                    acc4(ak, pack4(f0, f1, v, g));
                    ACC2(h, k2);
                }
            } else {
                if (r[0x1c]) { v = ldf(r + 0x0c); CHK(v); }
                else {
                    nk = c16(c, &cr, 0x12);
                    idx = (int32_t)ld32(r + 8); last = (int32_t)nk - 1;
                    if (idx < 0 || idx > last) fail(c, ANIM_PASS_VALUE);
                    keys = c64(c, &cr, 8);
                    chkrd(c, &w, keys, (kind == 0 ? 4ull : kind == 1 ? 2ull : 1ull) * nk);
                    kp = rd1(c, keys, (kind == 0 ? 4u : kind == 1 ? 2u : 1u) * nk);
                    v = lin_key(c, &cr, keys, kp, kind, idx);
                    NEEDW();
                    stf(rw + 0x0c, v); rw[0x1c] = 1;
                    fill = 4;
                }
            }
        }
    value:
        v = v + acc; ACC1(v);
        if (searched | fill) {
            if (LIKELY(!local))
                markmask(rp->bits, rof, (searched ? 0x10000fffu : 0u) | (fill ? (((1u << fill) - 1) << 12) | 0x10000000u : 0u));
            else {
                if (searched) wr_slow(c, ra, rw, 12);
                if (fill) wr_slow(c, ra + 0x0c, rw + 0x0c, fill);
                wr_slow(c, ra + 0x1c, rw + 0x1c, 1);
            }
        }
        if (LIKELY(resp != NULL)) { stf(resp->cur + ro + off, v); markmask(resp->bits, ro + off, 0xfu); }
        else wr32(c, result + off, fbits(v));
        if (off < minoff) minoff = off;
        if (off > maxoff) maxoff = off;
#undef NEEDW
    }
    if (overlap(result + minoff, (uint64_t)maxoff + 4 - minoff, cache, 32ull * n)) fail(c, ANIM_PASS_ALIAS);
    return n;
}
#undef ACC1
#undef ACC2
#endif /* HAVE_FUSED */

/* ---- sampling a clip ---- */
static void sample_clip(Ctx *c, uint64_t clip)
{
    float cur = rdf(c, rd64(c, clip + 8)), last = rdf(c, clip + 64);
    uint32_t sel, count, k, nextj = 0;
    uint64_t tbl, bw, hdrs = 0, results = 0, cache = 0, sum = 0;
    const uint8_t *bwp, *hp = NULL;
    int have = 0;
#if HAVE_FUSED
    Acc ak;
    Pg *rpg = &c->dummy;
    uint32_t ncv = 0;       /* curves evaluated */
    ak.mn = _mm_set1_epi32(-1); ak.mx = _mm_setzero_si128();
#endif
    if (cur != cur || last != last) fail(c, ANIM_PASS_VALUE);
    if (c->fz && (((fbits(cur) & 0x7fffffffu) - 1u < 0x007fffffu) || ((fbits(last) & 0x7fffffffu) - 1u < 0x007fffffu)))
        fail(c, ANIM_PASS_VALUE);
    if (cur == last) return;
    sel = rd32(c, clip + 124);
    tbl = rimg64(c, c->lib->sample_table_cell);
    if (rimg64(c, tbl + 16 * (sel & 3)) != c->lib->sample_cached) fail(c, ANIM_PASS_CALLBACK);
    count = rd16(c, clip + 100);
    bw = count ? rd64(c, clip + 88) : 0;
    bwp = count ? rd1(c, bw, 4 * count) : NULL;
    for (k = 0; k < count; k++) {
        uint32_t b = LIKELY(bwp != NULL) ? ld32(bwp + 4 * k) : rd32(c, bw + 4ull * k);
        if (b & 0x40000000u) continue;
        if (!have) {
            int32_t cap = (int32_t)rd32(c, clip + 56), used = (int32_t)rd32(c, clip + 60);
            if (!(used >= 1 && used <= cap)) fail(c, ANIM_PASS_CALLBACK);
            hdrs = rd64(c, clip + 112); results = rd64(c, clip + 72); cache = rd64(c, clip + 48);
            hp = rd1(c, hdrs, 56 * count);     /* one page: the bone's header is on it */
            have = 1;
        }
        if (LIKELY(hp != NULL)) for (; nextj < k; nextj++) sum += hp[56 * nextj + 46];
        else for (; nextj < k; nextj++) sum += rd8(c, hdrs + 56ull * nextj + 46);
#if HAVE_FUSED
        ncv += bone_curves(c, hdrs + 56ull * k, hp ? hp + 56 * k : NULL, results + 48ull * k, cache + 32 * sum, cur,
                           &ak, &rpg);
#else
        if (rd8(c, hdrs + 56ull * k + 46)) fail(c, ANIM_PASS_BUILD);
#endif
    }
#if HAVE_FUSED
    if (ncv) {    /* the frame, with every value the curves sent to the gathered check */
        acc4(&ak, _mm_set_ss(cur));
        if (UNLIKELY(acc_bad(&ak))) fail(c, ANIM_PASS_VALUE);
    }
#endif
    if (have) {   /* the arrays read in bulk must lie apart from the results and records written */
        uint64_t rn = 48ull * count, cn = 32 * sum + 32 * 255;
        if (overlap(results, rn, hdrs, 56ull * count) || overlap(results, rn, bw, 4ull * count)
            || overlap(cache, cn, hdrs, 56ull * count) || overlap(cache, cn, bw, 4ull * count))
            fail(c, ANIM_PASS_ALIAS);
    }
    wr32(c, clip + 64, rd32(c, rd64(c, clip + 8)));
}

/* ---- Appendix B computed here: rotation rows and additive blends, several lanes at a time ----
   Each fast routine answers only when every CHECKED value of the appendix is plainly acceptable (and writes nothing
   otherwise); the caller then hands the bone to the supplied operation, which decides the rare cases exactly. */
#if HAVE_FUSED
#define SHF(v, a, b, d, e) _mm_shuffle_ps(v, v, _MM_SHUFFLE(e, d, b, a))
#define M012 _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1))
INLINE __m128i abs4(__m128 v) { return _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff)); }
INLINE __m256i abs8(__m256 v) { return _mm256_and_si256(_mm256_castps_si256(v), _mm256_set1_epi32(0x7fffffff)); }
/* every lane: zero, or bits at least lo (a = abs bits) */
INLINE int ge_or_zero4(__m128i a, uint32_t lo)
{
    __m128i k = _mm_set1_epi32((int)(lo - 1)), x = _mm_sub_epi32(a, _mm_set1_epi32(1));
    return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_min_epu32(x, k), k)) == 0xffff;
}
/* every lane: zero, or bits in lo .. hi */
INLINE int zero_or_in4(__m128i a, uint32_t lo, uint32_t hi)
{
    __m128i k = _mm_set1_epi32((int)(hi - lo));
    __m128i in = _mm_cmpeq_epi32(_mm_max_epu32(_mm_sub_epi32(a, _mm_set1_epi32((int)lo)), k), k);
    return _mm_movemask_ps(_mm_castsi128_ps(_mm_or_si128(in, _mm_cmpeq_epi32(a, _mm_setzero_si128())))) == 0xf;
}
INLINE int le4(__m128i a, uint32_t hi)
{
    __m128i k = _mm_set1_epi32((int)hi);
    return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_max_epu32(a, k), k)) == 0xffff;
}
/* running "no lane is nonzero below 2^-125": the minimum of (abs bits - 1) stays at or above 0x00ffffff */
#define TINY8(acc, v) acc = _mm256_min_epu32(acc, _mm256_sub_epi32(abs8(v), _mm256_set1_epi32(1)))
INLINE int tiny_ok8(__m256i acc)
{
    __m256i k = _mm256_set1_epi32(0x00ffffff);
    return _mm256_movemask_epi8(_mm256_cmpeq_epi32(_mm256_min_epu32(acc, k), k)) == -1;
}
INLINE int finite_ok8(__m256i amax)
{
    __m256i k = _mm256_set1_epi32(0x7f7fffff);
    return _mm256_movemask_epi8(_mm256_cmpeq_epi32(_mm256_max_epu32(amax, k), k)) == -1;
}

typedef struct RotK { __m256 k0, k1, k2, k3, k4; } RotK;   /* sine coefficients in the low half, cosine in the high */
static int rot_setup(RotK *k, const uint8_t *sc, const uint8_t *cc)
{
    int i;
    for (i = 0; i < 5; i++) if (!okf(ldf(sc + 4 * i)) || !okf(ldf(cc + 4 * i))) return 0;
    k->k0 = _mm256_set_m128(_mm_set1_ps(ldf(cc)), _mm_set1_ps(ldf(sc)));
    k->k1 = _mm256_set_m128(_mm_set1_ps(ldf(cc + 4)), _mm_set1_ps(ldf(sc + 4)));
    k->k2 = _mm256_set_m128(_mm_set1_ps(ldf(cc + 8)), _mm_set1_ps(ldf(sc + 8)));
    k->k3 = _mm256_set_m128(_mm_set1_ps(ldf(cc + 12)), _mm_set1_ps(ldf(sc + 12)));
    k->k4 = _mm256_set_m128(_mm_set1_ps(ldf(cc + 16)), _mm_set1_ps(ldf(sc + 16)));
    return 1;
}

/* Appendix B 4.2, 4.3: rows from three angles (res: 44 readable bytes) */
INLINE int rows_angle_fast(const uint8_t *res, uint8_t *out, const RotK *k)
{
    const __m128 sign = _mm_set1_ps(-0.0f), z = _mm_setzero_ps();
    const __m128 PI = _mm_set1_ps(bitsf(0x40490fdbu)), HALFPI = _mm_set1_ps(bitsf(0x3fc90fdbu));
    __m128 A = _mm_movelh_ps(_mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)(const void *)(res + 0x20))),
                             _mm_load_ss((const float *)(const void *)(res + 0x28)));
    __m128 t = _mm_mul_ps(A, _mm_set1_ps(bitsf(0x3e22f983u)));
    __m128 m = _mm_round_ps(t, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    __m128 r = _mm_fnmadd_ps(_mm_set1_ps(bitsf(0x40c90fdbu)), m, A);
    __m128 f1 = _mm_sub_ps(PI, r), fo1 = _mm_cmpgt_ps(r, HALFPI), f2, fo2, q, s, cv, P1, V, W, X1, Y1, X2, Y2, s0, c0;
    __m256 q8, u;
    __m256i cm;
    r = _mm_blendv_ps(r, f1, fo1);
    f2 = _mm_sub_ps(_mm_xor_ps(PI, sign), r);
    fo2 = _mm_cmplt_ps(r, _mm_xor_ps(HALFPI, sign));
    r = _mm_blendv_ps(r, f2, fo2);
    q = _mm_mul_ps(r, r);
    q8 = _mm256_set_m128(q, q);
#define CHAIN(acc, v) acc = _mm256_max_epu32(acc, _mm256_sub_epi32(abs8(v), _mm256_set1_epi32(0x01000000)))
    u = _mm256_fnmadd_ps(q8, k->k0, k->k1);
    cm = _mm256_sub_epi32(abs8(u), _mm256_set1_epi32(0x01000000));
    u = _mm256_fmsub_ps(q8, u, k->k2); CHAIN(cm, u);
    u = _mm256_fmadd_ps(q8, u, k->k3); CHAIN(cm, u);
    u = _mm256_fmsub_ps(q8, u, k->k4); CHAIN(cm, u);
    u = _mm256_fmadd_ps(q8, u, _mm256_set1_ps(1.0f)); CHAIN(cm, u);
#undef CHAIN
    s = _mm_mul_ps(r, _mm256_castps256_ps128(u));
    cv = _mm_xor_ps(_mm256_extractf128_ps(u, 1), _mm_and_ps(_mm_or_ps(fo1, fo2), sign));
    {
        __m256i kk = _mm256_set1_epi32(0x7e7fffff);
        __m128i as = abs4(s), ac = abs4(cv);
        __m128i cr = _mm_sub_epi32(ac, _mm_set1_epi32(0x2f800000)), ck = _mm_set1_epi32(0x20000000);
        if (UNLIKELY(_mm256_movemask_epi8(_mm256_cmpeq_epi32(_mm256_max_epu32(cm, kk), kk)) != -1)) return 0;
        if (UNLIKELY(!ge_or_zero4(abs4(A), 0x21800000u))) return 0;                 /* angles: 0 or >= 2^-60 */
        if (UNLIKELY(!ge_or_zero4(as, 0x2f800000u) || !le4(as, 0x4f800000u))) return 0;   /* sines: 0 or 2^-32..2^32 */
        if (UNLIKELY(_mm_movemask_epi8(_mm_cmpeq_epi32(_mm_max_epu32(cr, ck), ck)) != 0xffff)) return 0;
        if (UNLIKELY(_mm_movemask_ps(_mm_and_ps(_mm_cmpeq_ps(s, z), _mm_cmpneq_ps(r, z))))) return 0;
    }
    {
        __m128 th = _mm_unpackhi_ps(cv, s);                       /* c2 s2 . . */
        __m128 c1 = _mm_insert_ps(z, cv, (1 << 6) | 0xe);         /* c1 0 0 0 */
        __m128 ns1 = _mm_insert_ps(z, _mm_xor_ps(s, sign), (1 << 6) | 0xe);   /* -s1 0 0 0 */
        P1 = _mm_mul_ps(_mm_shuffle_ps(cv, s, _MM_SHUFFLE(1, 1, 1, 1)), _mm_movelh_ps(th, th));
        V = _mm_shuffle_ps(P1, c1, _MM_SHUFFLE(1, 0, 3, 2));      /* s1c2 s1s2 c1 0 */
        W = _mm_castsi128_ps(_mm_move_epi64(_mm_castps_si128(SHF(th, 1, 0, 1, 0))));   /* s2 c2 0 0 */
        s0 = SHF(s, 0, 0, 0, 0); c0 = SHF(cv, 0, 0, 0, 0);
        X1 = _mm_mul_ps(V, s0); Y1 = _mm_mul_ps(W, c0);
        X2 = _mm_mul_ps(V, c0); Y2 = _mm_mul_ps(W, s0);
        _mm_storeu_ps((float *)(void *)out, _mm_movelh_ps(P1, ns1));
        _mm_storeu_ps((float *)(void *)(out + 16),
                      _mm_add_ps(X1, _mm_xor_ps(Y1, _mm_castsi128_ps(_mm_set_epi32(0, 0, 0, (int)0x80000000u)))));
        _mm_storeu_ps((float *)(void *)(out + 32),
                      _mm_add_ps(X2, _mm_xor_ps(Y2, _mm_castsi128_ps(_mm_set_epi32(0, 0, (int)0x80000000u, 0)))));
    }
    return 1;
}

/* Appendix B 4.1: rows from a quaternion (res: 48 readable bytes) */
INLINE int rows_quat_fast(const uint8_t *res, uint8_t *out)
{
    __m128 v = _mm_loadu_ps((const float *)(const void *)(res + 0x20));
    __m128i a = abs4(v);
    __m128 sq, A, Wq, S, D, P, M;
    if (UNLIKELY(!zero_or_in4(a, 0x26800000u, 0x58800000u))) return 0;   /* 0 or 2^-50..2^50 */
    sq = _mm_mul_ps(v, v); sq = _mm_add_ps(sq, sq);                         /* XX YY ZZ . */
    A = _mm_mul_ps(SHF(v, 1, 2, 0, 3), v); A = _mm_add_ps(A, A);            /* YX ZY XZ . */
    Wq = _mm_mul_ps(SHF(v, 2, 0, 1, 3), SHF(v, 3, 3, 3, 3)); Wq = _mm_add_ps(Wq, Wq);   /* ZQ XQ YQ . */
    S = _mm_add_ps(SHF(sq, 2, 2, 1, 3), SHF(sq, 1, 0, 0, 3));
    D = _mm_sub_ps(_mm_set1_ps(1.0f), S);
    P = _mm_add_ps(A, Wq);
    M = _mm_and_ps(_mm_sub_ps(A, Wq), M012);
    _mm_storeu_ps((float *)(void *)out,                                      /* D0 P0 M2 0 */
                  _mm_shuffle_ps(_mm_unpacklo_ps(D, P), M, _MM_SHUFFLE(3, 2, 1, 0)));
    _mm_storeu_ps((float *)(void *)(out + 16),                               /* M0 D1 P1 0 */
                  _mm_blend_ps(M, _mm_shuffle_ps(D, P, _MM_SHUFFLE(1, 1, 1, 1)), 6));
    _mm_storeu_ps((float *)(void *)(out + 32),                               /* P2 M1 D2 0 */
                  _mm_blend_ps(_mm_shuffle_ps(P, D, _MM_SHUFFLE(2, 2, 2, 2)), M, 10));
    return 1;
}

/* Appendix B 2.4: the weighted result added into the record (rows U, V given, lane 3 zero). The caller has the
   weight acceptable and at least 1e-5 in size (wok). uv: the rows need the small-value look */
INLINE int blend_tail(const uint8_t *res, uint8_t *rec, __m128 U, __m128 V, float w, int wok, int uv)
{
    __m128 Sc = _mm_and_ps(_mm_loadu_ps((const float *)(const void *)(res + 4)), M012);
    __m128 Tr = _mm_and_ps(_mm_loadu_ps((const float *)(const void *)(res + 16)), M012);
    __m256 ST = _mm256_set_m128(Tr, Sc), UV = _mm256_set_m128(V, U), w8 = _mm256_set1_ps(w);
    __m256 R01 = _mm256_loadu_ps((const float *)(const void *)rec);
    __m256 R23 = _mm256_loadu_ps((const float *)(const void *)(rec + 32));
    __m256 P1 = _mm256_mul_ps(ST, w8), P2 = _mm256_mul_ps(UV, w8);
    __m256 N01 = _mm256_add_ps(R01, P1), N23 = _mm256_add_ps(R23, P2);
    __m256i tn = _mm256_sub_epi32(abs8(ST), _mm256_set1_epi32(1));
    float ow = ldf(rec + 0x44), nw = w + ow;
    if (uv) TINY8(tn, UV);
    TINY8(tn, R01); TINY8(tn, R23); TINY8(tn, P1); TINY8(tn, P2); TINY8(tn, N01); TINY8(tn, N23);
    if (UNLIKELY(!tiny_ok8(tn) || !finite_ok8(_mm256_max_epu32(abs8(N01), abs8(N23))))) return 0;
    if (UNLIKELY(!wok || !okf(ow) || !okf(nw))) return 0;
    _mm256_storeu_ps((float *)(void *)rec, N01);
    _mm256_storeu_ps((float *)(void *)(rec + 32), N23);
    st32(rec + 0x40, ld32(rec + 0x40) | ~ld32(res));
    stf(rec + 0x44, nw);
    return 1;
}

/* Appendix B 2: the additive blend from three angles (res: 44 readable bytes) */
INLINE int blend_euler_fast(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w, int wok)
{
    const __m128 z = _mm_setzero_ps();
    __m128 A = _mm_movelh_ps(_mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)(const void *)(res + 0x20))),
                             _mm_load_ss((const float *)(const void *)(res + 0x28)));
    __m128 t = _mm_mul_ps(A, _mm_set1_ps(bitsf(0x4e22f983u)));
    __m128i n = _mm_cvttps_epi32(t), e, bad;
    __m128 f, E0, E1, E2, f0, f1, f2, cs0, cs1, cs2, X, PA, PB, F1, F2, F3, FU, U, V;
    if (UNLIKELY(!ge_or_zero4(abs4(A), 0x01000000u))) return 0;
    if (UNLIKELY(_mm_movemask_epi8(_mm_cmpeq_epi32(n, _mm_set1_epi32((int)0x80000000u))))) {
        long long n0 = _mm_cvttss_si64(t), n1 = _mm_cvttss_si64(SHF(t, 1, 1, 1, 1)), n2 = _mm_cvttss_si64(SHF(t, 2, 2, 2, 2));
        if (n0 == (long long)0x8000000000000000ull || n1 == (long long)0x8000000000000000ull
            || n2 == (long long)0x8000000000000000ull) return 0;
        n = _mm_set_epi32(0, (int)n2, (int)n1, (int)n0);
    }
    e = _mm_slli_epi32(_mm_srli_epi32(n, 24), 4);
    f = _mm_mul_ps(_mm_cvtepi32_ps(_mm_and_si128(n, _mm_set1_epi32(0x00ffffff))), _mm_set1_ps(5.9604644775390625e-8f));
    E0 = _mm_loadu_ps((const float *)(const void *)(sincos + (uint32_t)_mm_cvtsi128_si32(e)));
    E1 = _mm_loadu_ps((const float *)(const void *)(sincos + (uint32_t)_mm_extract_epi32(e, 1)));
    E2 = _mm_loadu_ps((const float *)(const void *)(sincos + (uint32_t)_mm_extract_epi32(e, 2)));
    f0 = SHF(f, 0, 0, 0, 0); f1 = SHF(f, 1, 1, 1, 1); f2 = SHF(f, 2, 2, 2, 2);
    cs0 = _mm_fmadd_ps(_mm_movehl_ps(E0, E0), f0, E0);     /* c s . . */
    cs1 = _mm_fmadd_ps(_mm_movehl_ps(E1, E1), f1, E1);
    cs2 = _mm_fmadd_ps(_mm_movehl_ps(E2, E2), f2, E2);
    /* a zero cosine or sine must be an exact zero: here only the plain case, a zero entry with a zero fraction */
    bad = _mm_castps_si128(_mm_or_ps(_mm_or_ps(
              _mm_andnot_ps(_mm_and_ps(_mm_cmpeq_ps(E0, z), _mm_cmpeq_ps(f0, z)), _mm_cmpeq_ps(cs0, z)),
              _mm_andnot_ps(_mm_and_ps(_mm_cmpeq_ps(E1, z), _mm_cmpeq_ps(f1, z)), _mm_cmpeq_ps(cs1, z))),
              _mm_andnot_ps(_mm_and_ps(_mm_cmpeq_ps(E2, z), _mm_cmpeq_ps(f2, z)), _mm_cmpeq_ps(cs2, z))));
    if (UNLIKELY(_mm_movemask_ps(_mm_castsi128_ps(bad)) & 3)) return 0;
    {   /* the table entries acceptable; cosines and sines 0 or 2^-60 .. 2^60 */
        __m128i t1 = _mm_min_epu32(_mm_min_epu32(_mm_sub_epi32(abs4(E0), _mm_set1_epi32(1)),
                                                 _mm_sub_epi32(abs4(E1), _mm_set1_epi32(1))),
                                   _mm_sub_epi32(abs4(E2), _mm_set1_epi32(1)));
        __m128i k = _mm_set1_epi32(0x00ffffff);
        __m128i mx = _mm_max_epu32(_mm_max_epu32(abs4(E0), abs4(E1)), abs4(E2));
        __m128 c01 = _mm_movelh_ps(cs0, cs1), c22 = _mm_movelh_ps(cs2, cs2);
        if (UNLIKELY(_mm_movemask_epi8(_mm_cmpeq_epi32(_mm_min_epu32(t1, k), k)) != 0xffff)) return 0;
        if (UNLIKELY(!le4(mx, 0x7f7fffffu))) return 0;
        if (UNLIKELY(!ge_or_zero4(abs4(c01), 0x21800000u) || !le4(abs4(c01), 0x5d800000u))) return 0;
        if (UNLIKELY(!ge_or_zero4(abs4(c22), 0x21800000u) || !le4(abs4(c22), 0x5d800000u))) return 0;
    }
    X = _mm_unpacklo_ps(cs0, cs1);                               /* c0 c1 s0 s1 */
    PA = _mm_mul_ps(SHF(X, 1, 0, 0, 2), _mm_insert_ps(SHF(cs2, 0, 0, 1, 1), X, (3 << 6) | (3 << 4)));   /* pB pC pD pA */
    PB = _mm_mul_ps(SHF(X, 1, 2, 2, 2), SHF(cs2, 1, 1, 0, 0));    /* pE pF pG . */
    F1 = SHF(PA, 3, 3, 1, 2);                                     /* pA pA pC pD */
    F2 = _mm_shuffle_ps(cs2, X, _MM_SHUFFLE(3, 3, 1, 0));         /* c2 s2 s1 s1 */
    F3 = _mm_xor_ps(_mm_shuffle_ps(PA, PB, _MM_SHUFFLE(2, 1, 1, 2)),
                    _mm_castsi128_ps(_mm_set_epi32((int)0x80000000u, 0, 0, (int)0x80000000u)));   /* -pD pC pF -pG */
    FU = _mm_fmadd_ps(F1, F2, F3);                                /* U1 V1 U2 V2 */
    if (UNLIKELY(_mm_movemask_ps(_mm_andnot_ps(
            _mm_and_ps(_mm_or_ps(_mm_cmpeq_ps(F1, z), _mm_cmpeq_ps(F2, z)), _mm_cmpeq_ps(F3, z)), _mm_cmpeq_ps(FU, z)))))
        return 0;
    U = _mm_insert_ps(_mm_unpacklo_ps(PA, FU), FU, (2 << 6) | (2 << 4) | 0x8);                 /* pB U1 U2 0 */
    V = _mm_insert_ps(_mm_unpacklo_ps(PB, _mm_movehdup_ps(FU)), FU, (3 << 6) | (2 << 4) | 0x8);   /* pE V1 V2 0 */
    return blend_tail(res, rec, U, V, w, wok, 1);
}

/* Appendix B 3: the additive blend from a quaternion (res: 48 readable bytes, bits 4-5 of byte 2 not both clear) */
INLINE int blend_quat_fast(const uint8_t *res, uint8_t *rec, float w, int wok)
{
    __m128 v = _mm_loadu_ps((const float *)(const void *)(res + 0x20));
    __m128i a = abs4(v);
    __m128 dv, sq, m1, m2, t01, U, V;
    if (UNLIKELY(!zero_or_in4(a, 0x26800000u, 0x58800000u))) return 0;   /* 0 or 2^-50..2^50 */
    dv = _mm_add_ps(v, v);
    sq = _mm_mul_ps(v, dv);                                                /* xx yy zz . */
    m1 = _mm_mul_ps(SHF(v, 1, 2, 2, 3), SHF(dv, 0, 1, 0, 3));              /* yx zy zx . */
    m2 = _mm_mul_ps(SHF(v, 1, 2, 0, 3), SHF(dv, 3, 3, 3, 3));              /* yq zq xq . */
    t01 = _mm_sub_ps(_mm_set1_ps(1.0f), sq);                               /* t1 t0 . . */
    U = _mm_add_ps(_mm_shuffle_ps(t01, m1, _MM_SHUFFLE(2, 0, 3, 1)),       /* t0 . yx zx */
                   _mm_xor_ps(_mm_shuffle_ps(sq, m2, _MM_SHUFFLE(0, 1, 3, 2)),   /* zz . zq yq */
                              _mm_castsi128_ps(_mm_set_epi32(0, (int)0x80000000u, 0, (int)0x80000000u))));
    V = _mm_add_ps(_mm_shuffle_ps(t01, m1, _MM_SHUFFLE(1, 0, 3, 0)),       /* t1 . yx zy */
                   _mm_xor_ps(_mm_shuffle_ps(sq, m2, _MM_SHUFFLE(2, 1, 3, 2)),   /* zz . zq xq */
                              _mm_castsi128_ps(_mm_set_epi32((int)0x80000000u, 0, 0, (int)0x80000000u))));
    U = _mm_and_ps(SHF(U, 0, 2, 3, 1), M012);                              /* t0-zz yx-zq zx+yq 0 */
    V = _mm_and_ps(SHF(V, 2, 0, 3, 1), M012);                              /* yx+zq t1-zz zy-xq 0 */
    /* The lanes are zero or within 2^-50 .. 2^50: every product is zero or at least 2^-99 in size, and a sum or
       difference of two such values (or of 1 and one) is zero or at least 2^-122: no row value is small */
    return blend_tail(res, rec, U, V, w, wok, 0);
}
#endif /* HAVE_FUSED */

/* ---- direct output: a clip's rows scattered into the output bones ---- */
static void scatter(Ctx *c, uint64_t clip, uint64_t obj)
{
    uint32_t sel = (rd32(c, clip + 124) >> 2) & 3, count, k;
    uint64_t bw, results = 0, out = 0, sp = 0, cp = 0;
    const uint8_t *bwp, *resp = NULL;
    uint32_t lo = ~0u, hi = 0;
    uint64_t bpn = ~0ull;           /* the bone page in hand */
    Pg *bp = NULL;
    int ready = 0, kstate = 0;      /* kstate: 0 coefficients not looked at, 1 fast, 2 supplied operation only */
#if HAVE_FUSED
    RotK rk;
#endif
    if (sel == 3) fail(c, ANIM_PASS_MODE);
    count = rd16(c, clip + 100);
    if (!count) return;
    bw = rd64(c, clip + 88);
    bwp = rd1(c, bw, 4 * count);
    for (k = 0; k < count; k++) {
        uint32_t b = LIKELY(bwp != NULL) ? ld32(bwp + 4 * k) : rd32(c, bw + 4ull * k), o, fl;
        uint8_t rt[48], bt[96], rows[48], ct[40];
        const uint8_t *res;
        uint8_t *q;
        uint64_t ba, ra;
        Pg *pp;
        int done = 0;
        if ((b >> 31) || (b & 0x7fff) == 0x7fff) continue;
        if (!ready) {
            if (rimg64(c, c->lib->rotation_cells[sel]) != c->lib->rotation_rows) fail(c, ANIM_PASS_CALLBACK);
            results = rd64(c, clip + 72);
            resp = rd1(c, results, 48 * count);     /* one page: this result is on it */
            out = rd64(c, rd64(c, obj + 248) + 24);
            ready = 1;
        }
        b &= 0x7fff;
        if (b < lo) lo = b;
        if (b > hi) hi = b;
        ba = out + 96ull * b;
        ra = results + 48ull * k;
        o = (uint32_t)ba & (PAGE - 1);
        if (LIKELY(o + 96 <= PAGE)) {
            if (UNLIKELY(ba >> 12 != bpn)) { bp = bone_pg(c, ba >> 12); bpn = ba >> 12; }
            pp = bp; q = pp->cur + o; fl = bone_word(pp, o);
        } else { pp = NULL; q = bt; fl = bone_word_x(c, ba); }
        res = LIKELY(resp != NULL) ? resp + 48 * k : rd(c, ra, 44, rt);
        if (res[2] & 0x30) {
            if (UNLIKELY(!resp)) res = rd(c, ra, 48, rt);
#if HAVE_FUSED
            done = rows_quat_fast(res, q + 32);
#endif
            if (!done) {
                if (!anim_rot_rows(res, rows, NULL, NULL)) fail(c, ANIM_PASS_VALUE);
                memcpy(q + 32, rows, 48);
            }
        } else {
            if (!kstate) {
                sp = rimg64(c, c->lib->sine_polynomial_cell); cp = rimg64(c, c->lib->cosine_polynomial_cell);
                kstate = 2;
#if HAVE_FUSED
                {
                    const uint8_t *sc = img_span(c, sp, 20), *cc = img_span(c, cp, 20);
                    if (sc && cc && rot_setup(&rk, sc, cc)) kstate = 1;
                }
#endif
            }
#if HAVE_FUSED
            if (kstate == 1) done = rows_angle_fast(res, q + 32, &rk);
#endif
            if (!done) {
                const uint8_t *sc = rd(c, sp, 20, ct), *cc = rd(c, cp, 20, ct + 20);
                if (res != rt) { memcpy(rt, res, 44); memset(rt + 44, 0, 4); res = rt; }
                if (!anim_rot_rows(res, rows, sc, cc)) fail(c, ANIM_PASS_VALUE);
                memcpy(q + 32, rows, 48);
            }
        }
        {   /* flags, then scale and translation, each followed by a zero word */
            const __m128 m012 = _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1));
            __m128 sc = _mm_and_ps(_mm_loadu_ps((const float *)(const void *)(res + 4)), m012);
            __m128 tr = _mm_and_ps(_mm_loadu_ps((const float *)(const void *)(res + 16)), m012);
            st32(q, (fl & ~0x0f800000u) | (ld32(res) & 0x0f800000u));
            _mm_storeu_ps((float *)(void *)(q + 16), sc);
            _mm_storeu_ps((float *)(void *)(q + 80), tr);
        }
        if (LIKELY(pp != NULL)) mark96(pp->bits, o, BONE_LO, BONE_HI);
        else { bone_put(c, ba, q, 4); bone_put(c, ba + 16, q + 16, 80); }
    }
    if (ready) {   /* the bones written must lie apart from the clip's own arrays */
        uint64_t oa = out + 96ull * lo, on = 96ull * (hi - lo + 1);
        if (overlap(oa, on, results, 48ull * count) || overlap(oa, on, bw, 4ull * count)
            || overlap(oa, on, rd64(c, clip + 112), 56ull * count))
            fail(c, ANIM_PASS_ALIAS);
    }
}

/* ---- adding a weighted clip into the pose ---- */
static void add_weighted(Ctx *c, uint64_t clip, uint64_t layer)
{
    uint64_t pose = c->state + 24, tbl, fn, bw, results, recs, sa = 0;
    float w = rdf(c, layer + 16);
    uint32_t pf, sel, count, k, pcount;
    const uint8_t *sincos = NULL, *bwp, *resp;
    int quat, apart, resp_ok, premarked, wok;
    uint64_t rpn = ~0ull;           /* the record page in hand (private) */
    Pg *rp = NULL;
    if (w != w) fail(c, ANIM_PASS_VALUE);
    if (__builtin_fabsf(w) < bitsf(THRESH)) return;
    wok = okf(w);                   /* (at least 1e-5 in size from here on) */
    pf = rd32(c, pose + 12) & ~8u;
    wr32(c, pose + 12, pf);
    if (rimg64(c, rimg64(c, clip) + 24) != c->lib->sample_if_changed) fail(c, ANIM_PASS_CALLBACK);
    sample_clip(c, clip);
    sel = (rd32(c, clip + 124) >> 2) & 3;
    tbl = rimg64(c, c->lib->blend_table_cell);
    fn = rimg64(c, tbl + (rd64(c, pose + 24) ? 96 : 0) + 48 * ((pf >> 2) & 1) + 16 * sel);
    if (fn == c->lib->blend_angles) quat = 0;
    else if (fn == c->lib->blend_quaternions) quat = 1;
    else fail(c, ANIM_PASS_CALLBACK);
    count = rd16(c, clip + 100);
    if (!count) return;
    bw = rd64(c, clip + 88);
    results = rd64(c, clip + 72);
    recs = rd64(c, pose);
    pcount = rd16(c, pose + 10);
    apart = !overlap(results, 48ull * count, recs, 80ull * pcount);
    premarked = recs >= c->clr_lo && recs + 80ull * pcount <= c->clr_hi;
    if (overlap(bw, 4ull * count, recs, 80ull * pcount)) fail(c, ANIM_PASS_ALIAS);
    bwp = rd1(c, bw, 4 * count);
    resp = NULL; resp_ok = 0;
    for (k = 0; k < count; k++) {
        uint32_t b = LIKELY(bwp != NULL) ? ld32(bwp + 4 * k) : rd32(c, bw + 4ull * k), idx, o = 0;
        uint8_t rt[48], at[80];
        const uint8_t *res;
        uint8_t *q;
        uint64_t aa, ra;
        Pg *pp;
        int done = 0, rq;
        if ((b >> 31) || (b & 0x7fff) == 0x7fff) continue;
        idx = b & 0x7fff;
        if (idx >= pcount) fail(c, ANIM_PASS_ALIAS);
        aa = recs + 80ull * idx;
        ra = results + 48ull * k;
        if (!apart && overlap(ra, 48, aa, 80)) fail(c, ANIM_PASS_ALIAS);
        o = (uint32_t)aa & (PAGE - 1);
        if (LIKELY(aa >> 12 == rpn && o + 72 <= PAGE)) pp = rp;
        else {
            pp = pgw(c, aa, 72);
            if (pp) { rp = pp; rpn = aa >> 12; }
        }
        if (LIKELY(pp != NULL)) q = pp->cur + o;
        else { memcpy(at, rd(c, aa, 72, at), 72); q = at; }
        if (!resp_ok) { resp_ok = 1; if (apart) resp = rd1(c, results, 48 * count); }
        res = LIKELY(resp != NULL) ? resp + 48 * k : rd(c, ra, 44, rt);
        rq = quat && (res[2] & 0x30) != 0;
        if (rq) {
            if (UNLIKELY(!resp)) res = rd(c, ra, 48, rt);
#if HAVE_FUSED
            done = blend_quat_fast(res, q, w, wok);
#endif
            if (!done && !anim_blend_quat(res, q, NULL, w)) fail(c, ANIM_PASS_VALUE);
        } else {
            if (!sincos) {
                sa = rimg64(c, c->lib->sine_table_cell);
                sincos = img_span(c, sa, ANIM_SINCOS_BYTES);
                if (!sincos) fail(c, ANIM_PASS_RANGE);
            }
#if HAVE_FUSED
            done = blend_euler_fast(res, q, sincos, w, wok);
#endif
            if (!done) {
                if (res != rt) { memcpy(rt, res, 44); memset(rt + 44, 0, 4); res = rt; }
                if (!(quat ? anim_blend_quat(res, q, sincos, w) : anim_blend_euler(res, q, sincos, w)))
                    fail(c, ANIM_PASS_VALUE);
            }
        }
        if (LIKELY(pp != NULL)) { if (UNLIKELY(!premarked)) markbits(pp->bits, o, 72); }
        else wr_slow(c, aa, q, 72);
    }
}

/* ---- normalizing the pose ---- */
static void normalize(Ctx *c)
{
    uint64_t pose = c->state + 24, recs = rd64(c, pose);
    uint32_t n = rd16(c, pose + 10), pf = rd32(c, pose + 12), i, j;
    float T = bitsf(THRESH);
    int premarked = recs >= c->clr_lo && recs + 80ull * n <= c->clr_hi;
    for (i = 0; i < n; i++) {
        uint64_t ra = recs + 80ull * i;
        const uint8_t *in = rd1(c, ra, 72);
        float wt = in ? ldf(in + 68) : rdf(c, ra + 68);
        Pg *pp;
        if (__builtin_fabsf(wt) < T) continue;
        CHK(wt);
        pp = pgw(c, ra, 72);
        if (!(pf & 1) && __builtin_fabsf(wt - 1.0f) >= T) {
            float r = 1.0f / wt, f[8];
            uint8_t tmp[32];
            CHK(r);
            memcpy(f, rd(c, ra, 32, tmp), 32);
            for (j = 0; j < 8; j++) {
                float x = f[j], p = x * r;
                CHK(x); CHK(p);
                if (p == 0 && x != 0) fail(c, ANIM_PASS_VALUE);
                f[j] = p;
            }
            wr(c, ra, f, 32);
        }
        if (LIKELY(pp != NULL)) {
            uint32_t o = ((uint32_t)ra & (PAGE - 1)) + 68;
            st32(pp->cur + o, 0x3f800000u);
            if (UNLIKELY(!premarked)) markmask(pp->bits, o, 0xfu);
        } else wr32(c, ra + 68, 0x3f800000u);
    }
    wr32(c, pose + 12, (pf & ~0x18u) | 8u);
}

/* ---- Appendix C: accumulated records to local bone matrices ---- */
#define SH(v, a, b, d, e) _mm_shuffle_ps(v, v, _MM_SHUFFLE(e, d, b, a))
#define L012 _mm_set_epi32(0, -1, -1, -1)
/* "some lane is nonzero and below 2^-125", gathered over a record's values (looked at only under flush-to-zero) */
#if HAVE_FUSED
typedef __m128i Tn;
INLINE Tn tn_of(__m128 v) { return _mm_sub_epi32(_mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff)), _mm_set1_epi32(1)); }
INLINE Tn tn_or(Tn a, Tn b) { return _mm_min_epu32(a, b); }
INLINE Tn tn_012(Tn a) { return _mm_or_si128(a, _mm_set_epi32(-1, 0, 0, 0)); }
INLINE int tn_bad(Tn a)
{
    __m128i k = _mm_set1_epi32(0x00ffffff);
    return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_min_epu32(a, k), k)) != 0xffff;
}
#else
typedef __m128i Tn;
INLINE Tn tn_of(__m128 v)
{
    __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
    return _mm_and_si128(_mm_cmpgt_epi32(a, _mm_setzero_si128()), _mm_cmplt_epi32(a, _mm_set1_epi32(0x01000000)));
}
INLINE Tn tn_or(Tn a, Tn b) { return _mm_or_si128(a, b); }
INLINE Tn tn_012(Tn a) { return _mm_and_si128(a, L012); }
INLINE int tn_bad(Tn a) { return _mm_movemask_epi8(a) != 0; }
#endif

/* one record that is not skipped, into the output record q (96 bytes, editable): first the moves */
INLINE void bone_moves(const uint8_t *in, uint8_t *q, uint32_t fl)
{
    st32(q, (fl & ~0x0f800000u) | (~ld32(in + 0x40) & 0x0f800000u));
    _mm_storeu_ps((float *)(void *)(q + 0x10), _mm_loadu_ps((const float *)(const void *)in));
    _mm_storeu_ps((float *)(void *)(q + 0x50), _mm_loadu_ps((const float *)(const void *)(in + 0x10)));
}

/* then the matrix. 1: rows stored; 0: the record stopped at a zero test (moves only); otherwise a decline reason,
   negated */
INLINE int bone_rows(const uint8_t *in, uint8_t *q, uint32_t mode, int fz)
{
    const __m128 z = _mm_setzero_ps();
    __m128 r0, r1, r2;
    Tn tn;
    if (mode == 0) {
        __m128 a = _mm_loadu_ps((const float *)(const void *)(in + 0x30));
        __m128 pa = _mm_mul_ps(a, a), t, sa;
        /* under flush-to-zero a square below the smallest normal is the Arm's +0 (a square never rounds up to it) */
        if (fz) pa = _mm_and_ps(pa, _mm_cmpnlt_ps(pa, _mm_set1_ps(1.17549435e-38f)));
        t = _mm_add_ps(_mm_movehl_ps(pa, pa), pa);
        sa = _mm_add_ss(t, SH(t, 1, 1, 1, 1));
        tn = tn_of(a);
        if (_mm_cvtss_f32(sa) == 0.0f) return (fz && tn_bad(tn)) ? -ANIM_PASS_VALUE : 0;
#if HAVE_FUSED
        {
            __m128 u = _mm_loadu_ps((const float *)(const void *)(in + 0x20));
            __m128 g = _mm_mul_ps(SH(u, 1, 2, 0, 3), SH(a, 2, 0, 1, 3));
            __m128 cc = _mm_fnmadd_ps(SH(a, 1, 2, 0, 3), SH(u, 2, 0, 1, 3), g);
            __m128 pc = _mm_mul_ps(cc, cc);
            __m128 t2 = _mm_add_ps(_mm_movehl_ps(pc, pc), pc);
            __m128 sc = _mm_add_ss(t2, SH(t2, 1, 1, 1, 1));
            __m128 l, il, n, m, h, e, en_lo, en_hi, mz_lo, mz_hi;
            if (fz) tn = tn_or(tn_or(tn, tn_or(tn_of(u), tn_of(g))), tn_or(tn_or(tn_of(cc), tn_of(pc)), tn_of(_mm_movelh_ps(t2, sc))));
            if (_mm_cvtss_f32(sc) == 0.0f) return (fz && tn_bad(tn)) ? -ANIM_PASS_VALUE : 0;
            l = _mm_sqrt_ps(_mm_unpacklo_ps(sa, sc));
            l = _mm_movelh_ps(l, l);                              /* la lc la lc */
            il = _mm_div_ps(_mm_set1_ps(1.0f), l);
            n = _mm_mul_ps(a, SH(il, 0, 0, 0, 0));
            m = _mm_mul_ps(cc, SH(il, 1, 1, 1, 1));
            h = _mm_mul_ps(SH(n, 1, 2, 0, 3), SH(m, 2, 0, 1, 3));
            e = _mm_fnmadd_ps(SH(m, 1, 2, 0, 3), SH(n, 2, 0, 1, 3), h);
            if (fz) {
                tn = tn_or(tn, tn_or(tn_of(l), tn_of(il)));
                tn = tn_or(tn, tn_012(tn_or(tn_or(tn_of(n), tn_of(m)), tn_or(tn_of(h), tn_of(e)))));
                if (UNLIKELY(tn_bad(tn))) return -ANIM_PASS_VALUE;
            }
            if (UNLIKELY(_mm_movemask_ps(_mm_or_ps(_mm_cmpunord_ps(n, m), _mm_cmpunord_ps(e, e))) & 7)) return -ANIM_PASS_VALUE;
            en_lo = _mm_unpacklo_ps(e, n); en_hi = _mm_unpackhi_ps(e, n);
            mz_lo = _mm_unpacklo_ps(m, z); mz_hi = _mm_unpackhi_ps(m, z);
            r0 = _mm_movelh_ps(en_lo, mz_lo);
            r1 = _mm_movehl_ps(mz_lo, en_lo);
            r2 = _mm_movelh_ps(en_hi, mz_hi);
            st32(q + 0x5c, 0);
        }
#else
        return -ANIM_PASS_BUILD;
#endif
    } else {
        __m128 qv = _mm_loadu_ps((const float *)(const void *)(in + 0x20));
        __m128 yzx = SH(qv, 1, 2, 0, 3), zxy = SH(qv, 2, 0, 1, 3);
        __m128 A0 = _mm_mul_ps(yzx, qv), A = _mm_add_ps(A0, A0);
        __m128 yxx = SH(qv, 1, 0, 0, 3), zzy = SH(qv, 2, 2, 1, 3);
        __m128 B0 = _mm_mul_ps(yxx, yxx), B = _mm_add_ps(B0, B0);
        __m128 C0 = _mm_mul_ps(zzy, zzy), C = _mm_add_ps(C0, C0);
        __m128 S = _mm_add_ps(C, B), D = _mm_sub_ps(_mm_set1_ps(1.0f), S);
        __m128 W0 = _mm_mul_ps(zxy, SH(qv, 3, 3, 3, 3)), W = _mm_add_ps(W0, W0);
        __m128 P = _mm_add_ps(A, W), M = _mm_sub_ps(A, W);
        float d[4], p[4], mm[4], row[12];
        if (fz) {
            tn = tn_or(tn_of(qv), tn_012(
                 tn_or(tn_or(tn_or(tn_of(A0), tn_of(A)), tn_or(tn_of(B0), tn_of(B))),
                 tn_or(tn_or(tn_or(tn_of(C0), tn_of(C)), tn_or(tn_of(S), tn_of(D))),
                 tn_or(tn_or(tn_of(W0), tn_of(W)), tn_or(tn_of(P), tn_of(M)))))));
            if (UNLIKELY(tn_bad(tn))) return -ANIM_PASS_VALUE;
        }
        if (UNLIKELY(_mm_movemask_ps(_mm_or_ps(_mm_cmpunord_ps(D, P), _mm_cmpunord_ps(M, M))) & 7)) return -ANIM_PASS_VALUE;
        _mm_storeu_ps(d, D); _mm_storeu_ps(p, P); _mm_storeu_ps(mm, M);
        row[0] = d[0]; row[1] = p[0]; row[2] = mm[2]; row[3] = 0.0f;
        row[4] = mm[0]; row[5] = d[1]; row[6] = p[1]; row[7] = 0.0f;
        row[8] = p[2]; row[9] = mm[1]; row[10] = d[2]; row[11] = 0.0f;
        r0 = _mm_loadu_ps(row); r1 = _mm_loadu_ps(row + 4); r2 = _mm_loadu_ps(row + 8);
    }
    _mm_storeu_ps((float *)(void *)(q + 0x20), r0);
    _mm_storeu_ps((float *)(void *)(q + 0x30), r1);
    _mm_storeu_ps((float *)(void *)(q + 0x40), r2);
    return 1;
}

#if HAVE_FUSED
/* two records at once, the two-row way: 1 with both records' rows stored, or 0 with nothing stored when either one
   stops at a zero test or holds a value to decline (bone_rows then decides each) */
INLINE int bone_rows2(const uint8_t *in0, const uint8_t *in1, uint8_t *q0, uint8_t *q1, int fz)
{
#define SH8(v, a, b, d, e) _mm256_permute_ps(v, _MM_SHUFFLE(e, d, b, a))
#define LD2(o) _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_loadu_ps((const float *)(const void *)(in0 + (o)))), \
                                    _mm_loadu_ps((const float *)(const void *)(in1 + (o))), 1)
#define TN8(v) _mm256_sub_epi32(_mm256_and_si256(_mm256_castps_si256(v), _mm256_set1_epi32(0x7fffffff)), _mm256_set1_epi32(1))
    const __m256 z = _mm256_setzero_ps();
    __m256 a = LD2(0x30), u = LD2(0x20);
    __m256 pa = _mm256_mul_ps(a, a), t, sa, g, cc, pc, t2, sc, l, il, n, m, h, e, en_lo, en_hi, mz_lo, mz_hi, r0, r1, r2;
    if (fz) pa = _mm256_and_ps(pa, _mm256_cmp_ps(pa, _mm256_set1_ps(1.17549435e-38f), _CMP_NLT_US));
    t = _mm256_add_ps(SH8(pa, 2, 3, 2, 3), pa);
    sa = _mm256_add_ps(t, SH8(t, 1, 1, 1, 1));                      /* lane 0 of each half */
    g = _mm256_mul_ps(SH8(u, 1, 2, 0, 3), SH8(a, 2, 0, 1, 3));
    cc = _mm256_fnmadd_ps(SH8(a, 1, 2, 0, 3), SH8(u, 2, 0, 1, 3), g);
    pc = _mm256_mul_ps(cc, cc);
    t2 = _mm256_add_ps(SH8(pc, 2, 3, 2, 3), pc);
    sc = _mm256_add_ps(t2, SH8(t2, 1, 1, 1, 1));                    /* lane 0 of each half */
    if (UNLIKELY(_mm256_movemask_ps(_mm256_or_ps(_mm256_cmp_ps(sa, z, _CMP_EQ_OQ), _mm256_cmp_ps(sc, z, _CMP_EQ_OQ))) & 0x11))
        return 0;
    l = _mm256_sqrt_ps(SH8(_mm256_unpacklo_ps(sa, sc), 0, 1, 0, 1)); /* la lc la lc */
    il = _mm256_div_ps(_mm256_set1_ps(1.0f), l);
    n = _mm256_mul_ps(a, SH8(il, 0, 0, 0, 0));
    m = _mm256_mul_ps(cc, SH8(il, 1, 1, 1, 1));
    h = _mm256_mul_ps(SH8(n, 1, 2, 0, 3), SH8(m, 2, 0, 1, 3));
    e = _mm256_fnmadd_ps(SH8(m, 1, 2, 0, 3), SH8(n, 2, 0, 1, 3), h);
    if (fz) {
        const __m256i k = _mm256_set1_epi32(0x00ffffff);
        __m256i tn = _mm256_min_epu32(_mm256_min_epu32(TN8(a), TN8(u)), _mm256_min_epu32(TN8(g), TN8(cc)));
        __m256i tm = _mm256_min_epu32(_mm256_min_epu32(TN8(n), TN8(m)), _mm256_min_epu32(TN8(h), TN8(e)));
        tn = _mm256_min_epu32(tn, _mm256_min_epu32(TN8(pc), TN8(_mm256_shuffle_ps(t2, sc, _MM_SHUFFLE(0, 0, 1, 0)))));
        tn = _mm256_min_epu32(tn, _mm256_min_epu32(TN8(l), TN8(il)));
        tn = _mm256_min_epu32(tn, _mm256_or_si256(tm, _mm256_set_epi32(-1, 0, 0, 0, -1, 0, 0, 0)));
        if (UNLIKELY(_mm256_movemask_epi8(_mm256_cmpeq_epi32(_mm256_min_epu32(tn, k), k)) != -1)) return 0;
    }
    if (UNLIKELY(_mm256_movemask_ps(_mm256_or_ps(_mm256_cmp_ps(n, m, _CMP_UNORD_Q), _mm256_cmp_ps(e, e, _CMP_UNORD_Q))) & 0x77))
        return 0;
    en_lo = _mm256_unpacklo_ps(e, n); en_hi = _mm256_unpackhi_ps(e, n);
    mz_lo = _mm256_unpacklo_ps(m, z); mz_hi = _mm256_unpackhi_ps(m, z);
    r0 = _mm256_shuffle_ps(en_lo, mz_lo, _MM_SHUFFLE(1, 0, 1, 0));
    r1 = _mm256_shuffle_ps(en_lo, mz_lo, _MM_SHUFFLE(3, 2, 3, 2));
    r2 = _mm256_shuffle_ps(en_hi, mz_hi, _MM_SHUFFLE(1, 0, 1, 0));
    st32(q0 + 0x5c, 0); st32(q1 + 0x5c, 0);
    _mm_storeu_ps((float *)(void *)(q0 + 0x20), _mm256_castps256_ps128(r0));
    _mm_storeu_ps((float *)(void *)(q0 + 0x30), _mm256_castps256_ps128(r1));
    _mm_storeu_ps((float *)(void *)(q0 + 0x40), _mm256_castps256_ps128(r2));
    _mm_storeu_ps((float *)(void *)(q1 + 0x20), _mm256_extractf128_ps(r0, 1));
    _mm_storeu_ps((float *)(void *)(q1 + 0x30), _mm256_extractf128_ps(r1, 1));
    _mm_storeu_ps((float *)(void *)(q1 + 0x40), _mm256_extractf128_ps(r2, 1));
    return 1;
#undef SH8
#undef LD2
#undef TN8
}
#endif

/* a record's rows, alone, and its marks (the record is in one page) */
INLINE void bone_one(Ctx *c, const uint8_t *in, uint8_t *q, uint64_t *bits, uint32_t o, uint32_t mode, int fz)
{
    int r = bone_rows(in, q, mode, fz);
    if (UNLIKELY(r < 0)) fail(c, -r);
    if (LIKELY(r)) mark96(bits, o, BONE_LO, BONE_HI);
    else mark96(bits, o, BONE0_LO, BONE0_HI);
}

INLINE void bone_loop(Ctx *c, uint64_t recs, uint64_t out, uint32_t count, uint32_t mode, int fz)
{
    float T = bitsf(THRESH);
    uint32_t i;
    uint64_t bpn = ~0ull;           /* the bone page in hand */
    Pg *bp = NULL;
    const uint8_t *pin = NULL;      /* a record waiting for another to share the arithmetic with: nothing of it */
    uint8_t *pq = NULL;             /* is written before then */
    uint64_t *pbits = NULL;
    uint32_t po = 0, pfl = 0;
    for (i = 0; i < count; i++) {
        uint64_t ra = recs + 80ull * i, oa = out + 96ull * i;
        uint8_t it[72], ot[96];
        const uint8_t *in = rd1(c, ra, 72), *in1 = in;
        uint8_t *q;
        uint32_t o, fl;
        Pg *pp;
        if (__builtin_fabsf(in ? ldf(in + 0x44) : rdf(c, ra + 0x44)) < T) continue;
        if (UNLIKELY(!in)) in = rd(c, ra, 72, it);
        o = (uint32_t)oa & (PAGE - 1);
        if (LIKELY(o + 96 <= PAGE)) {
            if (UNLIKELY(oa >> 12 != bpn)) { bp = bone_pg(c, oa >> 12); bpn = oa >> 12; }
            pp = bp; q = pp->cur + o; fl = bone_word(pp, o);
        } else { pp = NULL; q = ot; fl = bone_word_x(c, oa); }
        if (LIKELY(pp != NULL)) {
#if HAVE_FUSED
            if (mode == 0 && LIKELY(in1 != NULL)) {
                if (!pin) { pin = in; pq = q; pbits = pp->bits; po = o; pfl = fl; continue; }
                bone_moves(pin, pq, pfl);
                bone_moves(in, q, fl);
                if (LIKELY(bone_rows2(pin, in, pq, q, fz))) {
                    mark96(pbits, po, BONE_LO, BONE_HI);
                    mark96(pp->bits, o, BONE_LO, BONE_HI);
                    pin = NULL;
                    continue;
                }
                bone_one(c, pin, pq, pbits, po, mode, fz);
                pin = NULL;
                bone_one(c, in, q, pp->bits, o, mode, fz);
                continue;
            }
#endif
            bone_moves(in, q, fl);
            bone_one(c, in, q, pp->bits, o, mode, fz);
        } else {
            int r;
            bone_moves(in, q, fl);
            r = bone_rows(in, q, mode, fz);
            if (UNLIKELY(r < 0)) fail(c, -r);
            bone_put(c, oa, q, 4);
            if (r) bone_put(c, oa + 0x10, q + 0x10, 0x50);
            else { bone_put(c, oa + 0x10, q + 0x10, 0x10); bone_put(c, oa + 0x50, q + 0x50, 0x10); }
        }
    }
    if (pin) { bone_moves(pin, pq, pfl); bone_one(c, pin, pq, pbits, po, mode, fz); }
}

static void bone_matrices(Ctx *c, uint64_t obj)
{
    uint64_t pose = c->state + 24, recs = rd64(c, pose), out;
    uint32_t count = rd16(c, pose + 10), mode = rd8(c, pose + 12) & 6;
    if (!count) return;
    out = rd64(c, rd64(c, obj + 248) + 24);
    if (overlap(out, 96ull * count, pose, 32) || overlap(out, 96ull * count, recs, 80ull * count))
        fail(c, ANIM_PASS_ALIAS);
    if (c->fz) bone_loop(c, recs, out, count, mode, 1);
    else bone_loop(c, recs, out, count, mode, 0);
}

/* ---- the primary pass ---- */
static uint64_t layer_at(Ctx *c, uint32_t id)
{
    uint32_t n = rd32(c, c->state + 56);
    return rd64(c, c->state + 64) + 176ull * (id < n ? id : 0);
}

static int eligible(Ctx *c, uint64_t L)
{
    uint32_t f = rd16(c, L + 172) & ~0x7c0u, n, di;
    uint64_t rb, d;
    wr16(c, L + 172, f);
    if (f & 2) fail(c, ANIM_PASS_BINDING);
    if (((f >> 2) ^ (f >> 5)) & 1) fail(c, ANIM_PASS_BINDING);
    rb = rd64(c, L + 8);
    if (rb && rd32(c, rb + 24) != rd32(c, L + 168)) fail(c, ANIM_PASS_BINDING);
    di = (uint32_t)(int32_t)(int16_t)rd16(c, L + 2);
    n = rd32(c, c->state + 144);
    d = rd64(c, c->state + 152) + 40ull * (di < n ? di : 0);
    return (rd8(c, d + 32) >> 2) & 1;
}

static void group_multi(Ctx *c, uint64_t G, uint32_t active, uint64_t obj)
{
    uint64_t st = c->state, pose = st + 24, ids;
    uint16_t keep[MAX_OCC], direct[MAX_OCC];
    uint32_t nkeep = 0, ndirect = 0, ni, cnt, p, pcount;
    c->clr_lo = c->clr_hi = 0;
    wr16(c, pose + 10, rd16(c, rd64(c, obj + 248) + 72));
    wr32(c, pose + 12, rd32(c, pose + 12) | 8u);
    pcount = rd16(c, pose + 10);
    if (pcount) {
        uint64_t recs = rd64(c, pose);
        if (pcount > 4096) fail(c, ANIM_PASS_ROOM);
        wr_slow(c, recs, NULL, 80 * pcount);
        c->clr_lo = recs; c->clr_hi = recs + 80ull * pcount;
    }
    ni = rd32(c, G);
    if ((int32_t)ni < 0) fail(c, ANIM_PASS_ROOM);
    cnt = ni < active ? ni : active;
    if (cnt > MAX_OCC) fail(c, ANIM_PASS_ROOM);
    ids = cnt ? rd64(c, G + 8) : 0;
    for (p = 0; p < cnt; p++) {
        uint32_t id = rd16(c, ids + 2ull * p), f;
        uint64_t L;
        wr16(c, st + 252, id);
        L = layer_at(c, id);
        if (!eligible(c, L)) continue;
        f = rd16(c, L + 172);
        if (f & 8) fail(c, ANIM_PASS_MODE);
        keep[nkeep++] = (uint16_t)id;
        if (f & 1) direct[ndirect++] = (uint16_t)p;
    }
    if (nkeep) {
        uint32_t pf = rd32(c, pose + 12), want, i;
        want = (pf & 6) == 4 ? 2 : 2 * (rd8(c, st + 254) & 1);
        if (want != ((pf >> 1) & 3)) fail(c, ANIM_PASS_MODE);
        wr32(c, pose + 12, 16 + 2 * want);
        for (i = 0; i < nkeep; i++) {
            uint64_t L;
            wr16(c, st + 252, keep[i]);
            L = layer_at(c, keep[i]);
            add_weighted(c, L + 24, L);
        }
        normalize(c);
    }
    if (rd64(c, st + 208)) fail(c, ANIM_PASS_CALLBACK);
    bone_matrices(c, obj);
    for (p = 0; p < ndirect; p++) {
        uint64_t L = layer_at(c, direct[p]);
        sample_clip(c, L + 24);
        scatter(c, L + 24, obj);
    }
}

static void primary(Ctx *c)
{
    uint64_t st = c->state, groups, bind = c->call->bindings;
    uint32_t ng, g;
    if ((int32_t)rd32(c, st + 144) <= 0) return;
    ng = rd32(c, st + 8);
    if ((int32_t)ng < 0) fail(c, ANIM_PASS_ROOM);
    if (!ng) return;
    if (ng > 65536) fail(c, ANIM_PASS_ROOM);
    groups = rd64(c, st + 16);
    for (g = 0; g < ng; g++) {
        uint64_t G = groups + 24ull * g, obj, ra;
        uint32_t active, sel, n2;
        if (!rd16(c, G + 16)) continue;
        obj = rd64(c, rd64(c, rd64(c, bind + 40) + 8ull * g));
        ra = rimg64(c, c->lib->ready_cell);
        if (!(rd8(c, ra) & 1)) fail(c, ANIM_PASS_INITIALIZATION);
        if (!obj) continue;
        if (rimg64(c, rimg64(c, obj)) != rimg64(c, c->lib->primary_class_cell)) fail(c, ANIM_PASS_CALLBACK);
        wr16(c, obj + 18, rd16(c, obj + 18) | 0x100u);
        wr64(c, st + 232, obj);
        wr16(c, st + 244, g);
        sel = rd16(c, st + 244);
        n2 = rd32(c, st + 8);
        G = rd64(c, st + 16) + 24ull * (sel < n2 ? sel : 0);
        active = rd16(c, G + 16);
        if (active == 1) {
            uint64_t L = layer_at(c, rd16(c, rd64(c, G + 8)));
            if (eligible(c, L)) {
                sample_clip(c, L + 24);
                if (rd64(c, st + 208)) fail(c, ANIM_PASS_CALLBACK);
                scatter(c, L + 24, obj);
            }
        } else group_multi(c, G, active, obj);
    }
}

static void secondary(Ctx *c)
{
    uint64_t st = c->state, recs;
    uint32_t cap = rd32(c, st + 128), pend = rd8(c, st + 255), n, i;
    if ((cap < pend ? cap : pend) > 0) fail(c, ANIM_PASS_CALLBACK);
    wr8(c, st + 255, 0);
    n = rd32(c, st + 72);
    if ((int32_t)n < 0) fail(c, ANIM_PASS_ROOM);
    if (!n) return;
    if (n > 65536) fail(c, ANIM_PASS_ROOM);
    recs = rd64(c, st + 80);
    for (i = 0; i < n; i++) {
        uint64_t R = recs + 32ull * i;
        int32_t type, index;
        uint32_t idx, dn;
        wr16(c, R + 24, rd16(c, R + 24) & ~0x38u);
        type = (int16_t)rd16(c, R); index = (int16_t)rd16(c, R + 2);
        if (type == -1 || index == -1) continue;
        if (type) index += (int32_t)rd16(c, st + 174 + (uint64_t)(int64_t)(2 * type));
        idx = (uint32_t)index;
        dn = rd32(c, st + 160);
        if (rd32(c, rd64(c, st + 168) + 24ull * (idx < dn ? idx : 0) + 8)) fail(c, ANIM_PASS_CALLBACK);
    }
}

static void material(Ctx *c)
{
    uint64_t st = c->state, recs;
    uint32_t n, i;
    if ((int32_t)rd32(c, st + 192) <= 0) return;
    n = rd32(c, st + 104);
    if ((int32_t)n < 0) fail(c, ANIM_PASS_ROOM);
    if (!n) return;
    if (n > 65536) fail(c, ANIM_PASS_ROOM);
    recs = rd64(c, st + 112);
    for (i = 0; i < n; i++) {
        uint64_t R = recs + 168ull * i;
        int32_t type, index;
        uint32_t idx, dn;
        wr16(c, R + 160, rd16(c, R + 160) & ~0xeu);
        type = (int16_t)rd16(c, R); index = (int16_t)rd16(c, R + 2);
        if (type == -1 || index == -1) continue;
        idx = (uint32_t)index;
        dn = rd32(c, st + 192);
        if ((int32_t)rd32(c, rd64(c, st + 200) + 32ull * (idx < dn ? idx : 0) + 8) > 0) fail(c, ANIM_PASS_CALLBACK);
    }
}

/* ---- the answer's runs: the set bits of every private page's bitmap ---- */
static uint32_t list_runs(Ctx *c)
{
    AnimPassRun *runs = c->call->runs;
    uint32_t nr = 0, i, w, j;
#define EMIT(s_, e_) do { if (UNLIKELY(nr == ANIM_PASS_MAX_RUNS)) fail(c, ANIM_PASS_ROOM); \
        runs[nr].at = base + (s_); runs[nr].bytes = cur + (s_); runs[nr].n = (e_) - (s_); nr++; } while (0)
    for (i = 0; i < c->npages; i++) {
        Pg *p = &c->pages[i];
        const uint64_t *b = p->bits;
        const uint8_t *cur = p->cur;
        uint64_t carry = 0, base = p->pn << 12;   /* carry: a run is open across the word boundary */
        uint32_t st = 0;
        if (!b) continue;
        for (w = 0; w < 64; w += 4) {
#if HAVE_FUSED
            __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)(b + w));
            if (!carry && _mm256_testz_si256(v, v)) continue;
#endif
            for (j = w; j < w + 4; j++) {
                uint64_t x = b[j], t = x ^ ((x << 1) | carry);
                uint32_t o = j * 64;
                if (carry && t) { EMIT(st, o + (uint32_t)__builtin_ctzll(t)); t &= t - 1; }
                carry = x >> 63;
                while (t) {
                    uint32_t s0 = o + (uint32_t)__builtin_ctzll(t);
                    t &= t - 1;
                    if (t) { EMIT(s0, o + (uint32_t)__builtin_ctzll(t)); t &= t - 1; }
                    else st = s0;
                }
            }
        }
        if (carry) EMIT(st, PAGE);
    }
#undef EMIT
    return nr;
}

static NOINLINE uint32_t run_pass(Ctx *c)
{
    const AnimPassCall *call = c->call;
    c->state = rd64(c, call->model + 64);
    if (!c->state) return 0;
    if (rd64(c, call->bindings + 72)) fail(c, ANIM_PASS_CALLBACK);
    if (call->passes & 1) primary(c);
    if (call->passes & 2) secondary(c);
    if (call->passes & 4) material(c);
    return list_runs(c);
}

int anim_model_pass(const AnimPassCall *call, uint32_t *run_count, int *reason)
{
    Ctx c;
    uint32_t i;
    c.call = call; c.lib = call->library;
    c.img = call->image; c.img_base = call->image_base; c.img_bytes = call->image_bytes;
    c.store_next = call->store; c.store_end = call->store + ANIM_PASS_STORE_BYTES;
    c.npages = 0; c.fz = call->fz; c.reason = ANIM_PASS_DONE; c.clr_lo = c.clr_hi = 0;
    c.dummy.pn = ~0ull; c.dummy.cur = NULL; c.dummy.bits = NULL; c.dummy.view = NULL; c.dummy.sparse = 0;
    for (i = 0; i < TAB; i++) c.tab[i] = &c.dummy;
    c.bp[0] = c.bp[1] = &c.dummy;
    memset(c.srch, 0, sizeof c.srch); memset(c.evl, 0, sizeof c.evl);
    if (setjmp(c.jb)) {
        *run_count = 0;
        *reason = c.reason ? c.reason : ANIM_PASS_VALUE;
        return 0;
    }
    *run_count = run_pass(&c);
    *reason = ANIM_PASS_DONE;
    return 1;
}
