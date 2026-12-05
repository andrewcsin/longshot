#include "crowd_kernels.h"
#include "crowd_layout.h"
#include <immintrin.h>
#include <string.h>

#ifdef __clang__
#pragma STDC FENV_ACCESS ON
#endif

typedef __m128 Row;
typedef __m128i Word;
typedef const unsigned char *Bytes;
#define INLINE static inline __attribute__((always_inline))
#define Z _mm_setzero_ps()
#define ADD _mm_add_ps
#define SUB _mm_sub_ps
#define AND _mm_and_ps
#define OR _mm_or_ps
#define XOR _mm_xor_ps
#define ANDNOT _mm_andnot_ps
#define ROOT _mm_sqrt_ps
#define I _mm_castps_si128
#define F _mm_castsi128_ps
#define SPLAT(v,k) _mm_shuffle_ps(v,v,_MM_SHUFFLE(k,k,k,k))

INLINE unsigned status(void) {
    unsigned csr;
    __asm__ volatile("stmxcsr %0" : "=m"(csr) :: "memory");
    return csr;
}
INLINE void set_status(unsigned csr) {
    __asm__ volatile("ldmxcsr %0" :: "m"(csr) : "memory");
}
INLINE Row load(const void *p) { return _mm_loadu_ps((const float *)p); }
INLINE void save(void *p, Row v) { _mm_storeu_ps((float *)p,v); }
INLINE Row pair(const void *p) { return F(_mm_loadl_epi64((const Word *)p)); }
INLINE Row scalar(const void *p) { return _mm_load_ss((const float *)p); }
INLINE uint64_t address(Bytes p) { uint64_t a; memcpy(&a,p,8); return a; }
INLINE int32_t priority(Bytes p) { int32_t n; memcpy(&n,p,4); return n; }
INLINE Row lo(Row v) { return _mm_movelh_ps(v,Z); }
INLINE Row twice(Row v) { return _mm_movelh_ps(v,v); }
INLINE Row dup0(Row v) { return lo(SPLAT(v,0)); }
INLINE Row sign_bit(void) { return _mm_set1_ps(-0.0f); }
INLINE Row neg(Row v) { return XOR(v,sign_bit()); }
INLINE Row magnitude(Row v) { return ANDNOT(sign_bit(),v); }
INLINE Row select4(Row m, Row a, Row b) {
#ifdef __SSE4_1__
    return _mm_blendv_ps(b,a,m);
#else
    return OR(AND(m,a),ANDNOT(m,b));
#endif
}
INLINE Row lt(Row a, Row b) {
#ifdef __AVX__
    __asm__("vcmpltps %2,%1,%0":"=x"(a):"x"(a),"x"(b));
#else
    __asm__("cmpltps %1,%0":"+x"(a):"x"(b));
#endif
    return a;
}
INLINE Row le(Row a, Row b) {
#ifdef __AVX__
    __asm__("vcmpleps %2,%1,%0":"=x"(a):"x"(a),"x"(b));
#else
    __asm__("cmpleps %1,%0":"+x"(a):"x"(b));
#endif
    return a;
}
INLINE int low_true(Row m) { return _mm_movemask_ps(m)&1; }
INLINE unsigned bits0(Row v) { return (unsigned)_mm_cvtsi128_si32(I(v)); }
INLINE int zero_exp0(Row v) { return !(bits0(v)&0x7f800000u); }
INLINE int unorderable(Row v) {
    unsigned n = bits0(v)&0x7fffffffu;
    return n>0x7f800000u || (n && n<0x00800000u);
}
/* In this integer ordering both signed zeros wrap to the largest key.
   The keys below limit - 1 are exactly the nonzero magnitudes below limit. */
INLINE Row tiny4(Row v, int limit) {
    Word key = _mm_and_si128(_mm_sub_epi32(I(v),_mm_set1_epi32(1)),_mm_set1_epi32(0x7fffffff));
    return F(_mm_cmpgt_epi32(_mm_set1_epi32(limit-1),key));
}
INLINE Row invalid_output(Row v) {
    return OR(tiny4(v,0x00800000),F(_mm_cmpgt_epi32(I(magnitude(v)),_mm_set1_epi32(0x7f800000))));
}
typedef struct Guard {
    Row tiny, nanmax;
    int fz;
    Row read_tiny;
} Guard;
INLINE Row track(Guard *g, Row v) {
    g->tiny = OR(g->tiny,tiny4(v,0x0d800000));
    return v;
}
INLINE Row input(Guard *g, Row v) {
    if (g->fz) g->read_tiny=OR(g->read_tiny,tiny4(v,0x0d800000));
    return v;
}
INLINE Row product(Guard *g, Row a, Row b) { return track(g,_mm_mul_ps(a,b)); }
INLINE Row quotient(Guard *g, Row a, Row b) { return track(g,_mm_div_ps(a,b)); }
INLINE Row pair_div(Guard *g, Row a, Row b) {
    return quotient(g,lo(a),_mm_movelh_ps(b,_mm_set1_ps(1)));
}
INLINE Row dot(Guard *g, Row a, Row b) {
    Row p = product(g,a,b);
    Row yx = _mm_shuffle_ps(p,p,_MM_SHUFFLE(2,2,0,1));
    return lo(ADD(ADD(lo(p),lo(yx)),dup0(SPLAT(p,2))));
}
INLINE Row plane(Guard *g, Row v, Row n) { return SUB(v,product(g,n,twice(dot(g,n,v)))); }
INLINE Row rotate(Row v) { return _mm_shuffle_ps(v,v,_MM_SHUFFLE(1,0,2,1)); }
INLINE Row cross(Guard *g, Row a, Row b) {
    Row c = rotate(SUB(product(g,a,rotate(b)),product(g,rotate(a),b)));
    return AND(c,F(_mm_set_epi32(0,-1,-1,-1)));
}
INLINE Row maximum(Guard *g, Row a, Row b) {
    g->nanmax = OR(g->nanmax,_mm_cmpunord_ps(a,b));
    Row mx = _mm_max_ps(a,b);
    return select4(_mm_cmpeq_ps(a,b),AND(a,b),mx);
}
INLINE int overlap(uint64_t a, uint64_t n, uint64_t b, uint64_t m) {
    return a<=b ? b-a<n : a-b<m;
}
typedef struct Memory {
    CrowdRange range;
    uint64_t stack, frame;
    int error;
} Memory;
INLINE Bytes resolve(Memory *m, uint64_t a, unsigned n) {
    Bytes p = m->range(a,n);
    if (!p) m->error=CROWD_RANGE;
    else if (m->frame && overlap(a,n,m->stack-m->frame,m->frame)) {
        m->error=CROWD_ALIAS;
        return NULL;
    }
    return p;
}
#define READ(p,a,n) do { if (!((p)=resolve(&mem,(a),(n)))) goto finish; } while (0)
#define FAIL(reason) do { mem.error=(reason); goto finish; } while (0)
#define ORDER(v) do { if (unorderable(v)) FAIL(CROWD_ORDER); } while (0)
#define MUL(a,b) product(&guard,(a),(b))
#define DIV(a,b) quotient(&guard,(a),(b))
#define PDIV(a,b) pair_div(&guard,(a),(b))
#define DOT(a,b) dot(&guard,(a),(b))
#define INPUT(v) input(&guard,(v))

