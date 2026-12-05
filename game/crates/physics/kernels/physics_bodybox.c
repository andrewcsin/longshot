#include "physics_bodybox.h"

#include <immintrin.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>

typedef unsigned char Byte;
typedef __m128 V;
typedef struct { __m128d xy, zz; } D3;

/* The fourth lane of a spatial vector duplicates a spatial component.
   No arithmetic or validity test depends on padding in a guest object. */
#define SHUF(v, w, z, y, x) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(w,z,y,x))
#define LANE(v, i) SHUF(v,i,i,i,i)
static inline V splat(float x) { return _mm_set1_ps(x); }
static inline float first(V v) { return _mm_cvtss_f32(v); }
static inline V xyz(V v) { return SHUF(v,2,2,1,0); }

#define READER(type, name) \
    static inline type name(const void *p) { type v; memcpy(&v, p, sizeof v); return v; }
READER(uint16_t, u16)
READER(uint32_t, u32)
READER(int32_t, i32)
READER(uint64_t, u64)
READER(float, f32)
READER(double, f64)
static inline float encoded(uint32_t x) { return f32(&x); }
static inline V load3(const void *p) {
    const Byte *b = p;
    __m128i xy = _mm_loadl_epi64((const __m128i *)b);
    return _mm_movelh_ps(_mm_castsi128_ps(xy), splat(f32(b + 8)));
}
static inline V pair(const void *p) {
    V v = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)p));
    return _mm_movelh_ps(v, v);
}
static inline void store3(Byte *p, V v) {
    _mm_storel_epi64((__m128i *)p, _mm_castps_si128(v));
    float z = first(LANE(v,2));
    memcpy(p+8,&z,4);
}
static inline V abs4(V v) { return _mm_andnot_ps(splat(-0.0f), v); }
static inline V neg4(V v) { return _mm_xor_ps(splat(-0.0f), v); }
static inline V select4(V mask, V yes, V no) {
    return _mm_or_ps(_mm_and_ps(mask, yes), _mm_andnot_ps(mask, no));
}
/* MINPS/MAXPS select their second operand on a tie. Combining the
   two orders preserves the specified sign when the operands are zeros. */
static inline V min4(V a, V b) {
    return _mm_or_ps(_mm_min_ps(a,b), _mm_min_ps(b,a));
}
static inline V max4(V a, V b) {
    return _mm_and_ps(_mm_max_ps(a,b), _mm_max_ps(b,a));
}
static inline int all3(V condition) { return (_mm_movemask_ps(condition) & 7) == 7; }

/* bad collects bits from invalid lanes until the commit decision. */
typedef struct { __m128i bad; } Numbers;
static inline V verify(Numbers *n, V v, int result) {
    if (!n) return v;
    __m128i mag = _mm_slli_epi32(_mm_castps_si128(v),1);
    /* Encodings from infinity through zero to the smallest normal form
       one wrapping interval after the sign has been shifted out. */
    __m128i biased = _mm_add_epi32(mag,_mm_set1_epi32(INT_MIN + 0x01000000));
    __m128i invalid = _mm_cmpgt_epi32(_mm_set1_epi32(INT_MIN + 0x02000000 + 2*result),biased);
    n->bad = _mm_or_si128(n->bad,_mm_and_si128(invalid,mag));
    return v;
}
#define IN(x) verify(n,(x),0)
#define RES(x) verify(n,(x),1)
#define ADD(a,b) RES(_mm_add_ps((a),(b)))
#define SUB(a,b) RES(_mm_sub_ps((a),(b)))
#define MUL(a,b) RES(_mm_mul_ps((a),(b)))
#define ROOT(a) RES(_mm_sqrt_ps(a))

