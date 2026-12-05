/* Placement index and entry table for an effect resource.
   Behaviour: SPEC.md. Calls and declines: INTERFACE.md. */
#include "vfx_create.h"

#include <emmintrin.h>
#include <stdint.h>
#include <string.h>

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

enum {
    VFX_MAX = 512,
    HASH_BITS = 10,
    HASH_N = 1 << HASH_BITS,
    HASH_MASK = HASH_N - 1
};

typedef uint64_t __attribute__((__may_alias__, __aligned__(1))) ua64;
typedef uint32_t __attribute__((__may_alias__, __aligned__(1))) ua32;
typedef uint16_t __attribute__((__may_alias__, __aligned__(1))) ua16;

typedef struct {
    uint64_t key;
    uint64_t item;
    uint32_t slot;
} Rec;

typedef struct {
    uint64_t a;
    uint64_t n;
} Span;

typedef struct {
    uint64_t ps[VFX_MAX];
    uint64_t keys[VFX_MAX];
    Rec rec[VFX_MAX];
    const uint8_t *hp[VFX_MAX];
    uint32_t order[VFX_MAX];
    uint32_t stamp[HASH_N];
    uint64_t hkey[HASH_N];
    uint32_t gen;
} Scratch;

static _Thread_local Scratch tl_scratch;
static _Thread_local uint32_t hs_stamp[64];
static _Thread_local uint64_t hs_key[64];
static _Thread_local uint32_t hs_gen;

static inline uint64_t ld64(const void *p) { return *(const ua64 *)p; }
static inline int32_t ldi32(const void *p) { return (int32_t)(*(const ua32 *)p); }
static inline uint32_t ldu32(const void *p) { return *(const ua32 *)p; }

static inline void st64(void *p, uint64_t v) { *(ua64 *)p = v; }
static inline void st32(void *p, uint32_t v) { *(ua32 *)p = v; }
static inline void st16(void *p, uint16_t v) { *(ua16 *)p = v; }
static inline void st8(void *p, uint8_t v) { *(uint8_t *)p = v; }

#if defined(__AVX2__)
/* Ask for the output lines exclusive while the sort runs, so the later stores
   do not wait on a fill. */
static void prefetch_w(const void *p, uint64_t n) {
    const char *b = (const char *)p;
    if (!b || n == 0) return;
    for (uint64_t o = 0; o < n; o += 64) __asm__ volatile("prefetchw (%0)" ::"r"(b + o));
}
#endif

static inline int done(int *why) {
    *why = CREATE_DONE;
    return 1;
}

static inline int nope(int *why, int reason) {
    *why = reason;
    return 0;
}

static inline int ov(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) {
    if (an == 0 || bn == 0) return 0;
    uint64_t ae = a + an;
    uint64_t be = b + bn;
    if (UNLIKELY(ae < a || be < b)) return 1;
    return a < be && b < ae;
}

static int hits(const Span *w, int nw, uint64_t a, uint64_t n) {
    for (int i = 0; i < nw; i++) {
        if (ov(w[i].a, w[i].n, a, n)) return 1;
    }
    return 0;
}

static int self_ov(const Span *w, int nw) {
    for (int i = 0; i < nw; i++) {
        for (int j = i + 1; j < nw; j++) {
            if (ov(w[i].a, w[i].n, w[j].a, w[j].n)) return 1;
        }
    }
    return 0;
}

/* Item keys are accepted as a group when their span misses every write. */
static int items_hit(const Span *w, int nw, const uint64_t *ps, int n, uint64_t lo, uint64_t hi) {
    if (n <= 0) return 0;
    if (hi >= lo && hi <= ~0ull - 7) {
        uint64_t inb = (hi - lo) + 8;
        int touch = 0;
        for (int i = 0; i < nw; i++) {
            if (ov(w[i].a, w[i].n, lo, inb)) {
                touch = 1;
                break;
            }
        }
        if (!touch) return 0;
    }
    for (int j = 0; j < n; j++) {
        if (ps[j] > ~0ull - 7) return 1;
        for (int i = 0; i < nw; i++) {
            if (ov(w[i].a, w[i].n, ps[j], 8)) return 1;
        }
    }
    return 0;
}