/* The lane-independent part runs on two groups per iteration on AVX2. */
#ifdef __AVX2__
typedef __m256 Batch;
typedef __m256i IntBatch;
#define LANES 8
#define BLOAD(p) _mm256_loadu_ps((const float *)(p))
#define BSAVE(p,v) _mm256_storeu_ps((float *)(p),(v))
#define BI _mm256_castps_si256
#define BF _mm256_castsi256_ps
#define ICON _mm256_set1_epi32
#define IADD _mm256_add_epi32
#define ISUB _mm256_sub_epi32
#define IAND _mm256_and_si256
#define IGT _mm256_cmpgt_epi32
#define IEQ _mm256_cmpeq_epi32
#define BADD _mm256_add_ps
#define BSUB _mm256_sub_ps
#define BAND _mm256_and_ps
#define BOR _mm256_or_ps
#define BXOR _mm256_xor_ps
#define BANDNOT _mm256_andnot_ps
#define BMULT _mm256_mul_ps
#define BDIVIDE _mm256_div_ps
#define BSQRT _mm256_sqrt_ps
#define BMAX _mm256_max_ps
#define BZERO _mm256_setzero_ps()
#define BEQ(a,b) _mm256_cmp_ps(a,b,_CMP_EQ_OQ)
#define BUNORD(a,b) _mm256_cmp_ps(a,b,_CMP_UNORD_Q)
#define BMASK _mm256_movemask_ps
INLINE Batch bcast(Row v) { return _mm256_broadcast_ps(&v); }
INLINE Batch blt(Batch a, Batch b) {
    __asm__("vcmpltps %2,%1,%0":"=x"(a):"x"(a),"x"(b)); return a;
}
INLINE Batch ble(Batch a, Batch b) {
    __asm__("vcmpleps %2,%1,%0":"=x"(a):"x"(a),"x"(b)); return a;
}
INLINE Batch pick(Batch m,Batch a,Batch b) { return _mm256_blendv_ps(b,a,m); }
#else
typedef Row Batch;
typedef Word IntBatch;
#define LANES 4
#define BLOAD load
#define BSAVE save
#define BI I
#define BF F
#define ICON _mm_set1_epi32
#define IADD _mm_add_epi32
#define ISUB _mm_sub_epi32
#define IAND _mm_and_si128
#define IGT _mm_cmpgt_epi32
#define IEQ _mm_cmpeq_epi32
#define BADD ADD
#define BSUB SUB
#define BAND AND
#define BOR OR
#define BXOR XOR
#define BANDNOT ANDNOT
#define BMULT _mm_mul_ps
#define BDIVIDE _mm_div_ps
#define BSQRT ROOT
#define BMAX _mm_max_ps
#define BZERO Z
#define BEQ _mm_cmpeq_ps
#define BUNORD _mm_cmpunord_ps
#define BMASK _mm_movemask_ps
#define blt lt
#define ble le
#define pick select4
INLINE Batch bcast(Row v) { return v; }
#endif
INLINE Batch flip(Batch v) { return BXOR(v,BF(ICON((int)0x80000000u))); }
INLINE Batch abs_batch(Batch v) { return BF(IAND(BI(v),ICON(0x7fffffff))); }
INLINE Batch exp_zero_batch(Batch v) {
    return BF(IEQ(IAND(BI(v),ICON(0x7f800000)),ICON(0)));
}
INLINE Batch too_small(Batch v, int limit) {
    IntBatch key=IAND(ISUB(BI(v),ICON(1)),ICON(0x7fffffff));
    return BF(IGT(ICON(limit-1),key));
}
INLINE Batch bad_output(Batch v) {
    return BOR(too_small(v,0x00800000),BF(IGT(BI(abs_batch(v)),ICON(0x7f800000))));
}
typedef struct Checks { Batch tiny, out, nanmax, read_tiny; } Checks;
INLINE Batch checked(Checks *c,Batch v) {
    c->tiny=BOR(c->tiny,too_small(v,0x0d800000)); return v;
}
#define PM(a,b) checked(ch,BMULT((a),(b)))
#define PQ(a,b) checked(ch,BDIVIDE((a),(b)))
INLINE Batch arm_max(Batch a,Batch b) {
    return pick(BEQ(a,b),BAND(a,b),BMAX(a,b));
}
/* Includes the final decoded group. Some paths still project its velocity. */
typedef struct Candidates {
    float u[132], w[132];
} Candidates;
INLINE void unpack(Bytes p,Batch *u,Batch *w) {
#ifdef __AVX2__
    Word raw=_mm_loadu_si128((const Word *)p);
    Word ubytes=_mm_shuffle_epi32(raw,_MM_SHUFFLE(2,0,2,0));
    Word wbytes=_mm_shuffle_epi32(raw,_MM_SHUFFLE(3,1,3,1));
    *u=_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(ubytes));
    *w=_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(wbytes));