static inline D3 widen(V a) {
    D3 d = { _mm_cvtps_pd(a), _mm_cvtps_pd(LANE(a,2)) };
    return d;
}
static inline D3 read_position(const Byte *s) {
    D3 d = { _mm_loadu_pd((const double *)(s+16)), _mm_set1_pd(f64(s+32)) };
    return d;
}
static inline D3 dplus(D3 a, D3 b) {
    D3 d = { _mm_add_pd(a.xy,b.xy), _mm_add_pd(a.zz,b.zz) }; return d;
}
static inline D3 dminus(D3 a, D3 b) {
    D3 d = { _mm_sub_pd(a.xy,b.xy), _mm_sub_pd(a.zz,b.zz) }; return d;
}
static inline V narrow(Numbers *n, D3 d) {
    return RES(_mm_movelh_ps(_mm_cvtpd_ps(d.xy), _mm_cvtpd_ps(d.zz)));
}
static inline __m128d step_corner(__m128d d, int upper) {
    __m128d zero = _mm_setzero_pd();
    __m128i add = _mm_castpd_si128(upper ? _mm_cmpge_pd(d,zero) : _mm_cmple_pd(d,zero));
    __m128i step = _mm_set1_epi64x(INT64_C(1) << 28);
    __m128i delta = _mm_sub_epi64(_mm_and_si128(add, _mm_slli_epi64(step,1)), step);
    return _mm_castsi128_pd(_mm_add_epi64(_mm_castpd_si128(d), delta));
}
static inline V outward(Numbers *n, D3 d, int upper) {
    D3 adjusted = { step_corner(d.xy, upper), step_corner(d.zz, upper) };
    return narrow(n, adjusted);
}

typedef struct { uint64_t address, length; } Span;
typedef struct {
    const PhysicsBodyBoxCall *call;
    Span body, reads[32], writes[4];
    int nr, nw, error;
} Memory;
static inline int overlaps(Span a, Span b) {
    return a.address < b.address + b.length && b.address < a.address + a.length;
}
static inline void *read_span(Memory *m, uint64_t address, uint64_t length) {
    Span s = {address,length};
    void *p = m->call->range(address,length);
    if (!p) { m->error = PHYSICS_BODYBOX_RANGE; return NULL; }
    if (overlaps(m->body,s)) { m->error = PHYSICS_BODYBOX_ALIAS; return NULL; }
    m->reads[m->nr++] = s;
    return p;
}
/* Only the second stream can introduce reads after a write reservation. */
static inline void *stream_read(Memory *m, uint64_t address, uint64_t length) {
    Span s = {address,length};
    for (int i=0; i<m->nw; ++i) {
        if (overlaps(m->writes[i],s)) {
            m->error = PHYSICS_BODYBOX_ALIAS;
            return NULL;
        }
    }
    return read_span(m,address,length);
}
static inline Byte *write_span(Memory *m, uint64_t address, uint64_t length) {
    Span s = {address,length};
    Byte *p = m->call->range(address,length);
    if (!p) { m->error = PHYSICS_BODYBOX_RANGE; return NULL; }
    if (overlaps(m->body,s)) goto alias;
    for (int i=0; i<m->nr; ++i) if (overlaps(m->reads[i],s)) goto alias;
    for (int i=0; i<m->nw; ++i) if (overlaps(m->writes[i],s)) goto alias;
    m->writes[m->nw++] = s;
    return p;
alias:
    m->error = PHYSICS_BODYBOX_ALIAS;
    return NULL;
}

typedef struct { V row[3], h, l; } Transform;
static inline V project(Numbers *n, const Transform *t, V v) {
    V x = MUL(t->row[0], LANE(v,0));
    V y = MUL(t->row[1], LANE(v,1));
    V z = MUL(t->row[2], LANE(v,2));
    return ADD(z, ADD(x,y));
}
static inline V sumsq(Numbers *n, V v) {
    V sq = MUL(v,v);
    /* Checked squares are nonnegative. If their final sum is finite,
       neither addition can have overflowed or produced a tiny value. */
    V sum = _mm_add_ps(LANE(sq,2),_mm_add_ps(LANE(sq,0),LANE(sq,1)));
    n->bad = _mm_or_si128(n->bad,_mm_castps_si128(_mm_cmpnle_ps(sum,splat(0x1.fffffep127f))));
    return sum;
}
static inline uint16_t speed_unsigned(int32_t x) {
    return (uint32_t)x < 65535u ? (uint16_t)x : UINT16_MAX;
}