__attribute__((noinline)) static int gather_each(CreateRange range, const uint64_t *ps,
                                                 const uint8_t **hp, uint64_t *keys, int n) {
    for (int i = 0; i < n; i++) {
        void *p = range(ps[i], 8);
        if (!p) return 0;
        hp[i] = p;
    }
    for (int i = 0; i < n; i++) {
        _mm_prefetch((const char *)hp[i], _MM_HINT_T0);
    }
    int i = 0;
    for (; i + 3 < n; i += 4) {
        keys[i] = ld64(hp[i]);
        keys[i + 1] = ld64(hp[i + 1]);
        keys[i + 2] = ld64(hp[i + 2]);
        keys[i + 3] = ld64(hp[i + 3]);
    }
    for (; i < n; i++) keys[i] = ld64(hp[i]);
    return 1;
}

/* First-seen order. Key 0 is never stored, so an empty slot is a stamp miss.
   The bench is at most 40 items, so those calls use a 64-slot table that stays
   in L1. Larger lists use the full table. */
static int dedup_tab(uint32_t *stamp, uint64_t *hkey, uint32_t *genp, int bits,
                     const uint64_t *keys, const uint64_t *ps, int n, Rec *rec) {
    uint32_t gen = ++*genp;
    uint32_t mask = (1u << bits) - 1u;
    if (gen == 0) {
        memset(stamp, 0, (size_t)(mask + 1u) * sizeof stamp[0]);
        gen = ++*genp;
    }
    int kept = 0;
    for (int i = 0; i < n; i++) {
        uint64_t k = keys[i];
        if (k == 0) continue;
        uint32_t h = (uint32_t)((k * 0x9E3779B97F4A7C15ull) >> (64 - bits));
        for (;;) {
            if (LIKELY(stamp[h] != gen)) {
                stamp[h] = gen;
                hkey[h] = k;
                rec[kept].key = k;
                rec[kept].item = ps[i];
                rec[kept].slot = (uint32_t)i;
                kept++;
                break;
            }
            if (hkey[h] == k) break;
            h = (h + 1u) & mask;
        }
    }
    return kept;
}

static int dedup(Scratch *sc, const uint64_t *keys, const uint64_t *ps, int n, Rec *rec) {
    if (n <= 40) return dedup_tab(hs_stamp, hs_key, &hs_gen, 6, keys, ps, n, rec);
    return dedup_tab(sc->stamp, sc->hkey, &sc->gen, HASH_BITS, keys, ps, n, rec);
}

static void sort_desc(const Rec *rec, int n, uint32_t *order) {
    for (int i = 0; i < n; i++) order[i] = (uint32_t)i;
    for (int i = 1; i < n; i++) {
        uint32_t t = order[i];
        uint64_t tk = rec[t].key;
        int j = i;
        while (j > 0 && rec[order[j - 1]].key < tk) {
            order[j] = order[j - 1];
            --j;
        }
        order[j] = t;
    }
}

static void write_ordered(uint8_t *base, const Rec *a, const uint32_t *order, int n) {
    for (int i = 0; i < n; i++) {
        const Rec *r = &a[order[i]];
        uint8_t *p = base + (uint64_t)i * CREATE_RECORD_SIZE;
        st64(p + CREATE_REC_KEY, r->key);
        st64(p + CREATE_REC_ITEM, r->item);
    }
}

/* Prefetch every item line. Returns the host base, or NULL when the items are not one span. */
static const uint8_t *bind_span(Scratch *sc, CreateRange range, int n, uint64_t lo, uint64_t hi) {
    if (hi > ~0ull - 7) return NULL;
    uint64_t nbytes = (hi - lo) + 8;
    if (nbytes > (1u << 20)) return NULL;
    void *base = range(lo, nbytes);
    if (!base) return NULL;
    const uint8_t *b = base;
    const uint8_t **hp = sc->hp;
    for (int i = 0; i < n; i++) {
        const uint8_t *p = b + (sc->ps[i] - lo);
        hp[i] = p;
        _mm_prefetch((const char *)p, _MM_HINT_T0);
    }
    return b;
}

static void load_bound(Scratch *sc, int n) {
    const uint8_t **hp = sc->hp;
    uint64_t *keys = sc->keys;
    int i = 0;
    for (; i + 3 < n; i += 4) {
        keys[i] = ld64(hp[i]);
        keys[i + 1] = ld64(hp[i + 1]);
        keys[i + 2] = ld64(hp[i + 2]);
        keys[i + 3] = ld64(hp[i + 3]);
    }
    for (; i < n; i++) keys[i] = ld64(hp[i]);
}