#else
    Word z=_mm_setzero_si128();
    Word shorts=_mm_unpacklo_epi8(_mm_loadl_epi64((const Word *)p),z);
    *u=_mm_cvtepi32_ps(_mm_unpacklo_epi16(shorts,z));
    *w=_mm_cvtepi32_ps(_mm_unpackhi_epi16(shorts,z));
#endif
}
INLINE int decode_safe(Row step) {
    /* Multiplication by a nonzero byte cannot reduce a normal magnitude. */
    return !_mm_movemask_ps(tiny4(step,0x0d800000));
}
static void decode(Candidates *dst,Bytes raw,Row cu,Row cw,Row offset,Row step,Checks *ch) {
    save(dst->u,cu);
    save(dst->w,cw);
    int safe=decode_safe(step);
    for (int i=0;i<128;i+=LANES) {
        Batch u,w;
        unpack(raw+2*i,&u,&w);
        u=BMULT(bcast(step),u);
        w=BMULT(bcast(step),w);
        if (!safe) { checked(ch,u); checked(ch,w); }
        BSAVE(dst->u+4+i,BADD(bcast(offset),u));
        BSAVE(dst->w+4+i,BADD(bcast(offset),w));
    }
}
typedef struct Tables {
    Bytes score, pen;
    uint64_t score_at, pen_at, acc_at, bytes_at;
    Row acc;
    int accumulator, penalty, scores;
} Tables;
INLINE void emit_score(CrowdOut *o,Checks *ch,int i,Batch v) {
    BSAVE(o->table+4*i,v);
    ch->out=BOR(ch->out,bad_output(v));
}
INLINE void check_table(Checks *ch,Bytes p,int fz) {
    if (fz) for (int i=0;i<512;i+=4*LANES)
        ch->read_tiny=BOR(ch->read_tiny,too_small(BLOAD(p+i),0x0d800000));
}
static int finish_whole(Memory *m,Guard *g,Checks *ch,Tables *t,CrowdRange store,
                        unsigned saved,CrowdOut *o,int *why) {
    if (_mm_movemask_ps(g->read_tiny) || BMASK(ch->read_tiny)) m->error=CROWD_VALUE;
    if (!m->error) {
        if ((status()&0x12) || _mm_movemask_ps(OR(g->tiny,g->nanmax)) || BMASK(BOR(ch->tiny,ch->nanmax)))
            m->error=CROWD_VALUE;
        else if (BMASK(ch->out) || (t->accumulator && _mm_movemask_ps(invalid_output(t->acc))))
            m->error=CROWD_OUT;
        else if ((t->accumulator && !store(t->acc_at,16)) || (t->penalty && !store(t->pen_at,512)) ||
                 (t->scores && !store(t->score_at,512))) m->error=CROWD_STORE;
    }
    set_status(saved);
    *why=m->error;
    o->result=o->acc_written=o->pen_written=o->table_written=0;
    if (m->error) return 0;
    if (t->accumulator) { save(o->acc,t->acc); o->acc_at=t->acc_at; o->result=o->acc_written=1; }
    if (t->penalty) { o->pen_at=t->pen_at; o->pen_written=1; }
    if (t->scores) { o->table_at=t->score_at; o->table_written=1; }
    return 1;
}