static void speeds(Numbers *n, const Byte *state, V sf, V f, V cap, V added,
                   V time, uint16_t *sa, uint16_t *sb, uint16_t *sc) {
    V p = MUL(IN(load3(state+40)), xyz(sf));
    V len = _mm_sqrt_ps(sumsq(n,p));
    V v = IN(load3(state+52));
    V sq = MUL(v,v);
    V angular_sum = _mm_add_ps(LANE(sq,0),_mm_add_ps(LANE(sq,1),LANE(sq,2)));
    V wide = ROOT(ADD(angular_sum,added));
    /* len is nonnegative with positive zero, so a zero tie takes cap's sign. */
    V capped = _mm_min_ps(len,LANE(cap,0));
    V aw = MUL(LANE(sf,0), wide);
    V base = MUL(capped,f);
    V ab = _mm_unpacklo_ps(ADD(base,aw),base);
    V bias = splat(encoded(0x3f7fbe77));
    V raw = ADD(MUL(LANE(time,0),ab), bias);
    V rawc = ADD(MUL(splat(encoded(0x4722f8e0)),capped),bias);
    /* Capping A/B before conversion preserves their stored halves.
       Negative overflow converts to INT_MIN, which has the required low
       half for B. Either overflow in C must select the unsigned cap. */
    __m128i counts = _mm_cvttps_epi32(_mm_min_ps(raw,splat(65535)));
    *sa = speed_unsigned(_mm_cvtsi128_si32(counts));
    *sb = (uint16_t)_mm_cvtsi128_si32(_mm_srli_si128(counts,4));
    *sc = speed_unsigned(_mm_cvttss_si32(rawc));
}

/* For bounded inputs, products in a projection have magnitude below 2^64
   and lie on the 2^-87 grid. Neither sum can overflow or become tiny.
   Return nonzero lane bits for any nonzero magnitude outside the interval. */
static inline __m128i outside_power_range(V v, int exponent) {
    __m128i bits = _mm_castps_si128(v);
    __m128i mag = _mm_slli_epi32(bits,1);
    __m128i offset = _mm_set1_epi32((int32_t)(0x80000000u - ((127u-exponent)<<24)));
    __m128i bound = _mm_set1_epi32((int32_t)(0x80000000u + ((2u*exponent)<<24) - 1u));
    __m128i outside = _mm_cmpgt_epi32(_mm_add_epi32(mag,offset),bound);
    return _mm_and_si128(outside,mag);
}
static inline int any_bits(__m128i bits) {
    return _mm_movemask_epi8(_mm_cmpeq_epi32(bits,_mm_setzero_si128())) != 65535;
}
static inline __attribute__((always_inline)) void rotation(Numbers *n, Transform *t, V m, V o) {
    const V conjugate = _mm_castsi128_ps(_mm_set_epi32(0,INT_MIN,INT_MIN,INT_MIN));
    V q = _mm_xor_ps(o,conjugate);
    V a = MUL(SHUF(m,3,1,0,2), SHUF(q,3,0,2,1));
    V b = MUL(SHUF(m,0,2,3,1), SHUF(q,0,3,1,2));
    V c = MUL(SHUF(m,2,0,1,3), SHUF(q,2,1,3,0));
    V d = MUL(SHUF(m,1,3,2,0), SHUF(q,1,2,0,3));
    V u = _mm_xor_ps(SUB(SUB(a,b),ADD(c,d)),conjugate);
    V doubled = ADD(xyz(u),xyz(u));
    V diag = MUL(doubled,xyz(u));                     /* xx, yy, zz */
    V cross = MUL(SHUF(doubled,2,2,2,1),SHUF(u,1,1,0,0)); /* yx, zx, zy */
    V w = MUL(doubled,LANE(u,3));
    V sw = SHUF(w,0,0,1,2);
    V plus = ADD(cross,sw), minus = SUB(cross,sw);
    V diag0 = SUB(splat(1), SHUF(diag,0,0,2,2));
    V diagonals = SUB(diag0, SHUF(diag,1,1,0,1));
    t->row[0] = _mm_movelh_ps(_mm_unpacklo_ps(diagonals,plus), LANE(minus,1));
    t->row[1] = _mm_movelh_ps(_mm_unpacklo_ps(minus,LANE(diagonals,1)), LANE(plus,2));
    t->row[2] = _mm_movelh_ps(_mm_unpacklo_ps(LANE(plus,1),LANE(minus,2)), LANE(diagonals,2));
}
static inline int valid_double(__m128d a) {
    __m128d mag = _mm_andnot_pd(_mm_set1_pd(-0.0),a);
    __m128d tiny = _mm_cmplt_pd(mag,_mm_set1_pd(0x1p-1022));
    __m128d finite = _mm_cmple_pd(mag,_mm_set1_pd(0x1.fffffffffffffp1023));
    __m128d ok = _mm_andnot_pd(_mm_and_pd(tiny,_mm_cmpneq_pd(mag,_mm_setzero_pd())),finite);
    return _mm_movemask_pd(ok) == 3;
}
/* A double position is shifted only by widened singles. Cancellation
   against a nonzero single cannot produce a tiny double. Shifting by zero
   preserves the position, where an arithmetic result has a strict bound. */