int vfx_create_index(const CreateIndexCall *call, int *why) {
    Scratch *sc = &tl_scratch;
    int32_t n = call->count;
    if (UNLIKELY(n <= 0)) return nope(why, CREATE_SHAPE);

    CreateRange range = call->range;
    CreateRange storefn = call->store;
    void *lp = range(call->list, 16);
    if (UNLIKELY(!lp)) return nope(why, CREATE_RANGE);

    const uint8_t *lb = lp;
    uint64_t S = ld64(lb + CREATE_LIST_ITEMS);
    int32_t lcount = ldi32(lb + CREATE_LIST_COUNT);
    int32_t stride = ldi32(lb + CREATE_LIST_STRIDE);
    int64_t span = (int64_t)lcount * (int64_t)stride;
    if (span == 0) return done(why);
    if (UNLIKELY(stride != 8 || lcount != n || n > VFX_MAX)) return nope(why, CREATE_SHAPE);

    uint64_t sbytes = (uint64_t)n * 8u;
    if (UNLIKELY(S + sbytes < S)) return nope(why, CREATE_SHAPE);

    void *sp = range(S, sbytes);
    if (UNLIKELY(!sp)) return nope(why, CREATE_RANGE);
    const uint8_t *sb = sp;
    for (uint64_t o = 0; o < sbytes; o += 64) {
        _mm_prefetch((const char *)sb + o, _MM_HINT_T0);
    }
    void *header_p = range(call->header, 8);

    uint64_t lo = ~0ull, hi = 0;
    uint64_t *ps = sc->ps;
    for (int i = 0; i < n; i++) {
        uint64_t p = ld64(sb + (uint64_t)i * 8u);
        ps[i] = p;
        lo = p < lo ? p : lo;
        hi = p > hi ? p : hi;
    }

    const uint8_t *bound = bind_span(sc, range, n, lo, hi);
    uint64_t D = 0;
    void *p_rec = NULL;
    void *p_idx = NULL;
    int alias_maybe = 1;
    uint64_t T = call->table;
    if (bound) {
        /* Item lines are in flight. Translate the outputs before touching them. */
        if (header_p) {
            D = ld64(header_p);
            uint64_t rbytes = (uint64_t)CREATE_RECORD_SIZE * (uint64_t)n;
            uint64_t ibytes = 2ull * (uint64_t)n;
            if (T + rbytes >= T && D + ibytes >= D) {
                Span w[2];
                w[0].a = T;
                w[0].n = rbytes;
                w[1].a = D;
                w[1].n = ibytes;
                alias_maybe = self_ov(w, 2) || hits(w, 2, call->list, 16) || hits(w, 2, S, sbytes) ||
                              hits(w, 2, call->header, 8) || items_hit(w, 2, ps, n, lo, hi);
                p_rec = storefn(T, rbytes);
                p_idx = storefn(D, ibytes);
            }
        }
        load_bound(sc, n);
#if defined(__AVX2__)
        if (p_rec) prefetch_w(p_rec, (uint64_t)CREATE_RECORD_SIZE * (uint64_t)n);
        if (p_idx) prefetch_w(p_idx, 2ull * (uint64_t)n);
#endif
    } else if (UNLIKELY(!gather_each(range, ps, sc->hp, sc->keys, n))) {
        return nope(why, CREATE_RANGE);
    }

    int kept = dedup(sc, sc->keys, ps, n, sc->rec);
    if (kept == 0) return done(why);
    if (UNLIKELY(!header_p)) return nope(why, CREATE_RANGE);
    if (!bound) D = ld64(header_p);

    uint64_t rbytes = (uint64_t)CREATE_RECORD_SIZE * (uint64_t)kept;
    uint64_t ibytes = 2ull * (uint64_t)kept;
    if (UNLIKELY(T + rbytes < T || D + ibytes < D)) return nope(why, CREATE_SHAPE);

    if (alias_maybe) {
        Span w[2];
        w[0].a = T;
        w[0].n = rbytes;
        w[1].a = D;
        w[1].n = ibytes;
        if (UNLIKELY(self_ov(w, 2) || hits(w, 2, call->list, 16) || hits(w, 2, S, sbytes) ||
                     hits(w, 2, call->header, 8) || items_hit(w, 2, ps, n, lo, hi))) {
            return nope(why, CREATE_ALIAS);
        }
    }

    if (!p_rec) p_rec = storefn(T, rbytes);
    if (!p_idx) p_idx = storefn(D, ibytes);
    if (UNLIKELY(!p_rec || !p_idx)) return nope(why, CREATE_STORE);
    sort_desc(sc->rec, kept, sc->order);
    write_ordered(p_rec, sc->rec, sc->order, kept);
    {
        uint8_t *ib = p_idx;
        const Rec *a = sc->rec;
        const uint32_t *ord = sc->order;
        for (int i = 0; i < kept; i++) {
            st16(ib + (uint64_t)i * 2u, (uint16_t)a[ord[i]].slot);
        }
    }
    return done(why);
}