static void round_capsule(CrowdOut *o,Checks *ch,const Candidates *v,Bytes table,
                          Row su,Row sw,Row eu,Row ew,Row ru,Row rw,Row r2,Row it,Row ones) {
    Batch one=bcast(ones);
    for (int i=0;i<128;i+=LANES) {
        Batch u=BLOAD(v->u+i), w=BLOAD(v->w+i), old=BLOAD(table+4*i);
        Batch c1=BSUB(PM(bcast(su),w),PM(bcast(sw),u));
        Batch c2=BSUB(PM(bcast(eu),w),PM(bcast(ew),u));
        Batch al=BADD(PM(bcast(sw),w),PM(bcast(su),u));
        Batch at=PM(c2,BANDNOT(exp_zero_batch(c1),PQ(one,c1)));
        Batch pb=BAND(one,BAND(BEQ(c1,BZERO),blt(al,BZERO)));
        Batch cl=pick(blt(at,one),at,one);
        ch->nanmax=BOR(ch->nanmax,BUNORD(pb,cl));
        Batch s=arm_max(pb,cl);
        Batch qu=BSUB(bcast(ru),PM(bcast(su),s));
        Batch qw=BSUB(bcast(rw),PM(bcast(sw),s));
        Batch speed=BADD(PM(w,w),PM(u,u));
        Batch b=BADD(PM(u,qu),PM(w,qw));
        Batch c=BADD(PM(qw,qw),BSUB(PM(qu,qu),bcast(r2)));
        Batch disc=BSUB(PM(b,b),PM(speed,c));
        Batch iv=BANDNOT(exp_zero_batch(speed),PQ(one,speed));
        Batch real=blt(BZERO,disc);
        Batch root=BSUB(flip(b),BSQRT(BAND(real,disc)));
        Batch t=PM(bcast(it),PM(iv,root));
        Batch sooner=BAND(blt(b,BZERO),BAND(real,blt(t,old)));
        emit_score(o,ch,i,pick(sooner,t,old));
    }
}
static void thin_capsule(CrowdOut *o,Checks *ch,const Candidates *v,Bytes table,
                         Row su,Row sw,Row ru,Row rw,Row reach,Row ones) {
    for (int i=0;i<128;i+=LANES) {
        Batch u=BLOAD(v->u+i), w=BLOAD(v->w+i), old=BLOAD(table+4*i);
        Batch c1=BSUB(PM(bcast(su),w),PM(bcast(sw),u));
        Batch c2=BSUB(PM(bcast(ru),w),PM(bcast(rw),u));
        Batch inv=BANDNOT(exp_zero_batch(c1),PQ(bcast(ones),c1));
        Batch s=PM(c2,inv), t=PM(bcast(reach),inv);
        Batch hit=BAND(BAND(blt(s,bcast(ones)),blt(BZERO,s)),BAND(blt(BZERO,t),blt(t,old)));
        emit_score(o,ch,i,pick(hit,t,old));
    }
}
static void beside_capsule(CrowdOut *o,Checks *ch,const Candidates *v,Bytes table,
                           Row du,Row dw,Row step) {
    for (int i=0;i<128;i+=LANES) {
        Batch cl=BSUB(PM(bcast(du),BLOAD(v->w+i)),PM(bcast(dw),BLOAD(v->u+i)));
        emit_score(o,ch,i,pick(ble(cl,BZERO),bcast(step),BLOAD(table+4*i)));
    }
}
INLINE void end_capsule(CrowdOut *o,Checks *ch,const Candidates *v,Bytes table,
                        Row time,Row zu,Row zw,Row eu,Row ew,Row gap,Row step,int inside) {
    for (int i=0;i<128;i+=LANES) {
        Batch u=BSUB(PM(BLOAD(v->u+i),bcast(time)),bcast(zu));
        Batch w=BSUB(PM(BLOAD(v->w+i),bcast(time)),bcast(zw));
        Batch b=BADD(PM(bcast(eu),u),PM(bcast(ew),w)), old=BLOAD(table+4*i);
        if (inside) emit_score(o,ch,i,pick(ble(b,BZERO),bcast(step),old));
        else {
            Batch a=BADD(PM(u,u),PM(w,w));
            Batch disc=BSUB(PM(b,b),PM(bcast(gap),a)), real=blt(BZERO,disc);
            Batch t=PQ(BSUB(flip(b),BSQRT(BAND(real,disc))),a);
            Batch hit=BAND(blt(b,BZERO),BAND(real,blt(t,old)));
            emit_score(o,ch,i,pick(hit,t,old));
        }
    }
}