static inline int position_ok(D3 p, V shift) {
    V hi = _mm_shuffle_ps(_mm_castpd_ps(p.xy),_mm_castpd_ps(p.zz),_MM_SHUFFLE(3,1,3,1));
    __m128i exp = _mm_and_si128(_mm_srli_epi32(_mm_castps_si128(hi),20),_mm_set1_epi32(2047));
    __m128i suspect = _mm_or_si128(_mm_cmpgt_epi32(_mm_set1_epi32(2),exp),
                                    _mm_cmpeq_epi32(exp,_mm_set1_epi32(2047)));
    if (!_mm_movemask_epi8(suspect)) return 1;
    if (!valid_double(p.xy) || !valid_double(p.zz)) return 0;
    __m128d smallest = _mm_set1_pd(0x1p-1022);
    __m128d sign = _mm_set1_pd(-0.0);
    int xy = _mm_movemask_pd(_mm_cmpeq_pd(_mm_andnot_pd(sign,p.xy),smallest));
    int z = _mm_movemask_pd(_mm_cmpeq_pd(_mm_andnot_pd(sign,p.zz),smallest));
    int unchanged = _mm_movemask_ps(_mm_cmpeq_ps(shift,_mm_setzero_ps()));
    return !((xy | (z<<2)) & unchanged);
}
static int rebuild(Numbers *n, Transform *t, V m, V o, V centre, D3 position) {
    /* In [2^-12,2^12), the quaternion products lie on the 2^-47
       grid, hence so do their sums. The matrix products then have
       magnitude below 2^54 and lie on a grid no finer than 2^-116. */
    __m128i far = _mm_or_si128(outside_power_range(m,12),outside_power_range(o,12));
    if (any_bits(far)) rotation(n,t,m,o);
    else rotation(NULL,t,m,o);
    V rc = project(n,t,centre);
    if (!position_ok(position,rc)) return 0;
    D3 p = dminus(position,widen(rc));
    t->h = narrow(n,p);
    t->l = narrow(n,dminus(p,widen(t->h)));
    return 1;
}

typedef struct { V lower, upper; } Box;
static inline Box bounds(Numbers *n, D3 p, V extent) {
    D3 e = widen(extent);
    Box b = { outward(n,dminus(p,e),0), outward(n,dplus(p,e),1) };
    return b;
}
static Box inline_box(Numbers *n, const Transform *t, V centre, V scale,
                      V factors, const Byte *sizes) {
    V bytes = _mm_set_ps(sizes[2],sizes[2],sizes[1],sizes[0]);
    V ex = MUL(MUL(xyz(factors),scale),bytes);
    V ex0 = abs4(MUL(t->row[0], LANE(ex,0)));
    V ex1 = abs4(MUL(t->row[1], LANE(ex,1)));
    V ex2 = abs4(MUL(t->row[2], LANE(ex,2)));
    V extent = ADD(ex2, ADD(ex0,ex1));
    V cap = _mm_castsi128_ps(_mm_cmpgt_epi32(_mm_castps_si128(extent),
                                              _mm_castps_si128(scale)));
    D3 p = dplus(dplus(widen(t->h),widen(t->l)),widen(project(n,t,centre)));
    return bounds(n,p,select4(cap,scale,extent));
}

