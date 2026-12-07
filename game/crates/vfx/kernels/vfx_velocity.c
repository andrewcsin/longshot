#include "vfx_velocity.h"
#include <string.h>

#if !defined(__FMA__) || !defined(__AVX2__)
int vfx_velocity(const VelocityCall *call, VelocityResult *result, int *reason)
{
    (void)call;
    (void)result;
    *reason = VELOCITY_ISA;
    return 0;
}
#else
#include <immintrin.h>

#define INLINE static inline __attribute__((always_inline))

typedef __m128 Vec;
typedef const unsigned char *View;
typedef struct {
    const VelocityCall *call;
    uint64_t frame, state;
} Memory;

INLINE uint64_t u64(View p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}
INLINE uint32_t u32(View p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
INLINE float scalar(View p)
{
    float v;
    memcpy(&v, p, 4);
    return v;
}
INLINE Vec triple(View p)
{
    return _mm_setr_ps(scalar(p), scalar(p+4), scalar(p+8), 0);
}
INLINE int overlaps(uint64_t a, unsigned n, uint64_t b, unsigned m)
{
    return a - b + (n-1u) < (uint64_t)n + m - 1;
}

#define DECLINE(r) do { *reason = (r); return 0; } while (0)
/* Both protected intervals are known before any ordinary input is resolved. */
#define GUARD(addr, n) do { \
    if (overlaps((addr), (n), mem.frame, 0x140) || \
        overlaps((addr), (n), mem.state, 16)) DECLINE(VELOCITY_ALIAS); \
} while (0)
#define FETCH(name, address, n) \
    uint64_t name##_addr = (address); \
    GUARD(name##_addr, n); \
    View name = call->read(name##_addr, (n)); \
    if (!name) DECLINE(VELOCITY_RANGE)

typedef struct { uint32_t a, b, c, d; } Random;
INLINE float draw(Random *g)
{
    uint32_t m = (g->a & 0x7fffffff) ^ g->b ^ g->c;
    uint32_t x = m ^ (m << 1);
    uint32_t y = g->d ^ (g->d >> 1) ^ x;
    uint32_t mask = 0u - (y & 1);
    g->a = g->b;
    g->b = g->c ^ (mask & 2406486510u);
    g->c = x ^ (y << 10) ^ (mask & 4235788063u);
    g->d = y;
    uint32_t t = g->a + (g->c >> 8);
    uint32_t word = t ^ y ^ ((0u - (t & 1)) & 932445695u);
    return (float)(word >> 8) * 0x1p-24f;
}

INLINE Vec splat(float x) { return _mm_set1_ps(x); }
#define LANE(v,i) _mm_shuffle_ps((v),(v),_MM_SHUFFLE(i,i,i,i))
INLINE Vec next(Vec v) { return _mm_shuffle_ps(v,v,_MM_SHUFFLE(3,0,2,1)); }
INLINE Vec prev(Vec v) { return _mm_shuffle_ps(v,v,_MM_SHUFFLE(3,1,0,2)); }
INLINE Vec neg(Vec v) { return _mm_xor_ps(v,splat(-0.f)); }
INLINE Vec spatial(Vec v) { return _mm_blend_ps(v,_mm_setzero_ps(),8); }

typedef struct {
    unsigned fz, strict;
    __m128i boundary;
} Math;

/* DAZ implements guest input flushing. Leave result flushing disabled so
   the rounded minimum normal is observable, including in discarded lanes. */
INLINE Vec checked(Math *m, Vec v)
{
    if (m->fz) {
        __m128i bits = _mm_castps_si128(v);
        __m128i magnitude2 = _mm_add_epi32(bits,bits);
        m->boundary = _mm_or_si128(m->boundary,
            _mm_cmpeq_epi32(magnitude2, _mm_set1_epi32(0x01000000)));
    }
    return v;
}

INLINE unsigned bits(float x)
{
    unsigned b;
    memcpy(&b,&x,4);
    return b;
}
INLINE float number(unsigned b)
{
    float x;
    memcpy(&x,&b,4);
    return x;
}

enum { ADD, SUB, MUL, DIVIDE, FUSED, ROOT };
static __attribute__((noinline,cold)) Vec repair(Vec v, Vec a, Vec b, Vec c, int op, unsigned fz)
{
    for (unsigned i=0; i<4; ++i) {
        if ((bits(v[i]) & 0x7fffffffu) <= 0x7f800000u) continue;
        unsigned arg[3] = {bits(a[i]),bits(b[i]),bits(c[i])};
        unsigned count = op == FUSED ? 3 : op == ROOT ? 1 : 2;
        unsigned choice = 0x7fc00000;
        for (unsigned j=count; j--;) {
            if ((arg[j] & 0x7fffffff) > 0x7f800000) choice = arg[j] | 0x400000;
        }
        if (op == FUSED && (arg[0] & 0x7fffffff) > 0x7f800000) {
            unsigned u = arg[1] & 0x7fffffff, w = arg[2] & 0x7fffffff;
            unsigned zeroLimit = fz ? 0x7fffff : 0;
            if ((u <= zeroLimit && w == 0x7f800000) ||
                (w <= zeroLimit && u == 0x7f800000)) choice = 0x7fc00000;
        }
        for (unsigned j=count; j--;) {
            unsigned mag = arg[j] & 0x7fffffff;
            if (mag > 0x7f800000 && mag < 0x7fc00000) choice = arg[j] | 0x400000;
        }
        v[i]=number(choice);
    }
    return v;
}
#define FIX(v,a,b,c,op) ((m->strict && _mm_movemask_ps(_mm_cmpunord_ps(v,v))) ? \
                          repair(v,a,b,c,op,m->fz) : (v))
INLINE Vec add(Math *m,Vec a,Vec b)
{
    Vec v = _mm_add_ps(a,b);
    return FIX(v,a,b,b,ADD);
}
INLINE Vec sub(Math *m,Vec a,Vec b)
{
    Vec v = _mm_sub_ps(a,b);
    return FIX(v,a,b,b,SUB);
}
INLINE Vec mul(Math *m,Vec a,Vec b)
{
    Vec v = checked(m,_mm_mul_ps(a,b));
    return FIX(v,a,b,b,MUL);
}
INLINE Vec divide(Math *m,Vec a,Vec b)
{
    Vec v = checked(m,_mm_div_ps(a,b));
    return FIX(v,a,b,b,DIVIDE);
}
INLINE Vec fused(Math *m,Vec a,Vec b,Vec c)
{
    Vec v = checked(m,_mm_fmadd_ps(b,c,a));
    return FIX(v,a,b,c,FUSED);
}
INLINE Vec root(Math *m,Vec a)
{
    Vec v = _mm_sqrt_ps(a);
    return FIX(v,a,a,a,ROOT);
}

/* Estimate fraction fields, indexed by the significand bucket. */
static const unsigned char rsqrt_fraction[256] = {
    255, 253, 251, 249, 247, 245, 243, 242, 240, 238, 236, 234, 233, 231, 229, 228,
    226, 224, 223, 221, 219, 218, 216, 215, 213, 212, 210, 209, 207, 206, 204, 203,
    201, 200, 198, 197, 196, 194, 193, 192, 190, 189, 188, 186, 185, 184, 183, 181,
    180, 179, 178, 176, 175, 174, 173, 172, 170, 169, 168, 167, 166, 165, 164, 163,
    162, 160, 159, 158, 157, 156, 155, 154, 153, 152, 151, 150, 149, 148, 147, 146,
    145, 144, 143, 142, 141, 140, 140, 139, 138, 137, 136, 135, 134, 133, 132, 131,
    131, 130, 129, 128, 127, 126, 126, 125, 124, 123, 122, 121, 121, 120, 119, 118,
    118, 117, 116, 115, 114, 114, 113, 112, 111, 111, 110, 109, 109, 108, 107, 106,
    105, 104, 103, 101, 100, 99, 97, 96, 95, 93, 92, 91, 90, 88, 87, 86,
    85, 84, 82, 81, 80, 79, 78, 77, 76, 75, 74, 72, 71, 70, 69, 68,
    67, 66, 65, 64, 63, 62, 61, 60, 60, 59, 58, 57, 56, 55, 54, 53,
    52, 51, 51, 50, 49, 48, 47, 46, 46, 45, 44, 43, 42, 42, 41, 40,
    39, 38, 38, 37, 36, 35, 35, 34, 33, 33, 32, 31, 30, 30, 29, 28,
    28, 27, 26, 26, 25, 24, 24, 23, 22, 22, 21, 20, 20, 19, 19, 18,
    17, 17, 16, 16, 15, 14, 14, 13, 13, 12, 11, 11, 10, 10, 9, 9,
    8, 8, 7, 6, 6, 5, 5, 4, 4, 3, 3, 2, 2, 1, 1, 0
};
static const unsigned char recip_fraction[256] = {
    255, 253, 251, 249, 247, 245, 243, 241, 240, 238, 236, 234, 232, 230, 229, 227,
    225, 223, 221, 220, 218, 216, 215, 213, 211, 210, 208, 206, 205, 203, 201, 200,
    198, 197, 195, 194, 192, 191, 189, 188, 186, 185, 183, 182, 180, 179, 177, 176,
    174, 173, 172, 170, 169, 167, 166, 165, 163, 162, 161, 159, 158, 157, 156, 154,
    153, 152, 150, 149, 148, 147, 145, 144, 143, 142, 141, 139, 138, 137, 136, 135,
    134, 132, 131, 130, 129, 128, 127, 126, 124, 123, 122, 121, 120, 119, 118, 117,
    116, 115, 114, 113, 112, 111, 110, 109, 108, 107, 106, 105, 104, 103, 102, 101,
    100, 99, 98, 97, 96, 95, 94, 93, 92, 91, 90, 89, 88, 88, 87, 86,
    85, 84, 83, 82, 81, 81, 80, 79, 78, 77, 76, 75, 75, 74, 73, 72,
    71, 70, 70, 69, 68, 67, 66, 66, 65, 64, 63, 63, 62, 61, 60, 59,
    59, 58, 57, 56, 56, 55, 54, 53, 53, 52, 51, 51, 50, 49, 48, 48,
    47, 46, 46, 45, 44, 44, 43, 42, 42, 41, 40, 40, 39, 38, 38, 37,
    36, 36, 35, 34, 34, 33, 32, 32, 31, 30, 30, 29, 29, 28, 27, 27,
    26, 26, 25, 24, 24, 23, 23, 22, 21, 21, 20, 20, 19, 18, 18, 17,
    17, 16, 16, 15, 15, 14, 13, 13, 12, 12, 11, 11, 10, 10, 9, 9,
    8, 7, 7, 6, 6, 5, 5, 4, 4, 3, 3, 2, 2, 1, 1, 0
};

INLINE int exponent(unsigned *word)
{
    int e = *word >> 23;
    if (!e) {
        int shift = __builtin_clz(*word)-8;
        *word <<= shift;
        e = 1-shift;
    }
    return e;
}
INLINE Vec inverse_root(Math *m, Vec length)
{
    unsigned w = bits(length[0]);
    unsigned mag = w & 0x7fffffff;
    unsigned estimate;
    if (!mag || (m->fz && mag < 0x800000)) estimate = (w & 0x80000000) | 0x7f800000;
    else if (mag > 0x7f800000) estimate = w | 0x400000;
    else if (w >> 31) estimate = 0x7fc00000;
    else if (mag == 0x7f800000) estimate = 0;
    else {
        int e = exponent(&mag);
        unsigned index = ((mag >> 16) & 127) + ((e & 1) ? 0 : 128);
        estimate = ((unsigned)((380-e)/2) << 23) | ((unsigned)rsqrt_fraction[index] << 15);
    }
    Vec r = splat(number(estimate));
    for (int i=0;i<2;i++) {
        Vec t = mul(m,length,r);
        /* For a finite estimate the correction is near two; halving is exact. */
        Vec step = mul(m,fused(m,splat(3),neg(r),t),splat(0.5f));
        r = mul(m,r,step);
    }
    return r;
}
INLINE Vec length2(Math *m,Vec d)
{
    Vec sq = mul(m,d,d);
    return add(m,add(m,LANE(sq,2),LANE(sq,0)),add(m,LANE(sq,3),LANE(sq,1)));
}
INLINE Vec reciprocal(Math *m, Vec det)
{
    unsigned w = bits(det[0]), mag = w & 0x7fffffff, rbits;
    if (mag > 0x7f800000) rbits = w | 0x400000;
    else if (mag == 0x7f800000 || (m->fz && mag >= 0x7e800000)) rbits = 0;
    else if (mag < (m->fz ? 0x800000u : 0x200000u)) rbits = 0x7f800000;
    else {
        int e = exponent(&mag)-127;
        unsigned f = recip_fraction[(mag >> 15) & 255];
        rbits = e >= 126 ? ((256u+f) << (140-e)) :
                ((unsigned)(126-e) << 23) | (f << 15);
    }
    Vec r = splat(number(rbits | (w & 0x80000000)));
    if (!mag || (m->fz && mag < 0x800000) || mag == 0x7f800000) return r;
    for (int i=0;i<2;i++) {
        Vec corr = fused(m,splat(2),neg(r),det);
        r = mul(m,r,corr);
    }
    return r;
}
typedef struct {
    Vec pos,shape,samples,diffusion,direction;
    float all, all_scale, radial, directed, directed_scale, cone, percent;
    unsigned world;
    Vec set[3],scale,base,rate,factors,origin;
    View sine,cosine;
} Inputs;

INLINE Vec inverse_action(Math *m,Vec a,Vec b,Vec c,Vec p,Vec origin,int world)
{
    Vec forward = mul(m,mul(m,a,next(b)),prev(c));
    Vec backward = mul(m,mul(m,a,prev(b)),next(c));
    Vec terms = sub(m,forward,backward);
    Vec det = add(m,add(m,LANE(terms,0),LANE(terms,1)),
                    add(m,LANE(terms,2),LANE(terms,3)));
    /* The masked rows and bias still act on p, which may contain a NaN. */
    Vec zero = _mm_setzero_ps(), i,j,k,bias;
    if (det[0] == 0 && !m->fz) {
        i=j=k=bias=zero;
    } else {
        Vec r=reciprocal(m,det), fourth=zero;
        _MM_TRANSPOSE4_PS(a,b,c,fourth);
        i=mul(m,r,fused(m,mul(m,next(b),prev(c)),neg(prev(b)),next(c)));
        j=mul(m,r,fused(m,mul(m,next(c),prev(a)),neg(prev(c)),next(a)));
        k=mul(m,r,fused(m,mul(m,prev(b),next(a)),neg(prev(a)),next(b)));
        if (world) {
            bias=fused(m,fused(m,mul(m,neg(i),LANE(origin,0)),neg(j),LANE(origin,1)),
                          neg(k),LANE(origin,2));
        } else {
            Vec nz=splat(-0.f);
            bias=fused(m,fused(m,mul(m,i,nz),nz,j),nz,k);
        }
        if (det[0] == 0) i=j=k=bias=zero;
    }
    return add(m,fused(m,fused(m,mul(m,i,LANE(p,0)),j,LANE(p,1)),k,LANE(p,2)),bias);
}

INLINE Vec polynomial(Math *m,View coeff,Vec z,int world)
{
    Vec k0=splat(scalar(coeff)), k1=splat(scalar(coeff+4));
    Vec k2=neg(splat(scalar(coeff+8))), k3=splat(scalar(coeff+12));
    Vec k4=neg(splat(scalar(coeff+16)));
    if (world)
        return fused(m,splat(1),z,fused(m,k4,z,fused(m,k3,z,fused(m,k2,z,
                       fused(m,k1,neg(z),k0)))));
    return fused(m,splat(1),fused(m,k4,fused(m,k3,fused(m,k2,
                   fused(m,k1,neg(k0),z),z),z),z),z);
}
#define PI 0x1.921fb6p1f
#define HALF_PI 0x1.921fb6p0f
#define TAU 0x1.921fb6p2f
#define INV_TAU 0x1.45f306p-3f
INLINE Vec world_direction(Math *m,const Inputs *in,Vec p)
{
    Vec ang=mul(m,fused(m,in->base,in->factors,in->rate),splat(0x1.1df46ap-6f));
    Vec turns=_mm_round_ps(mul(m,ang,splat(INV_TAU)),_MM_FROUND_TO_NEAREST_INT|_MM_FROUND_NO_EXC);
    Vec u=fused(m,ang,splat(-TAU),turns);
    Vec hi=_mm_cmpgt_ps(u,splat(HALF_PI));
    u=_mm_blendv_ps(u,sub(m,splat(PI),u),hi);
    Vec lo=_mm_cmplt_ps(u,splat(-HALF_PI));
    u=_mm_blendv_ps(u,sub(m,splat(-PI),u),lo);
    Vec z=mul(m,u,u);
    Vec s=mul(m,u,polynomial(m,in->sine,z,1)), c=polynomial(m,in->cosine,z,1);
    c=_mm_xor_ps(c,_mm_and_ps(_mm_or_ps(hi,lo),splat(-0.f)));
    Vec side=_mm_setr_ps(s[2],c[2],0,0);
    Vec tilt=mul(m,_mm_setr_ps(s[1],s[1],c[1],0),_mm_setr_ps(c[2],s[2],1,0));
    Vec a=mul(m,mul(m,_mm_setr_ps(c[1],c[1],s[1],0),
                      _mm_setr_ps(c[2],s[2],-1,0)),LANE(in->scale,0));
    Vec b=mul(m,add(m,mul(m,tilt,LANE(s,0)),
                mul(m,mul(m,side,LANE(c,0)),_mm_setr_ps(-1,1,0,0))),LANE(in->scale,1));
    Vec cr=mul(m,add(m,mul(m,tilt,LANE(c,0)),
                 mul(m,mul(m,side,LANE(s,0)),_mm_setr_ps(1,-1,0,0))),LANE(in->scale,2));
    p=inverse_action(m,in->set[0],in->set[1],in->set[2],p,_mm_setzero_ps(),0);
    return spatial(inverse_action(m,a,b,cr,p,in->origin,1));
}

INLINE Vec twice(Math *m,Vec a,Vec b)
{
    Vec v=mul(m,a,b);
    return add(m,v,v);
}
INLINE Vec cone_direction(Math *m,const Inputs *in,Random *g,Vec d)
{
    Vec r=splat(draw(g));
    Vec theta=mul(m,add(m,r,r),splat(PI));
    Vec turns=mul(m,theta,splat(INV_TAU));
    /* The azimuth is nonnegative and less than, or rounded to, one turn. */
    turns=splat(turns[0] >= 0.5f ? 1.f : 0.f);
    Vec u=fused(m,theta,turns,splat(-TAU)), sign=splat(1);
    if (u[0] < -HALF_PI) { u=sub(m,splat(-PI),u); sign=splat(-1); }
    else if (u[0] > HALF_PI) { u=sub(m,splat(PI),u); sign=splat(-1); }
    Vec z=mul(m,u,u), sine=mul(m,u,polynomial(m,in->sine,z,0));
    Vec cosine=mul(m,sign,polynomial(m,in->cosine,z,0));
    Vec lower=add(m,divide(m,splat(in->cone),splat(-90)),splat(1));
    Vec polar=fused(m,lower,splat(draw(g)),sub(m,splat(1),lower));
    Vec sq=fused(m,splat(1),neg(polar),polar);
    Vec radius=root(m,sq[0]<0 ? _mm_setzero_ps() : sq);
    Vec hweight=mul(m,cosine,radius), dweight=mul(m,sine,radius);

    Vec up=_mm_setr_ps(0,1,0,0), h=mul(m,d,up);
    Vec dot=add(m,add(m,LANE(h,2),LANE(h,0)),add(m,LANE(h,3),LANE(h,1)));
    Vec oneplus=add(m,dot,splat(1));
    Vec cross=fused(m,mul(m,next(up),prev(d)),neg(next(d)),prev(up));
    Vec denom=root(m,add(m,oneplus,oneplus));
    Vec quat=_mm_blend_ps(divide(m,cross,denom),mul(m,denom,splat(0.5f)),8);
    if (oneplus[0] <= 0x1p-23f) quat=_mm_setr_ps(1,0,0,0);
    Vec p=twice(m,next(quat),quat);
    Vec q=twice(m,prev(quat),LANE(quat,3));
    Vec plus=add(m,p,q), minus=sub(m,p,q), squares=twice(m,quat,quat);
    Vec diag=sub(m,splat(1),add(m,_mm_shuffle_ps(squares,squares,_MM_SHUFFLE(3,1,2,2)),
                                  _mm_shuffle_ps(squares,squares,_MM_SHUFFLE(3,0,0,1))));
    Vec across=_mm_setr_ps(diag[0],plus[0],minus[2],0);
    Vec vertical=_mm_setr_ps(minus[0],diag[1],plus[1],0);
    Vec depth=_mm_setr_ps(plus[2],minus[1],diag[2],0);
    return add(m,fused(m,fused(m,mul(m,across,hweight),vertical,polar),depth,dweight),
               _mm_setzero_ps());
}
typedef struct {
    Vec v;
    Random g;
    int fallback,boundary;
} Answer;

INLINE Answer evaluate(const Inputs *in, Random g, unsigned fz,unsigned strict)
{
    Math math={fz,strict,_mm_setzero_si128()};
    Math *m=&math;
    Answer answer;
    Vec speed=mul(m,splat(in->all),splat(in->all_scale));
    Vec vel=mul(m,_mm_blend_ps(speed,in->shape,1),_mm_blend_ps(in->shape,speed,1));
    answer.fallback=0;
    if (in->radial != 0) {
        Vec h=_mm_blend_ps(in->pos,_mm_setzero_ps(),10);
        Vec len=length2(m,h);
        if (len[0] <= 0x1p-23f) {
            float x=draw(&g)*2.f-1.f;
            float z=draw(&g)*2.f-1.f;
            h=_mm_setr_ps(x,0,z,0);
            len=length2(m,h);
            answer.fallback=1;
        }
        Vec unit=mul(m,h,inverse_root(m,len));
        if (len[0] == 0) unit=_mm_setzero_ps();
        vel=_mm_blend_ps(vel,add(m,vel,mul(m,unit,splat(in->radial))),5);
    }
    vel=fused(m,vel,fused(m,splat(-1),in->samples,splat(2)),in->diffusion);
    Vec d=in->direction, len=length2(m,d);
    if (len[0] != 0) d=mul(m,d,inverse_root(m,len));
    if (in->world) d=world_direction(m,in,d);
    speed=mul(m,splat(in->directed),splat(in->directed_scale));
    if (in->cone != 0)
        vel=add(m,vel,mul(m,cone_direction(m,in,&g,spatial(d)),speed));
    else
        vel=fused(m,vel,_mm_blend_ps(d,speed,2),_mm_blend_ps(speed,d,2));
    Vec factor=add(m,divide(m,mul(m,splat(draw(&g)),splat(in->percent)),splat(-100)),splat(1));
    answer.v=mul(m,_mm_blend_ps(vel,factor,4),_mm_blend_ps(factor,vel,4));
    answer.g=g;
    answer.boundary=_mm_movemask_epi8(m->boundary);
    return answer;
}

INLINE int nonzero(float x,unsigned fz)
{
    return (bits(x) & 0x7fffffff) > (fz ? 0x7fffffu : 0u);
}

int vfx_velocity(const VelocityCall *call,VelocityResult *result,int *reason)
{
    Memory mem={call,call->stack_top-0x140,0};
    if (!call->read(mem.frame,0x140)) DECLINE(VELOCITY_RANGE);
    if (!call->writable(mem.frame,0x140)) DECLINE(VELOCITY_STORE);

    uint64_t emit_at=call->emission+8;
    View emission=call->read(emit_at,24);
    if (!emission) DECLINE(VELOCITY_RANGE);
    uint64_t generator=u64(emission+16);
    mem.state=generator+8;
    GUARD(emit_at,24);
    if (overlaps(generator,24,mem.frame,0x140)) DECLINE(VELOCITY_ALIAS);
    View gen=call->read(generator,24);
    if (!gen) DECLINE(VELOCITY_RANGE);
    if (u64(gen)!=VELOCITY_GENERATOR_TABLE) DECLINE(VELOCITY_GENERATOR);
    FETCH(method,VELOCITY_GENERATOR_TABLE+VELOCITY_UNIT_SLOT,8);
    if (u64(method)!=VELOCITY_UNIT_METHOD) DECLINE(VELOCITY_GENERATOR);
    if (!call->writable(mem.state,16)) DECLINE(VELOCITY_STORE);
    Random random;
    memcpy(&random,gen+8,sizeof random);

    FETCH(module,call->module+0x30,0x58);
    FETCH(context,call->particle_context,0x30);
    uint64_t rec=u64(context+0x28), set=u64(emission);
    FETCH(record,rec,36);
    FETCH(scales,set+0x3a0,8);
    FETCH(direction,u64(module),12);
    FETCH(all,u64(module+8),4);
    FETCH(radial,u64(module+16),4);
    FETCH(diffusion,u64(module+24),12);
    FETCH(directed,u64(module+32),4);
    FETCH(cone,u64(module+40),4);
    FETCH(percent,u64(module+56),4);

    Inputs in;
    in.pos=triple(record);
    in.shape=triple(record+12);
    in.samples=triple(record+24);
    in.direction=triple(direction);
    in.all=scalar(all);
    in.all_scale=scalar(scales);
    in.radial=scalar(radial);
    in.diffusion=triple(diffusion);
    in.directed=scalar(directed);
    in.directed_scale=scalar(scales+4);
    in.cone=scalar(cone);
    in.percent=scalar(percent);
    in.world=module[0x30]==1;
    if (in.world || nonzero(in.cone,call->flush_to_zero)) {
        if (!call->stock_basis) DECLINE(VELOCITY_CONSTANT);
        FETCH(cells,VELOCITY_SINE_CELL,16);
        FETCH(sin_table,u64(cells),20);
        FETCH(cos_table,u64(cells+8),20);
        in.sine=sin_table;
        in.cosine=cos_table;
    }
    if (in.world) {
        FETCH(rows,set+0x70,48);
        FETCH(emitter,u64(emission+8)+0x530,36);
        FETCH(scale,u64(emitter),12);
        FETCH(base,u64(emitter+8),12);
        FETCH(rate,u64(emitter+16),12);
        FETCH(origin_cell,VELOCITY_ORIGIN_CELL,8);
        FETCH(origin,u64(origin_cell)+0x30,16);
        for (unsigned i=0;i<3;i++)
            memcpy(&in.set[i],rows+16*i,16);
        in.scale=triple(scale);
        in.base=triple(base);
        in.rate=triple(rate);
        in.factors=triple(emitter+24);
        in.origin=triple(origin);
    }
    unsigned fz=call->flush_to_zero, saved=0;
    Answer a;
    if (fz) {
        saved=_mm_getcsr();
        /* DAZ on, FTZ off, the other control bits at their default, whatever the
           caller's (a game thread's FTZ follows FPCR.FZ). */
        _mm_setcsr((saved&0x3fu)|0x1fc0u);
        a=evaluate(&in,random,1,0);
    } else a=evaluate(&in,random,0,0);
    if (_mm_movemask_ps(_mm_cmpunord_ps(a.v,a.v)) & 7)
        a=evaluate(&in,random,fz,1);
    if (fz) _mm_setcsr(saved);

    if (a.fallback) {
        FETCH(method_signed,VELOCITY_GENERATOR_TABLE+VELOCITY_SIGNED_SLOT,8);
        if (u64(method_signed)!=VELOCITY_SIGNED_METHOD) DECLINE(VELOCITY_GENERATOR);
    }
    VelocityResult out={0};
    out.random_at=mem.state;
    memcpy(out.random_state,&a.g,16);
    out.continue_emission=1;
    uint32_t type=u32(module+0x54);
    int stream=type<3 || type>5;
    uint64_t dest;
    uint32_t words[4];
    _mm_storeu_si128((__m128i *)(void *)words,_mm_castps_si128(a.v));
    if (fz) for (int i=0;i<3;i++)
        if ((words[i]&0x7fffffff)<0x800000) words[i]&=0x80000000;

    if (stream) {
        int32_t index=(int32_t)u32(context);
        uint64_t descriptor=u64(context+8);
        FETCH(desc,descriptor,24);
        dest=u64(desc)+u64(desc+16)*(uint64_t)(int64_t)index+u64(module+0x48);
        FETCH(old,dest,12);
        int changed=0;
        for (int i=0;i<3;i++) {
            float before=scalar(old+4*i), after=number(words[i]);
            if (fz && !nonzero(before,1)) before=0;
            if (before!=after) { changed=1; break; }
        }
        if (changed) {
            FETCH(bounds,descriptor+0x20,8);
            if (overlaps(dest,12,bounds_addr,8)) DECLINE(VELOCITY_ALIAS);
            if (!bounds_addr || !call->writable(bounds_addr,8)) DECLINE(VELOCITY_STORE);
            out.bounds_at=bounds_addr;
            int32_t low=(int32_t)u32(bounds),high=(int32_t)u32(bounds+4);
            out.lowest=low<index?low:index;
            out.highest=high>index?high:index;
        } else dest=0;
        if (changed && !dest) DECLINE(VELOCITY_STORE);
    } else {
        dest=rec+(type==3?0:type==4?0xc:0x28);
        GUARD(dest,12);
        if (!dest) DECLINE(VELOCITY_STORE);
    }
    if (dest) {
        if (!call->writable(dest,12)) DECLINE(VELOCITY_STORE);
        out.velocity_at=dest;
        memcpy(out.velocity,words,12);
    }
    if (a.boundary) DECLINE(VELOCITY_VALUE);
    *result=out;
    *reason=VELOCITY_DONE;
    return 1;
}
#endif