int crowd_capsule(const CrowdCapsuleCall *call,CrowdOut *o,int *why) {
    Memory mem={call->range,call->stack,CROWD_CAPSULE_FRAME,0};
    Guard guard={Z,Z,call->fz,Z};
    Checks checks={BZERO,BZERO,BZERO,BZERO};
    Tables tables={0};
    unsigned saved=status();
    set_status(0x1f80);
    Bytes block,p,raw;
    READ(block,call->block,CROWD_CAPSULE_BLOCK_BYTES);
    Row U=INPUT(load(block+CROWD_BLOCK_AXIS_U)), W=INPUT(load(block+CROWD_BLOCK_AXIS_W));
    Row cu=INPUT(load(block+CROWD_BLOCK_CAND_U)), cw=INPUT(load(block+CROWD_BLOCK_CAND_W)), T=INPUT(pair(block+CROWD_BLOCK_TIME));
    ORDER(T);
    if (_mm_cvtss_f32(T)==0) goto finish;
    READ(p,call->end1,16);
    Row e1=INPUT(load(p));
    READ(p,call->end2,16);
    Row e2=INPUT(load(p));
    READ(p,call->radius,8);
    Row radius=INPUT(pair(p));
    READ(p,call->stack,8);
    tables.acc_at=address(p);
    Row segment=SUB(e2,e1);
    Row su=DOT(U,segment), sw=DOT(W,segment);
    Row length2=ADD(MUL(su,su),MUL(sw,sw));
    ORDER(length2);
    if (_mm_cvtss_f32(length2)==0) FAIL(CROWD_POINT);
    READ(p,call->position,16);
    Row pos=INPUT(load(p)), rel=SUB(pos,e1);
    READ(p,CROWD_CONSTANTS_CELL,8);
    uint64_t constants=address(p);
    READ(p,constants+CROWD_CONST_ONES,16);
    Row ones=INPUT(load(p));
    READ(p,call->table_cell,8);
    tables.score_at=address(p);
    Row ru=DOT(U,rel), rw=DOT(rel,W);
    Row ilen=PDIV(ones,ROOT(length2)), du=MUL(su,ilen), dw=MUL(sw,ilen);
    Row r2=MUL(radius,radius), side=SUB(MUL(rw,du),MUL(ru,dw));
    enum { ROUND, THIN, BESIDE, END_OUT, END_IN } path;
    Row it=Z, end_gap=Z, eu=Z, ew=Z, zu=Z, zw=Z, dist2=Z, te=Z;
    if (!low_true(lt(magnitude(side),radius))) {
        ORDER(side);
        if (_mm_cvtss_f32(side)<0) goto finish;
        it=PDIV(ones,T);
        ORDER(radius);
        path=_mm_cvtss_f32(radius)<1e-4f ? THIN : ROUND;
    } else {
        Row length=PDIV(ones,ilen);
        Row al=ADD(MUL(ru,du),MUL(rw,dw));
        Row before=lt(al,Z), past=lt(length,al);
        Row beyond=select4(past,SUB(length,al),AND(before,al));
        Row dsq=ADD(MUL(side,side),MUL(beyond,beyond));
        if (low_true(lt(dsq,r2))) path=BESIDE;
        else {
            ORDER(side);
            if (_mm_cvtss_f32(side)<0) goto finish;
            Row end=select4(twice(before),e1,e2);
            end=select4(F(_mm_set_epi32(-1,0,0,0)),SPLAT(radius,0),end);
            te=SUB(pos,end);
            Row zr=lo(_mm_unpacklo_ps(SPLAT(end,2),radius));
            Row sq=MUL(zr,zr);
            eu=DOT(U,te); ew=DOT(W,te); dist2=DOT(te,te);
            zu=twice(DOT(U,Z)); zw=twice(DOT(W,Z));
            end_gap=SUB(dist2,lo(SPLAT(sq,1)));
            ORDER(end_gap);
            path=_mm_cvtss_f32(end_gap)<0 ? END_IN : END_OUT;
        }
    }
    READ(tables.score,tables.score_at,512);
    check_table(&checks,tables.score,guard.fz);
    tables.bytes_at=address(block)+CROWD_BYTES_FIRST_GROUP;
    READ(raw,tables.bytes_at,256);
    if (overlap(tables.score_at,512,tables.bytes_at,256)) FAIL(CROWD_ALIAS);
    READ(p,constants+CROWD_CONST_OFFSET,16);
    Row offset=INPUT(load(p));
    READ(p,constants+CROWD_CONST_STEP,8);
    Row step=twice(INPUT(pair(p)));
    if (path==BESIDE || path==END_IN) {
        READ(p,call->push,8);
        Row k=INPUT(pair(p));
        READ(p,tables.acc_at,16);
        Row acc=INPUT(load(p));
        if (overlap(tables.acc_at,16,tables.score_at,512) || overlap(tables.acc_at,16,tables.bytes_at,256))
            FAIL(CROWD_ALIAS);
        Row n,push;
        if (path==BESIDE) {
            push=twice(MUL(SUB(radius,side),k));
            n=SUB(MUL(W,twice(du)),MUL(U,twice(dw)));
        } else {
            n=zero_exp0(dist2) ? MUL(te,Z) : DIV(te,twice(ROOT(dist2)));
            push=twice(MUL(ROOT(lo(neg(end_gap))),k));
        }
        tables.acc=ADD(acc,MUL(n,push));
        tables.accumulator=1;
    }
    Candidates v;
    decode(&v,raw,cu,cw,offset,step,&checks);
    switch (path) {
    case ROUND:
        eu=ADD(ru,MUL(radius,dw)); ew=SUB(rw,MUL(radius,du));
        round_capsule(o,&checks,&v,tables.score,twice(su),twice(sw),twice(eu),twice(ew),
                      twice(ru),twice(rw),twice(r2),twice(it),ones);
        break;
    case THIN: {
        Row reach=MUL(SUB(MUL(ru,sw),MUL(rw,su)),it);
        thin_capsule(o,&checks,&v,tables.score,twice(su),twice(sw),twice(ru),twice(rw),twice(reach),ones);
        break;
    }
    case BESIDE:
        beside_capsule(o,&checks,&v,tables.score,twice(du),twice(dw),step);
        break;
    case END_IN:
    case END_OUT: {
        Row t4=twice(T);
        if (path==END_IN)
            end_capsule(o,&checks,&v,tables.score,t4,zu,zw,twice(eu),twice(ew),twice(end_gap),step,1);
        else
            end_capsule(o,&checks,&v,tables.score,t4,zu,zw,twice(eu),twice(ew),twice(end_gap),step,0);
        /* Final iteration prepares a further velocity, even though no score uses it. */
        Row last_u=SUB(MUL(load(v.u+128),t4),zu);
        Row last_w=SUB(MUL(load(v.w+128),t4),zw);
        __asm__ volatile(""::"x"(last_u),"x"(last_w));
        break;
    }
    }
    tables.scores=1;
finish:
    return finish_whole(&mem,&guard,&checks,&tables,call->store,saved,o,why);
}