static inline Box vertices(Numbers *n, const Transform *t, const Byte *points,
                           int32_t count, V initial) {
    Box b = {initial, neg4(initial)};
    __m128i far = _mm_or_si128(outside_power_range(t->row[0],32),
                               outside_power_range(t->row[1],32));
    far = _mm_or_si128(far,outside_power_range(t->row[2],32));
    if (!any_bits(far)) {
        Box fast = b;
        const Byte *p = points;
        for (int32_t i=0; i<count; ++i, p+=12) {
            V vertex = load3(p);
            far = _mm_or_si128(far,outside_power_range(vertex,32));
            V proj = project(NULL,t,vertex);
            fast.lower = min4(fast.lower,proj);
            fast.upper = max4(fast.upper,proj);
        }
        if (!any_bits(far)) return fast;
    }

    /* An extreme coordinate takes the fully checked projection path. */
    for (int j=0; j<3; ++j) IN(t->row[j]);
    for (int32_t i=0; i<count; ++i, points+=12) {
        V proj = project(n,t,IN(load3(points)));
        b.lower = min4(b.lower,proj);
        b.upper = max4(b.upper,proj);
    }
    return b;
}

static int shape_box(Memory *mem, Numbers *n, const Transform *t, uint64_t shape,
                     Box *box) {
    const PhysicsBodyBoxCall *call = mem->call;
    if (call->shape_box == PHYSICS_BODYBOX_SHAPE_BOX) {
        const Byte *radius = read_span(mem,shape+104,4);
        const Byte *frame = read_span(mem,shape+128,64);
        const Byte *bias = read_span(mem,call->constants+80,8);
        if (!radius || !frame || !bias) return mem->error;
        V rho = IN(splat(f32(radius)));
        V half = ADD(IN(_mm_set_ps(f32(frame+44), f32(frame+44),
                                   f32(frame+28), f32(frame+12))),rho);
        V axis[3];
        for (int j=0; j<3; ++j)
            axis[j] = project(n,t,IN(load3(frame+16*j)));
        V tr = project(n,t,IN(load3(frame+48)));
        V sum = ADD(tr,t->l);
        V hi = ADD(t->h,sum);
        V lo = SUB(sum,SUB(hi,t->h));
        V x = abs4(MUL(axis[0],LANE(half,0)));
        V y = abs4(MUL(axis[1],LANE(half,1)));
        V z = abs4(MUL(axis[2],LANE(half,2)));
        V extent = ADD(ADD(xyz(IN(pair(bias))),x),ADD(y,z));
        *box = bounds(n,dplus(widen(hi),widen(lo)),extent);
    } else if (call->shape_box == PHYSICS_BODYBOX_SHAPE_CONVEX) {
        const Byte *descriptor = read_span(mem,shape+56,8);
        const Byte *radius = read_span(mem,shape+104,6);
        if (!descriptor || !radius) return mem->error;
        int32_t count = i32(descriptor+4), disp = i32(descriptor);
        if (count < 0 || (count && !disp)) return PHYSICS_BODYBOX_RANGE;
        V low = IN(load3(call->vertex_initial)), high = neg4(low);
        if (count) {
            const Byte *v = read_span(mem,shape+56+(int64_t)disp,(uint64_t)count*12);
            if (!v) return mem->error;
            Box projected = vertices(n,t,v,count,low);
            low = projected.lower;
            high = projected.upper;
        }
        D3 p = dplus(widen(t->h),widen(t->l));
        V grow = MUL(IN(splat(f32(radius))),IN(splat(encoded((uint32_t)u16(radius+4)<<16))));
        box->lower = SUB(outward(n,dplus(p,widen(low)),0),grow);
        box->upper = ADD(outward(n,dplus(p,widen(high)),1),grow);
    } else if (call->shape_box == PHYSICS_BODYBOX_SHAPE_SEGMENT) {
        const Byte *descriptor = read_span(mem,shape+56,4);
        const Byte *radius = read_span(mem,shape+104,4);
        if (!descriptor || !radius) return mem->error;
        int32_t disp = i32(descriptor);
        if (!disp) return PHYSICS_BODYBOX_SHAPE;
        const Byte *v = read_span(mem,shape+56+(int64_t)disp,24);
        if (!v) return mem->error;
        V a = ADD(t->h,ADD(project(n,t,IN(load3(v))),t->l));
        V b = ADD(t->h,ADD(t->l,project(n,t,IN(load3(v+12)))));
        V rho = IN(splat(f32(radius)));
        box->lower = SUB(min4(a,b),rho);
        box->upper = ADD(max4(a,b),rho);
    } else {
        return PHYSICS_BODYBOX_SHAPE;
    }
    return 0;
}