int vfx_create_entries(const CreateEntriesCall *call, int *why) {
    Scratch *sc = &tl_scratch;
    CreateRange range = call->range;
    CreateRange storefn = call->store;
    uint64_t O = call->owner;
    if (UNLIKELY(O > ~0ull - CREATE_OBJ_BUSY)) return nope(why, CREATE_SHAPE);

    uint32_t cap;
    int32_t k0;
    uint64_t T = 0;
    int have_T = 0;
    /* Owner fields the routine reads, plus the gap between them when it is mapped. */
    void *op = range(O + CREATE_OBJ_TABLE, 28);
    if (op) {
        const uint8_t *ob = op;
        T = ld64(ob);
        cap = ldu32(ob + (CREATE_OBJ_CAPACITY - CREATE_OBJ_TABLE));
        k0 = ldi32(ob + (CREATE_OBJ_KEPT - CREATE_OBJ_TABLE));
        have_T = 1;
    } else {
        void *cap_p = range(O + CREATE_OBJ_CAPACITY, 4);
        if (UNLIKELY(!cap_p)) return nope(why, CREATE_RANGE);
        void *kept_p = range(O + CREATE_OBJ_KEPT, 4);
        if (UNLIKELY(!kept_p)) return nope(why, CREATE_RANGE);
        cap = ldu32(cap_p);
        k0 = ldi32(kept_p);
    }
    if (UNLIKELY(k0 < 0 || (uint32_t)k0 > cap)) return nope(why, CREATE_SHAPE);

    void *lp = range(call->list, 16);
    if (UNLIKELY(!lp)) return nope(why, CREATE_RANGE);
    const uint8_t *lb = lp;
    uint64_t S = ld64(lb + CREATE_LIST_ITEMS);
    int32_t lcount = ldi32(lb + CREATE_LIST_COUNT);
    int32_t stride = ldi32(lb + CREATE_LIST_STRIDE);
    int64_t span = (int64_t)lcount * (int64_t)stride;

    int n = 0;
    if (span != 0) {
        if (UNLIKELY(stride != 8 || lcount <= 0 || lcount > VFX_MAX)) return nope(why, CREATE_SHAPE);
        n = lcount;
    }

    uint64_t sbytes = (uint64_t)n * 8u;
    uint64_t lo = 0, hi = 0;
    if (n > 0) {
        if (UNLIKELY(S + sbytes < S)) return nope(why, CREATE_SHAPE);
        void *sp = range(S, sbytes);
        if (UNLIKELY(!sp)) return nope(why, CREATE_RANGE);
        const uint8_t *sb = sp;
        for (uint64_t o = 0; o < sbytes; o += 64) _mm_prefetch((const char *)sb + o, _MM_HINT_T0);
        lo = ~0ull;
        hi = 0;
        for (int i = 0; i < n; i++) {
            uint64_t p = ld64(sb + (uint64_t)i * 8u);
            sc->ps[i] = p;
            lo = p < lo ? p : lo;
            hi = p > hi ? p : hi;
        }
    }

    const uint8_t *bound = NULL;
    if (n > 0) bound = bind_span(sc, range, n, lo, hi);

    void *p_ready = NULL;
    void *p_busy = NULL;
    void *p_rec = NULL;
    void *p_kept = NULL;
    uint64_t spec_bytes = 0;
    if (bound) {
        p_ready = storefn(O + CREATE_OBJ_READY, 2);
        p_busy = storefn(O + CREATE_OBJ_BUSY, 1);
        p_kept = storefn(O + CREATE_OBJ_KEPT, 4);
        uint64_t spec_n = (uint64_t)k0 + (uint64_t)n;
        if (spec_n > cap) spec_n = cap;
        if (spec_n > 0 && have_T) {
            spec_bytes = spec_n * (uint64_t)CREATE_RECORD_SIZE;
            if (T + spec_bytes >= T) p_rec = storefn(T, spec_bytes);
            else spec_bytes = 0;
        }
        load_bound(sc, n);
#if defined(__AVX2__)
        if (p_rec) prefetch_w(p_rec, spec_bytes);
#endif
    } else if (n > 0) {
        if (UNLIKELY(!gather_each(range, sc->ps, sc->hp, sc->keys, n))) return nope(why, CREATE_RANGE);
    }

    int fresh = 0;
    if (n > 0) fresh = dedup(sc, sc->keys, sc->ps, n, sc->rec);
    if (fresh > 0 && UNLIKELY(k0 > INT32_MAX - fresh)) return nope(why, CREATE_SHAPE);
    int32_t final = (int32_t)(k0 + fresh);
    if (UNLIKELY((uint32_t)final > cap)) return nope(why, CREATE_SHAPE);

    int need_T = fresh > 0 || k0 > 0;
    if (need_T && !have_T) {
        void *tp = range(O + CREATE_OBJ_TABLE, 8);
        if (UNLIKELY(!tp)) return nope(why, CREATE_RANGE);
        T = ld64(tp);
        have_T = 1;
    }

    uint64_t body = 0;
    if (fresh > 0) body = (uint64_t)CREATE_RECORD_SIZE * (uint64_t)final;
    else if (k0 > 0) body = (uint64_t)CREATE_RECORD_SIZE * (uint64_t)k0;
    if (body && UNLIKELY(T + body < T)) return nope(why, CREATE_SHAPE);
    if (fresh == 0 && k0 > 0) {
        if (UNLIKELY(!range(T, body))) return nope(why, CREATE_RANGE);
    }

    Span w[4];
    int nw = 0;
    w[nw].a = O + CREATE_OBJ_READY;
    w[nw].n = 2;
    nw++;
    w[nw].a = O + CREATE_OBJ_BUSY;
    w[nw].n = 1;
    nw++;
    if (fresh > 0) {
        w[nw].a = O + CREATE_OBJ_KEPT;
        w[nw].n = 4;
        nw++;
        w[nw].a = T;
        w[nw].n = body;
        nw++;
    }
    if (UNLIKELY(self_ov(w, nw))) return nope(why, CREATE_ALIAS);

    uint64_t kept_a = O + CREATE_OBJ_KEPT;
    Span reads[6];
    int nr = 0;
    reads[nr].a = call->list;
    reads[nr].n = 16;
    nr++;
    reads[nr].a = O + CREATE_OBJ_CAPACITY;
    reads[nr].n = 4;
    nr++;
    reads[nr].a = kept_a;
    reads[nr].n = 4;
    nr++;
    if (n > 0) {
        reads[nr].a = S;
        reads[nr].n = sbytes;
        nr++;
    }
    if (need_T) {
        reads[nr].a = O + CREATE_OBJ_TABLE;
        reads[nr].n = 8;
        nr++;
    }
    if (fresh == 0 && k0 > 0) {
        reads[nr].a = T;
        reads[nr].n = body;
        nr++;
    }
    for (int i = 0; i < nw; i++) {
        for (int j = 0; j < nr; j++) {
            /* Kept's counter is a read-modify-write, not an alias with itself. */
            if (w[i].a == kept_a && w[i].n == 4 && reads[j].a == kept_a && reads[j].n == 4) continue;
            if (ov(w[i].a, w[i].n, reads[j].a, reads[j].n)) return nope(why, CREATE_ALIAS);
        }
    }
    if (n > 0 && UNLIKELY(items_hit(w, nw, sc->ps, n, lo, hi))) return nope(why, CREATE_ALIAS);

    if (!p_ready) p_ready = storefn(O + CREATE_OBJ_READY, 2);
    if (!p_busy) p_busy = storefn(O + CREATE_OBJ_BUSY, 1);
    if (UNLIKELY(!p_ready || !p_busy)) return nope(why, CREATE_STORE);

    if (fresh > 0) {
        if (!p_kept) p_kept = storefn(kept_a, 4);
        int rec_ok = p_rec && spec_bytes >= body;
        if (!rec_ok) p_rec = storefn(T, body);
        if (UNLIKELY(!p_kept || !p_rec)) return nope(why, CREATE_STORE);
        sort_desc(sc->rec, fresh, sc->order);
        st32(p_kept, (uint32_t)final);
        write_ordered((uint8_t *)p_rec, sc->rec, sc->order, fresh);
    }
    st16(p_ready, 1);
    st8(p_busy, 0);
    return done(why);
}