typedef struct Apart {
    Row bu,bw,along_u,along_w,limit,pv,reach2,lu,lw,gap,ones,never;
} Apart;
static void apart_loop(CrowdOut *o,Checks *ch,const Candidates *v,const Tables *tables,const Apart *p) {
    for (int i=0;i<128;i+=LANES) {
        Batch u=BLOAD(v->u+i), w=BLOAD(v->w+i);
        Batch qu=BADD(bcast(p->bu),u), qw=BADD(bcast(p->bw),w);
        Batch tw=BADD(PM(bcast(p->along_u),u),PM(bcast(p->along_w),w));
        Batch a=PM(bcast(p->reach2),BADD(PM(qu,qu),PM(qw,qw)));
        Batch b=BADD(PM(bcast(p->lu),qu),PM(bcast(p->lw),qw));
        Batch penalty=BADD(pick(blt(tw,bcast(p->limit)),bcast(p->pv),flip(BZERO)),BLOAD(tables->pen+4*i));
        BSAVE(o->pen+4*i,penalty);
        ch->out=BOR(ch->out,bad_output(penalty));
        Batch disc=BSUB(PM(b,b),PM(bcast(p->gap),a));
        Batch real=ble(BZERO,disc);
        Batch ia=PQ(bcast(p->ones),a);
        Batch root=BSUB(flip(b),BSQRT(BAND(real,disc)));
        Batch t=PM(root,pick(exp_zero_batch(a),bcast(p->never),ia));
        Batch old=BLOAD(tables->score+4*i);
        Batch hit=BAND(blt(BZERO,root),BAND(real,blt(t,old)));
        emit_score(o,ch,i,pick(hit,t,old));
    }
}
INLINE Batch world_component(Checks *ch,Batch tu,Batch tw,Row u,Row w) {
    return BADD(PM(tu,bcast(u)),PM(tw,bcast(w)));
}
INLINE Batch heading_component(Checks *ch,Batch world,Row share,Row avoid,Row away) {
    return PM(BADD(bcast(avoid),PM(bcast(share),world)),bcast(away));
}
static void overlap_loop(CrowdOut *o,Checks *ch,const Candidates *v,Bytes table,
                         Row u,Row w,Row time,Row share,Row avoid,Row away,Row step) {
    for (int i=0;i<128;i+=LANES) {
        Batch tu=PM(BLOAD(v->u+i),bcast(time)), tw=PM(BLOAD(v->w+i),bcast(time));
        Batch wx=world_component(ch,tu,tw,SPLAT(u,0),SPLAT(w,0));
        Batch wy=world_component(ch,tu,tw,SPLAT(u,1),SPLAT(w,1));
        Batch wz=world_component(ch,tu,tw,SPLAT(u,2),SPLAT(w,2));
        Batch x=heading_component(ch,wx,share,SPLAT(avoid,0),SPLAT(away,0));
        Batch y=heading_component(ch,wy,share,SPLAT(avoid,1),SPLAT(away,1));
        Batch z=heading_component(ch,wz,share,SPLAT(avoid,2),SPLAT(away,2));
        Batch al=BADD(BADD(x,y),z);
        emit_score(o,ch,i,pick(ble(al,BZERO),bcast(step),BLOAD(table+4*i)));
    }
}