typedef struct {
    Byte *header, *record;
    uint64_t address;
    uint32_t next;
} Append;
static int prepare_append(Memory *m, Append *a, uint64_t block, unsigned length,
                          const Append *earlier) {
    uint32_t h;
    if (earlier && earlier->header && earlier->address == block) {
        a->header = earlier->header;
        h = earlier->next;
    } else {
        a->header = write_span(m,block,4);
        if (!a->header) return m->error;
        h = u32(a->header);
    }
    unsigned used = h & 0xffff;
    if (used >= 4048) return PHYSICS_BODYBOX_FULL;
    a->address = block;
    a->next = h + 0x10010;
    a->record = write_span(m,block+32+used,length);
    return a->record ? 0 : m->error;
}
static int streams(Memory *m, int held, int meets, Append plan[2]) {
    uint64_t ctx = m->call->context;
    if (!ctx) return PHYSICS_BODYBOX_CONTEXT;
    if (!held) {
        const Byte *slot = read_span(m,ctx+1568,8);
        if (!slot) return m->error;
        int err = prepare_append(m,&plan[0],u64(slot),12,NULL);
        if (err) return err;
    }
    if (!meets) {
        const Byte *hs = stream_read(m,ctx+1888,8);
        if (!hs) return m->error;
        const int8_t *index = stream_read(m,u64(hs)+677,1);
        if (!index) return m->error;
        if (*index == -1) return 0;
        const Byte *es = stream_read(m,ctx+1896,8);
        if (!es) return m->error;
        uint64_t entries = u64(es);
        if (!entries) return 0;
        const Byte *entry = stream_read(m,entries+80*(int64_t)*index+32,8);
        if (!entry) return m->error;
        const Byte *writer = stream_read(m,u64(entry),8);
        if (!writer) return m->error;
        return prepare_append(m,&plan[1],u64(writer),16,&plan[0]);
    }
    return 0;
}
static inline int contains(Box a, Box b) {
    return all3(_mm_and_ps(_mm_cmpge_ps(a.upper,b.upper),_mm_cmpge_ps(b.lower,a.lower)));
}
static inline V factor(Numbers *n, Byte k, V s) {
    V byte = splat((float)k);
    V scaled = _mm_mul_ps(byte,splat(encoded(0x3b808081)));
    return MUL(_mm_add_ps(scaled,_mm_setzero_ps()),s);
}