int crowd_agent(const CrowdAgentCall *call,CrowdOut *o,int *why) {
    Memory mem={call->range,call->stack,CROWD_AGENT_FRAME,0};
    Guard guard={Z,Z,call->fz,Z};
    Checks checks={BZERO,BZERO,BZERO,BZERO};
    Tables tables={0};
    unsigned saved=status();
    set_status(0x1f80);
    Bytes p,a,b,block,raw;
    READ(p,call->other+CROWD_CHAR_WEIGHT,4);
    Row weight=scalar(p);
    ORDER(weight);
    INPUT(weight);
    if (_mm_cvtss_f32(weight)==0) goto finish;
    READ(a,call->self+CROWD_CHAR_POSITION,CROWD_CHAR_READ_BYTES);
    READ(b,call->other+CROWD_CHAR_POSITION,CROWD_CHAR_READ_BYTES);
    READ(p,call->normal,16);
    Row n=INPUT(load(p));
    Row pos_a=INPUT(load(a)), pos_b=INPUT(load(b));
    Row vel_a=INPUT(load(a+(CROWD_CHAR_VELOCITY-CROWD_CHAR_POSITION))), vel_b=INPUT(load(b+(CROWD_CHAR_VELOCITY-CROWD_CHAR_POSITION)));
    Row drift=SUB(INPUT(load(a+(CROWD_CHAR_DRIFT-CROWD_CHAR_POSITION))),INPUT(load(b+(CROWD_CHAR_DRIFT-CROWD_CHAR_POSITION))));
    Row rad_a=INPUT(scalar(a+(CROWD_CHAR_RADIUS-CROWD_CHAR_POSITION))), rad_b=INPUT(scalar(b+(CROWD_CHAR_RADIUS-CROWD_CHAR_POSITION)));
    Row va=plane(&guard,vel_a,n), vb=plane(&guard,SUB(vel_b,drift),n);
    int lower=priority(a+(CROWD_CHAR_PRIORITY-CROWD_CHAR_POSITION))<priority(b+(CROWD_CHAR_PRIORITY-CROWD_CHAR_POSITION));
    Row share=Z, ishare=Z, sb=Z;
    int faster=0;
    Row unit=lo(_mm_set1_ps(1)), wt=dup0(weight);
    if (!lower) {
        Row sa=DOT(va,va);
        sb=DOT(vb,vb);
        faster=low_true(lt(sb,sa));
        Row ma=ROOT(sa);
        share=MUL(faster ? ma : unit,wt);
        ORDER(share);
        if (_mm_cvtss_f32(share)==0) goto finish;
    }
    READ(p,CROWD_CONSTANTS_CELL,8);
    uint64_t constants=address(p);
    READ(p,constants+CROWD_CONST_ONES,16);
    Row ones=INPUT(load(p));
    if (lower) share=lo(ones);
    else {
        Row mb=ROOT(sb);
        Row other=MUL(SUB(lo(ones),wt),faster ? mb : unit);
        share=PDIV(ADD(other,share),share);
        ishare=PDIV(ones,share);
    }
    READ(block,call->block,CROWD_AGENT_BLOCK_BYTES);
    READ(p,call->table_cell,8);
    tables.score_at=address(p);
    Row U=INPUT(load(block+CROWD_BLOCK_AXIS_U)), W=INPUT(load(block+CROWD_BLOCK_AXIS_W));
    Row cu=INPUT(load(block+CROWD_BLOCK_CAND_U)), cw=INPUT(load(block+CROWD_BLOCK_CAND_W)), T=INPUT(pair(block+CROWD_BLOCK_TIME));
    Row off=plane(&guard,SUB(pos_a,pos_b),n);
    Row dist2=DOT(off,off), rs=ADD(rad_a,rad_b), rv=SUB(va,vb);
    Row gap=SUB(dist2,dup0(MUL(rs,rs)));
    Row it=zero_exp0(T) ? Z : PDIV(ones,T);
    Row rs2=DOT(rv,rv), odr=DOT(off,rv);
    Row scaled=MUL(va,twice(share)), closing=Z;
    if (!zero_exp0(odr)) {
        READ(p,call->pair,8);
        Row pair_g=INPUT(pair(p));
        closing=PDIV(MUL(rs2,pair_g),odr);
    }
    Row rest=SUB(va,scaled), avoid=SUB(rest,vb);
    Row rdir=zero_exp0(rs2) ? MUL(rv,Z) : DIV(rv,twice(ROOT(rs2)));
    ORDER(gap);
    int apart=_mm_cvtss_f32(gap)>0;
    READ(tables.score,tables.score_at,512);
    check_table(&checks,tables.score,guard.fz);
    tables.bytes_at=address(block)+CROWD_BYTES_FIRST_GROUP;
    READ(raw,tables.bytes_at,256);
    if (overlap(tables.score_at,512,tables.bytes_at,256)) FAIL(CROWD_ALIAS);
    Row k=Z;
    if (!apart) {
        READ(p,call->push,8);
        k=INPUT(pair(p));
        READ(p,call->stack,8);
        tables.acc_at=address(p);
    }
    READ(p,apart ? constants+CROWD_CONST_OFFSET : CROWD_CONST_OFFSET_ROW,16);
    Row offset=INPUT(load(p));
    READ(p,apart ? constants+CROWD_CONST_STEP : CROWD_CONST_STEP_ROW,8);
    Row step=twice(INPUT(pair(p)));
    Candidates candidates;
    decode(&candidates,raw,cu,cw,offset,step,&checks);
    if (apart) {
        READ(p,constants+CROWD_CONST_NEVER,16);
        Row never=INPUT(load(p));
        READ(p,constants+CROWD_CONST_PENALTY,8);
        Row penalty=INPUT(pair(p));
        READ(p,call->pen_cell,8);
        tables.pen_at=address(p);
        READ(tables.pen,tables.pen_at,512);
        check_table(&checks,tables.pen,guard.fz);
        if (overlap(tables.pen_at,512,tables.score_at,512) || overlap(tables.pen_at,512,tables.bytes_at,256))
            FAIL(CROWD_ALIAS);
        Row coeff=MUL(ishare,it), aw=DOT(W,avoid), ou=DOT(off,U), au=DOT(U,avoid), ow=DOT(off,W);
        Row reach=MUL(share,T), rc=cross(&guard,n,rdir);
        Apart params;
        params.bu=twice(MUL(coeff,au)); params.bw=twice(MUL(coeff,aw));
        params.reach2=twice(MUL(reach,reach)); params.lu=twice(MUL(reach,ou)); params.lw=twice(MUL(reach,ow));
        Row extent=magnitude(DOT(off,rc));
        Row ratio=PDIV(closing,maximum(&guard,extent,dup0(rs)));
        Row sd=cross(&guard,off,n), pv=MUL(ratio,dup0(rs)), hd=DOT(sd,rv);
        Row nonnegative=le(Z,pv);
        sd=XOR(sd,AND(twice(lt(hd,Z)),sign_bit()));
        Row along=DOT(avoid,sd), st=MUL(twice(T),sd);
        Row fallback=MUL(along,lo(neg(ishare)));
        params.limit=twice(select4(nonnegative,penalty,fallback));
        params.along_w=twice(DOT(W,st)); params.along_u=twice(DOT(U,st));
        params.gap=twice(gap); params.pv=twice(pv); params.never=never; params.ones=ones;
        apart_loop(o,&checks,&candidates,&tables,&params);
        tables.penalty=1;
    } else {
        READ(p,tables.acc_at,16);
        Row acc=INPUT(load(p));
        if (overlap(tables.acc_at,16,tables.score_at,512) || overlap(tables.acc_at,16,tables.bytes_at,256))
            FAIL(CROWD_ALIAS);
        Row away=zero_exp0(dist2) ? MUL(off,Z) : DIV(off,twice(ROOT(dist2)));
        Row depth=ROOT(lo(neg(gap)));
        Row push=twice(MUL(PDIV(depth,share),k));
        tables.acc=ADD(acc,MUL(away,push)); tables.accumulator=1;
        overlap_loop(o,&checks,&candidates,tables.score,U,W,twice(T),twice(share),avoid,away,step);
        Row tu=MUL(load(candidates.u+128),twice(T)), tw=MUL(load(candidates.w+128),twice(T));
        Row wx=ADD(MUL(tu,SPLAT(U,0)),MUL(tw,SPLAT(W,0)));
        Row wy=ADD(MUL(tu,SPLAT(U,1)),MUL(tw,SPLAT(W,1)));
        Row wz=ADD(MUL(tu,SPLAT(U,2)),MUL(tw,SPLAT(W,2)));
        __asm__ volatile(""::"x"(wx),"x"(wy),"x"(wz));
    }
    tables.scores=1;
finish:
    return finish_whole(&mem,&guard,&checks,&tables,call->store,saved,o,why);
}

INLINE Batch boundary(Batch *bad,Batch v) {
    *bad=BOR(*bad,BF(IEQ(BI(abs_batch(v)),ICON(0x00800000))));
    return v;
}
#define CM(a,b) boundary(&boundary_hit,BMULT((a),(b)))
INLINE Row nan_read(Row v) { return F(_mm_cmpgt_epi32(I(magnitude(v)),_mm_set1_epi32(0x7f800000))); }
INLINE Row invalid_read(Row v,int fz) {
    return fz ? invalid_output(v) : nan_read(v);
}
INLINE void update_winner(Row score,Row *best,Row *indices,Word index) {
    Row better=lt(*best,score);
    *best=select4(better,score,*best);
    *indices=select4(better,F(index),*indices);
}