static int update(const PhysicsBodyBoxCall *call, uint32_t *raised) {
    Memory mem;
    mem.call = call;
    mem.body = (Span){call->body,192};
    mem.nr = mem.nw = mem.error = 0;
    Byte *body = call->range(call->body,192);
    if (!body) return PHYSICS_BODYBOX_RANGE;
    const Byte *motion = read_span(&mem,call->motion+48,88);
    const Byte *state = read_span(&mem,call->state,88);
    const Byte *minimum = read_span(&mem,call->record+76,4);
    const Byte *given = read_span(&mem,call->previous,32);
    const Byte *g = read_span(&mem,call->constants+336,8);
    if (!motion || !state || !minimum || !given || !g) return mem.error;
    Numbers numbers = { _mm_setzero_si128() }, *n = &numbers;
    uint16_t flags = u16(body+92);
    int moving = (flags & 1024) != 0, inlined = (body[140] & 8) != 0;
    V scale = splat(encoded((uint32_t)u16(body+154)<<16));
    V centre = _mm_set_ps(f32(body+44), f32(body+44), f32(body+28), f32(body+12));
    V time = IN(pair(motion+16));
    V f = _mm_setzero_ps();
    V cap = _mm_setzero_ps();
    D3 position = read_position(state);
    Transform t;
    uint16_t sa=0, sb=0, sc=0;
    if (moving) {
        const Byte *limits = read_span(&mem,call->constants+96,8);
        const Byte *added = read_span(&mem,call->constants+640,8);
        if (!limits || !added) return mem.error;
        cap = pair(limits);
        f = factor(n,body[156],IN(scale));
        speeds(n,state,IN(pair(motion+48)),f,IN(LANE(cap,0)),IN(splat(f32(added))),time,&sa,&sb,&sc);
        if (!rebuild(n,&t,IN(_mm_loadu_ps((const float *)state)),IN(_mm_loadu_ps((const float *)(body+160))),
                IN(centre),position)) return PHYSICS_BODYBOX_FLOAT;
    } else {
        /* An empty convex set never projects a vertex. Its row checks
           are deferred until the descriptor supplies a positive count. */
        int convex = !inlined && call->shape_box == PHYSICS_BODYBOX_SHAPE_CONVEX;
        for (int i=0; i<3; ++i) {
            t.row[i] = load3(body+16*i);
            if (!convex) IN(t.row[i]);
        }
        t.h = IN(load3(body+48));
        t.l = IN(load3(body+64));
    }
    V gain = IN(pair(g));
    V mt = MUL(IN(pair(motion)),gain);
    V margin = max4(max4(SUB(IN(splat(f32(body+60))),mt),mt),IN(splat(f32(minimum))));
    Box shape;
    if (inlined) {
        const Byte *ex = read_span(&mem,call->constants+512,8);
        if (!ex) return mem.error;
        shape = inline_box(n,&t,IN(centre),IN(scale),IN(pair(ex)),body+157);
    } else {
        int err = shape_box(&mem,n,&t,u64(body+120),&shape);
        if (err) return err;
    }
    Box grown = { SUB(shape.lower,xyz(margin)), ADD(xyz(margin),shape.upper) };
    V lin = IN(load3(state+64));
    V ang = IN(SHUF(load3(state+76),0,0,2,1));
    V zero = _mm_setzero_ps();
    int still = all3(_mm_cmpeq_ps(_mm_or_ps(abs4(lin),abs4(ang)),zero));
    V turn = zero;
    V limit = pair(motion+56);
    if (!still) {
        V lin2 = sumsq(n,lin);
        V sweep = IN(pair(motion+72));
        turn = MUL(sweep, _mm_sqrt_ps(sumsq(n,ang)));
        V add;
        if (first(lin2) > 0) {
            if (!moving) {
                const Byte *limits = read_span(&mem,call->constants+96,8);
                if (!limits) return mem.error;
                cap = pair(limits);
                f = factor(n,body[156],IN(scale));
            }
            V reach = ADD(LANE(margin,0),scale);
            add = MUL(min4(MUL(sweep,_mm_sqrt_ps(lin2)),IN(cap)),f);
            if (!position_ok(position,reach)) return PHYSICS_BODYBOX_FLOAT;
            Box maximum = bounds(n,position,reach);
            grown.upper = min4(ADD(grown.upper,xyz(add)),maximum.upper);
            grown.lower = max4(SUB(grown.lower,xyz(add)),maximum.lower);
        } else {
            const Byte *bias = read_span(&mem,call->constants+80,8);
            if (!bias) return mem.error;
            add = IN(pair(bias));
        }
        margin = ADD(margin,add);
        V spin = MUL(xyz(sweep),ang);
        const Byte *cf = read_span(&mem,call->record+32,4);
        if (!cf) return mem.error;
        uint32_t collision = u32(cf);
        if ((collision & 0x380) == 0x80) {
            V len = _mm_sqrt_ps(sumsq(n,spin));
            V mid = MUL(xyz(gain),spin), half = MUL(xyz(gain),len);
            grown.upper = ADD(grown.upper, ADD(mid,half));
            grown.lower = ADD(grown.lower, SUB(mid,half));
        } else {
            if (collision & (1u<<17)) {
                V l = IN(LANE(limit,0));
                V threshold = MUL(splat(encoded(0x3c33abb1)),MUL(l,l));
                if (first(lin2) > first(threshold)) return PHYSICS_BODYBOX_SWEEP;
            }
            grown.upper = max4(grown.upper,ADD(grown.upper,spin));
            grown.lower = min4(grown.lower,ADD(grown.lower,spin));
        }
    }
    /* Pack A, A2, B, B2. Truncation first leaves (-1,0) unsaturated. */
    V summed = ADD(turn,margin);
    V values = MUL(_mm_movelh_ps(summed,margin),time);
    int qc = _mm_movemask_ps(_mm_or_ps(_mm_cmple_ps(values,splat(-1)),
                                       _mm_cmpge_ps(values,splat(65536))));
    V clamped = _mm_min_ps(_mm_max_ps(values,zero),splat(65535));
    uint16_t ma = (uint16_t)_mm_cvttss_si32(clamped);
    uint16_t mb = (uint16_t)_mm_cvttss_si32(LANE(clamped,2));
    Box stored = { IN(_mm_set_ps(f32(body+108),f32(body+108),f32(body+116),f32(body+112))),
                   IN(load3(body+96)) };
    Box prev = { IN(load3(given)), IN(load3(given+16)) };
    int early = 0;
    if (!still) {
        V slack = IN(splat(f32(motion+32)));
        if (first(slack) > 0) {
            V bound = xyz(MUL(IN(limit),slack));
            V other = abs4(IN(SHUF(load3(state+52),0,0,2,1)));
            if (all3(_mm_and_ps(_mm_cmpgt_ps(bound,other),_mm_cmpgt_ps(bound,abs4(ang))))) {
                early = contains(stored,grown) && contains(prev,grown);
                if (!early) {
                    grown.upper = ADD(grown.upper,slack);
                    grown.lower = SUB(grown.lower,slack);
                }
            }
        }
    }
    if (any_bits(n->bad)) return PHYSICS_BODYBOX_FLOAT;
    Append plan[2] = {{0}};
    int store_box = 0;
    if (!early) {
        int held = contains(stored,shape);
        int meets = all3(_mm_and_ps(_mm_cmpge_ps(prev.upper,grown.lower),
                                    _mm_cmpge_ps(grown.upper,prev.lower)));
        int err = streams(&mem,held,meets,plan);
        if (err) return err;
        store_box = !still || !all3(_mm_and_ps(_mm_cmpeq_ps(stored.lower,grown.lower),
                                                _mm_cmpeq_ps(stored.upper,grown.upper)));
    }

    /* Commit only after all reads, numeric checks and stream reservations. */
    memcpy(body+76,&sa,2);
    memcpy(body+78,&sb,2);
    memcpy(body+94,&sc,2);
    if (moving) {
        for (int j=0; j<3; ++j) store3(body+16*j,t.row[j]);
        store3(body+48,t.h);
        store3(body+64,t.l);
    }
    memcpy(body+148,&ma,2);
    memcpy(body+150,&mb,2);
    if (plan[0].header) {
        uint32_t words[3] = {0x03000010,4,u32(body+88)};
        memcpy(plan[0].record,words,12);
        memcpy(plan[0].header,&plan[0].next,4);
    }
    if (plan[1].header) {
        uint32_t words[2] = {0x04000010,13};
        memcpy(plan[1].record,words,8);
        memcpy(plan[1].record+8,body+176,8);
        memcpy(plan[1].header,&plan[1].next,4);
    }
    if (store_box) {
        flags |= 16;
        memcpy(body+92,&flags,2);
        store3(body+96,grown.upper);
        float lower_z = first(LANE(grown.lower,2));
        memcpy(body+108,&lower_z,4);
        _mm_storel_epi64((__m128i *)(body+112),_mm_castps_si128(grown.lower));
    }
    *raised = qc ? PHYSICS_BODYBOX_QC : 0;
    return PHYSICS_BODYBOX_DONE;
}

int physics_bodybox(const PhysicsBodyBoxCall *call, uint32_t *raised) {
    unsigned csr = _mm_getcsr();
    *raised = 0;
    int answer = update(call,raised);
    _mm_setcsr(csr);
    return answer;
}