int crowd_choose(const CrowdChooseCall *call,CrowdChooseOut *o,int *why) {
    Memory mem={call->range,0,0,0};
    Bytes p,raw,times,pen;
    unsigned saved=status();
    READ(p,call->monitor_cell,8);
    Bytes cell=p;
    READ(raw,call->bytes_base+CROWD_BYTES_FIRST_GROUP,256);
    READ(times,call->times,512);
    READ(pen,call->pen,512);
    uint64_t monitor=address(cell);
    if (!monitor) FAIL(CROWD_MONITOR);
    READ(p,monitor+CROWD_MONITOR_STREAM,8);
    uint64_t stream=address(p);
    if (stream) {
        READ(p,stream+CROWD_STREAM_STATE,8);
        uint64_t q=address(p);
        READ(p,q+CROWD_STATE_RECORDING,1);
        if (*p) FAIL(CROWD_MONITOR);
    }
    int fz=call->fz;
    Row du=twice(pair(call->desire_u)), dw=twice(pair(call->desire_w)), scale=twice(pair(call->scale));
    Row invalid=OR(invalid_read(du,fz),OR(invalid_read(dw,fz),invalid_read(scale,fz)));
#define READ_ROW(name) Row name=load(call->name); invalid=OR(invalid,invalid_read(name,fz))
    READ_ROW(cand_u); READ_ROW(cand_w); READ_ROW(offset); READ_ROW(step); READ_ROW(threshold);
    READ_ROW(reach); READ_ROW(bias); READ_ROW(shape); READ_ROW(gain); READ_ROW(axis_u); READ_ROW(axis_w);
    READ_ROW(side_u); READ_ROW(side_w); READ_ROW(k_u); READ_ROW(k_w); READ_ROW(w_far); READ_ROW(w_near);
    READ_ROW(best);
#undef READ_ROW
    if (_mm_movemask_ps(invalid)) FAIL(CROWD_VALUE);
    Batch table_invalid=BZERO;
    for (int i=0;i<512;i+=4*LANES) {
        Batch t=BLOAD(times+i), pv=BLOAD(pen+i);
        table_invalid=BOR(table_invalid,BOR(BF(IGT(BI(abs_batch(t)),ICON(0x7f800000))),
                                             BF(IGT(BI(abs_batch(pv)),ICON(0x7f800000)))));
        if (fz) table_invalid=BOR(table_invalid,BOR(too_small(t,0x00800000),too_small(pv,0x00800000)));
    }
    if (BMASK(table_invalid)) FAIL(CROWD_VALUE);
    set_status(fz ? 0x9fc0 : 0x1f80);
    Candidates v;
    save(v.u,cand_u); save(v.w,cand_w);
    Batch boundary_hit=BZERO;
    for (int i=0;i<128;i+=LANES) {
        Batch u,w;
        unpack(raw+2*i,&u,&w);
        BSAVE(v.u+4+i,BADD(bcast(offset),CM(bcast(step),u)));
        BSAVE(v.w+4+i,BADD(bcast(offset),CM(bcast(step),w)));
    }
    Row mask=load(call->lane_mask), best_index=load(call->best_index);
    Word index=I(load(call->index)), stride=I(load(call->index_step));
    for (int i=0;i<128;i+=LANES) {
        Batch u=BLOAD(v.u+i), w=BLOAD(v.w+i);
        Batch time=arm_max(BLOAD(times+4*i),bcast(step));
        Batch ak=CM(BADD(CM(bcast(k_w),w),CM(bcast(k_u),u)),bcast(gain));
        Batch ad=BSUB(CM(bcast(gain),BADD(CM(u,bcast(du)),CM(w,bcast(dw)))),bcast(bias));
        Batch second=blt(ak,ad);
        Batch approach=pick(second,ad,ak);
        /* A partial lane mask can expose the sign and payload of a generated NaN. */
        approach=pick(BUNORD(approach,approach),BF(ICON(0x7fc00000)),approach);
        approach=BAND(approach,bcast(mask));
        Batch weight=pick(second,bcast(w_far),bcast(w_near));
        Batch spread=CM(bcast(scale),CM(bcast(shape),BADD(CM(u,u),CM(CM(w,w),weight))));
        Batch lateral=CM(bcast(scale),BADD(CM(bcast(axis_w),w),
                         BADD(CM(bcast(axis_u),u),BSUB(approach,spread))));
        Batch side=BADD(CM(bcast(side_w),w),CM(bcast(side_u),u));
        Batch facing=CM(time,CM(side,bcast(scale)));
        Batch quotient=boundary(&boundary_hit,BDIVIDE(bcast(reach),time));
        Batch urgency=BANDNOT(blt(facing,bcast(threshold)),quotient);
        Batch score=BSUB(BADD(BLOAD(pen+4*i),lateral),urgency);
#ifdef __AVX2__
        /* Strict improvements in guest order preserve the earlier group's index on a tie. */
        update_winner(_mm256_castps256_ps128(score),&best,&best_index,index);
        index=_mm_add_epi32(index,stride);
        update_winner(_mm256_extractf128_ps(score,1),&best,&best_index,index);
#else
        update_winner(score,&best,&best_index,index);
#endif
        index=_mm_add_epi32(index,stride);
    }
    if (BMASK(boundary_hit)) FAIL(CROWD_VALUE);
    save(o->best,best); save(o->best_index,best_index);
finish:
    set_status(saved);
    *why=mem.error;
    return !mem.error;
}
