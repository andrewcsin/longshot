#include "physics_contact.h"
#include <immintrin.h>
#include <string.h>

typedef unsigned char Byte;
typedef __m128 V;
typedef __m128d D;
typedef struct { V bad; } Audit;
typedef struct { V x, y, z; } Triple;
typedef struct { D xy, z; } Position;
typedef struct { V row[3], col[3], inertia, linear, angular; Position center; } Body;

#define INLINE static inline __attribute__((always_inline))
#define SPLAT(v, i) _mm_shuffle_ps(v,v,_MM_SHUFFLE(i,i,i,i))
#define ZERO _mm_setzero_ps()
#define FN(v) _mm_set1_ps(v)
INLINE V neg(V v) { return _mm_xor_ps(v, FN(-0.0f)); }
INLINE V absvec(V v) { return _mm_andnot_ps(FN(-0.0f),v); }
INLINE V xyz(V v) { return _mm_and_ps(v, _mm_castsi128_ps(_mm_set_epi32(0,-1,-1,-1))); }
INLINE V choose(V mask, V a, V b) {
#ifdef __SSE4_1__
    return _mm_blendv_ps(b,a,mask);
#else
    return _mm_or_ps(_mm_and_ps(mask,a),_mm_andnot_ps(mask,b));
#endif
}
INLINE V last(V a, V b) {
#ifdef __SSE4_1__
    return _mm_blend_ps(a,b,8);
#else
    return _mm_or_ps(xyz(a), _mm_and_ps(b,_mm_castsi128_ps(_mm_set_epi32(-1,0,0,0))));
#endif
}
INLINE V rd(const Byte *p) { return _mm_loadu_ps((const float *)p); }
INLINE V pair(const Byte *p) {
    V v = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)p));
    return _mm_movelh_ps(v,v);
}
INLINE float rf(const Byte *p) { float v; memcpy(&v,p,4); return v; }
INLINE uint32_t word(const Byte *p) { uint32_t v; memcpy(&v,p,4); return v; }
INLINE uint64_t wide(const Byte *p) { uint64_t v; memcpy(&v,p,8); return v; }
INLINE void wr(Byte *p,V v) { _mm_storeu_ps((float *)p,v); }
INLINE float first(V v) { return _mm_cvtss_f32(v); }

/* A biased unsigned interval test on doubled bits drops the sign. Both
   signed zeros are accepted separately. Accumulate errors across lanes. */
INLINE V checked(Audit *a, V v) {
    __m128i bits = _mm_castps_si128(v);
    __m128i twice = _mm_add_epi32(bits,bits);
    __m128i biased = _mm_add_epi32(twice,_mm_set1_epi32(0x40000000));
    __m128i outside = _mm_cmpgt_epi32(biased,_mm_set1_epi32((int)0xfdffffff));
    outside = _mm_andnot_si128(_mm_cmpeq_epi32(twice,_mm_setzero_si128()),outside);
    a->bad = _mm_or_ps(a->bad,_mm_castsi128_ps(outside));
    return v;
}
#define CK(v) checked(a,(v))
#define PLUS(x,y) CK(_mm_add_ps((x),(y)))
#define MINUS(x,y) CK(_mm_sub_ps((x),(y)))
#define TIMES(x,y) CK(_mm_mul_ps((x),(y)))

INLINE void check_comparable(Audit *a,V v) {
    V mag = absvec(v);
    V subnormal = _mm_and_ps(_mm_cmpneq_ps(mag,ZERO),_mm_cmplt_ps(mag,FN(0x1p-126f)));
    a->bad = _mm_or_ps(a->bad,_mm_or_ps(_mm_cmpunord_ps(v,v),subnormal));
}
INLINE D check_d(Audit *a,D v) {
    D m = _mm_andnot_pd(_mm_set1_pd(-0.0),v);
    D outside = _mm_or_pd(_mm_cmplt_pd(m,_mm_set1_pd(0x1p-63)),_mm_cmpnlt_pd(m,_mm_set1_pd(0x1p63)));
    a->bad = _mm_or_ps(a->bad,_mm_castpd_ps(_mm_andnot_pd(_mm_cmpeq_pd(m,_mm_setzero_pd()),outside)));
    return v;
}
INLINE Position position(Audit *a,const Byte *p) {
    Position r = {check_d(a,_mm_loadu_pd((const double *)p)),
                  check_d(a,_mm_load_sd((const double *)(p+16)))};
    return r;
}
INLINE Position translate(Audit *a,Position p,V v) {
    Position r = {check_d(a,_mm_add_pd(p.xy,_mm_cvtps_pd(v))),
                  check_d(a,_mm_add_pd(p.z,_mm_cvtps_pd(_mm_movehl_ps(v,v))))};
    return r;
}
INLINE V difference(Audit *a, Position p, Position q) {
    D xy = check_d(a,_mm_sub_pd(p.xy,q.xy)), zw = check_d(a,_mm_sub_pd(p.z,q.z));
    return CK(_mm_movelh_ps(_mm_cvtpd_ps(xy),_mm_cvtpd_ps(zw)));
}
INLINE V quotient(V num,V den) {
    /* A nonzero divisor has already passed the operand check. */
    return _mm_andnot_ps(_mm_cmpeq_ps(den,ZERO),_mm_div_ps(num,den));
}
INLINE V maximum(V x,V y) { return _mm_and_ps(_mm_max_ps(x,y),_mm_max_ps(y,x)); }
INLINE V minimum(V x,V y) { return _mm_or_ps(_mm_min_ps(x,y),_mm_min_ps(y,x)); }
INLINE V sum3(Audit *a,V p) {
    return PLUS(PLUS(SPLAT(p,0),SPLAT(p,1)),SPLAT(p,2));
}
INLINE V dot(Audit *a,V x,V y) { return sum3(a,TIMES(x,y)); }
INLINE V cross(Audit *a,V x,V y) {
    V xy = _mm_shuffle_ps(x,x,_MM_SHUFFLE(3,0,2,1));
    V yy = _mm_shuffle_ps(y,y,_MM_SHUFFLE(3,0,2,1));
    V v = MINUS(TIMES(x,yy),TIMES(xy,y));
    return _mm_shuffle_ps(v,v,_MM_SHUFFLE(3,0,2,1));
}
INLINE V combine(Audit *a,const V basis[3],V v) {
    return PLUS(PLUS(TIMES(basis[0],SPLAT(v,0)),TIMES(basis[1],SPLAT(v,1))),
                TIMES(basis[2],SPLAT(v,2)));
}
INLINE Triple columns(V v) {
    Triple r = {SPLAT(v,0), SPLAT(v,1), SPLAT(v,2)}; return r;
}
INLINE Triple arm_columns(Audit *a,V arm,const Triple *off) {
    /* Slot zero is the base arm itself, including its zero sign. */
    const V use = _mm_castsi128_ps(_mm_set_epi32(-1,-1,-1,0));
    Triple r = columns(arm);
    r.x=choose(use,PLUS(r.x,off->x),r.x);
    r.y=choose(use,PLUS(r.y,off->y),r.y);
    r.z=choose(use,PLUS(r.z,off->z),r.z);
    return r;
}
INLINE Triple cross_columns(Audit *a, Triple x, Triple y) {
    Triple r = {MINUS(TIMES(x.y,y.z),TIMES(x.z,y.y)), MINUS(TIMES(x.z,y.x),TIMES(x.x,y.z)),
                MINUS(TIMES(x.x,y.y),TIMES(x.y,y.x))};
    return r;
}
INLINE V project_final(Audit *a,Triple u,Triple v) {
    return _mm_add_ps(PLUS(TIMES(u.x,v.x),TIMES(u.y,v.y)),TIMES(u.z,v.z));
}
INLINE V project(Audit *a,Triple u,Triple v) { return CK(project_final(a,u,v)); }
INLINE Triple rotate_columns(Audit *a,const Body *b,Triple v) {
    Triple r = {project(a,v,columns(b->row[0])),project(a,v,columns(b->row[1])),
                project(a,v,columns(b->row[2]))}; return r;
}
INLINE void load_body(Audit *a,Body *b,const Byte *center,const Byte *rotation,
                      V offset,const Byte *motion,const Byte *inertia) {
    b->center=translate(a,position(a,center),CK(xyz(offset)));
    for (int k=0;k<3;++k) b->col[k]=b->row[k]=CK(xyz(rd(rotation+16*k)));
    V unused=ZERO;
    _MM_TRANSPOSE4_PS(b->col[0],b->col[1],b->col[2],unused);
    b->inertia=CK(rd(inertia));
    b->angular=xyz(rd(motion));
    /* At +0x34 the linear components are stored in z, x, y order. */
    V v=rd(motion+12);
    b->linear=xyz(_mm_shuffle_ps(v,v,_MM_SHUFFLE(3,0,2,1)));
}

typedef struct { uint64_t addr,len; } Span;
INLINE int overlaps(Span a,Span b) {
    return a.addr < b.addr+b.len && b.addr < a.addr+a.len;
}
typedef struct {
    const Byte *s,*m,*p,*t,*motion[2],*id[2],*cache,*prop;
    unsigned n, rows_end, length;
    uint64_t prop_at;
} Inputs;

/* The resolver pointers start at the first allowed byte. Callers of these
   helpers use offsets from the guest structure, just as in the layout. */
INLINE const Byte *step_at(const Inputs *in,unsigned offset) {
    return in->s+(offset-0x10);
}
INLINE const Byte *pair_at(const Inputs *in,unsigned offset) {
    return in->p+(offset-0x10);
}
INLINE const Byte *motion_at(const Inputs *in,unsigned k,unsigned offset) {
    return in->motion[k]+(offset-0x28);
}
INLINE void add_store(ContactOut *o,uint64_t addr,unsigned size,unsigned offset) {
    o->store[o->nstores++] = (ContactStore){addr,size,offset};
}

/* Resolve once per span. Use a common table for the frame and output
   disjointness checks, with separate handling of read/modify/write spans. */
static int resolve(const ContactCall *c,Inputs *in,ContactOut *o) {
    Span read[12];
    unsigned nr=0;
#define READ(ptr,base,size) do { \
    Span st={(base),(size)}; read[nr++]=st; \
    (ptr)=c->range(st.addr,st.len); if (!(ptr)) return CONTACT_RANGE; \
} while(0)
    READ(in->m,c->manifold,0x110);
    unsigned n=word(in->m+0x58);
    if (n-1>=4) return CONTACT_COUNT;
    in->n=n;
    READ(in->s,c->step+16,0xe0);
    READ(in->p,c->pair+16,0x100);
    READ(in->t,c->masses,0x28);
    const Byte *mods;
    READ(mods,wide(pair_at(in,0xf8))+0x990,8);
    if (wide(mods)&wide(pair_at(in,0xe8))) return CONTACT_MODIFIER;
    for (int k=0;k<2;k++) {
        const Byte *ptr;
        READ(ptr,k?c->body_b:c->body_a,16);
        READ(in->id[k],wide(ptr)+0x58,4);
        READ(in->motion[k],wide(ptr+8)+0x28,0x34);
    }
    const Byte *stack_args;
    READ(stack_args,c->stack,0x30);
#undef READ
    unsigned e=c->extras, fr=c->friction;
    unsigned rows=0x40+32*n+(fr?128:0);
    unsigned len=rows+(e?16:0)+16*((e&1)+((e>>1)&1))+
        32*(((e>>2)&1)+((e>>3)&1)+((e>>4)&1))+(e>=32?8:0);
    uint64_t cache=wide(in->t+32)+16;
    /* Only the used rows are read. */
    Span writes[3]={{c->out,len},{cache,fr?48:32}};
    unsigned nw=2;
    in->cache=c->range(cache,writes[1].len);
    if (!in->cache) return CONTACT_RANGE;
    in->prop=NULL;
    if (fr && word(pair_at(in,0xdc)) && wide(in->m+0xa0)) {
        in->prop_at=wide(in->m+0xa0)+0x2c;
        in->prop=c->range(in->prop_at,1);
        if (!in->prop) return CONTACT_RANGE;
        writes[nw++]=(Span){in->prop_at,1};
    }
    Span frame={c->stack-0x1e0,0x1e0};
    for (unsigned i=0;i<nw;++i) {
        if (!c->store(writes[i].addr,writes[i].len)) return CONTACT_STORE;
        if (overlaps(writes[i],frame)) return CONTACT_ALIAS;
        for (unsigned j=0;j<i;++j)
            if (overlaps(writes[i],writes[j])) return CONTACT_ALIAS;
    }
    for (unsigned i=0;i<nr;++i) {
        if (overlaps(read[i],frame) || overlaps(read[i],writes[0]) ||
            overlaps(read[i],writes[1]) || (nw==3 && overlaps(read[i],writes[2])))
            return CONTACT_ALIAS;
    }
    in->length=len;
    in->rows_end=rows;
    o->nstores=0;
    add_store(o,c->out,0x36,0);
    add_store(o,c->out+0x38,rows+(e?9:0)-0x38,0x38);
    if (e && len>rows+16) add_store(o,c->out+rows+16,len-rows-16,rows+16);
    add_store(o,cache,writes[1].len,len);
    if (in->prop) add_store(o,in->prop_at,1,len+48);
    return CONTACT_DONE;
}

typedef struct {
    Position base;
    V norm, offset[2], normal_a, mass, dist, offsets[3], scale, rate;
    Triple shift;
    Body body[2];
} Geometry;

static void geometry(Audit *a,const ContactCall *c,const Inputs *in,Geometry *g) {
    const Byte *m=in->m;
    g->norm=CK(xyz(rd(m+0x60)));
    g->base=position(a,m+0x40);
    g->dist=CK(rd(m+0x30));
    V zero=ZERO;
    V o1=g->offsets[0]=rd(m), o2=g->offsets[1]=rd(m+16), o3=g->offsets[2]=rd(m+32);
    _MM_TRANSPOSE4_PS(zero,o1,o2,o3);
    g->shift=(Triple){CK(zero),CK(o1),CK(o2)};
    g->offset[0]=rd(pair_at(in,0x40));
    g->offset[1]=rd(pair_at(in,0x50));
    for (unsigned k=0;k<(c->one_body?1u:2u);++k)
        load_body(a,&g->body[k],pair_at(in,0x10+24*k),pair_at(in,0x60+48*k),g->offset[k],in->motion[k],in->t+16*k);
    g->normal_a=combine(a,g->body[0].col,g->norm);
    V ia=g->body[0].inertia;
    g->mass=SPLAT(ia,3);
    if (!c->one_body) {
        V ib=g->body[1].inertia;
        g->mass=PLUS(g->mass,SPLAT(ib,3));
    }
    g->scale=CK(pair(step_at(in,0x10)));
    g->rate=pair(step_at(in,0x70));
}

static void header(Audit *a,const ContactCall *c,const Inputs *in,const Geometry *g,Byte *out) {
    const Byte *m=in->m;
    unsigned kind=word(pair_at(in,0xf0))&0xffff;
    V imp=FN(rf(pair_at(in,0xd0)));
    check_comparable(a,imp);
    uint16_t flags=(c->record_flag&1)|c->friction|((m[0x99]>>4)&2)|4|
        ((kind&0x390)?64:0)|(c->one_body<<7)|
        ((first(imp)<0x1.fep63f)<<8)|((m[0x94]!=0)<<10)|
        ((*pair_at(in,0x108))<<11)|((c->flag_12&1)<<12);
    if (c->one_body && (kind&1)) {
        V q=xyz(rd(motion_at(in,0,0x4c)));
        CK(q);
        V thr=FN(rf(step_at(in,0x58))),left,right;
        if (m[0x9a]&64) {
            CK(thr);
            left=_mm_mul_ps(thr,thr);
            V sq=TIMES(q,q);
            right=_mm_add_ps(SPLAT(sq,0),PLUS(SPLAT(sq,1),SPLAT(sq,2)));
        } else {
            V norm=g->norm;
            V zxy=_mm_shuffle_ps(norm,norm,_MM_SHUFFLE(3,1,0,2));
            V v=TIMES(q,zxy);
            right=neg(_mm_add_ps(SPLAT(v,0),PLUS(SPLAT(v,1),SPLAT(v,2))));
            left=thr;
        }
        check_comparable(a,left);
        check_comparable(a,right);
        flags|=(first(left)<first(right))<<13;
    }
    memcpy(out,&flags,2);
    out[2]=((m[0x9a]>>2)&2)|((*pair_at(in,0x10a))<<2);
    out[3]=c->block_size>>4;
    out[4]=in->n;
    out[5]=c->extras;
    out[6]=((m[0x94]&7)<<5)|(c->solver_bits<<3)|((*pair_at(in,0x10a))?4:in->n);
    out[7]=(*pair_at(in,0xd4));
    memcpy(out+8,in->id[0],4);
    memcpy(out+12,in->id[1],4);
    wr(out+16,last(g->norm,imp));
    memcpy(out+32,m+0xa0,8);
    for (int k=0;k<2;++k) {
        uint32_t id=word(motion_at(in,k,0x58));
        if (id==0x7fffffff) id=0;
        memcpy(out+40+4*k,&id,4);
    }
    V scaled=TIMES(g->normal_a,FN(1966080000.0f));
    /* Negative overflow already yields INT_MIN with cvttps. */
    __m128i ints=_mm_cvttps_epi32(scaled);
    __m128i high=_mm_castps_si128(_mm_cmpge_ps(scaled,FN(0x1p31f)));
    ints=_mm_or_si128(_mm_andnot_si128(high,ints),_mm_srli_epi32(high,1));
    ints=_mm_srai_epi32(_mm_xor_si128(ints,_mm_set1_epi32((int)0x80000000)),16);
    _mm_storel_epi64((__m128i *)(out+48),_mm_packs_epi32(ints,ints));
}

/* Keep the four slots together through the cache update. Transpose only
   once the final A and B rows are ready for their interleaved stores. */
INLINE Triple normal_terms(Audit *a,Triple u,V inertia) {
    Triple r={TIMES(TIMES(u.x,u.x),SPLAT(inertia,0)),TIMES(TIMES(u.y,u.y),SPLAT(inertia,1)),
              TIMES(TIMES(u.z,u.z),SPLAT(inertia,2))}; return r;
}
static void normal_rows(Audit *a,const ContactCall *c,const Inputs *in,const Geometry *g,Byte *out) {
    const Body *ba=&g->body[0],*bb=&g->body[1];
    Triple norm=columns(g->norm);
    Triple arms=arm_columns(a,difference(a,g->base,ba->center),&g->shift);
    V sep=_mm_add_ps(g->dist,project(a,arms,norm));
    __m128i hi=_mm_srai_epi32(_mm_castps_si128(sep),16);
    _mm_storel_epi64((__m128i *)(out+56),_mm_packs_epi32(hi,hi));
    Triple u=rotate_columns(a,ba,cross_columns(a,arms,norm));
    Triple k=normal_terms(a,u,ba->inertia);
    Triple v={ZERO,ZERO,ZERO};
    if (!c->one_body) {
        arms=arm_columns(a,difference(a,g->base,bb->center),&g->shift);
        v=rotate_columns(a,bb,cross_columns(a,norm,arms));
        Triple t=normal_terms(a,v,bb->inertia);
        k=(Triple){PLUS(k.x,t.x),PLUS(k.y,t.y),PLUS(k.z,t.z)};
    }
    V eff=quotient(g->scale,PLUS(g->mass,PLUS(PLUS(k.x,k.y),k.z)));
    unsigned lock=(*pair_at(in,0x10b));
    if (lock&7) {
        if (lock&9) u.x=ZERO;
        if (lock&0x12) u.y=ZERO;
        if (lock&0x24) u.z=ZERO;
    }
    V c0=CK(rd(in->cache)), c1=CK(rd(in->cache+16));
    V soft=CK(pair(step_at(in,0x60))),clamp=CK(pair(pair_at(in,0xc0)));
    V lim=TIMES(soft,clamp), slop=CK(pair(pair_at(in,0xc8))),bias;
    V ang=project_final(a,u,columns(CK(ba->angular))), rv=ba->linear;
    if (!c->one_body) {
        ang=_mm_add_ps(CK(ang),project(a,v,columns(CK(bb->angular))));
        rv=_mm_sub_ps(CK(rv),CK(bb->linear));
    }
    if (in->m[0x96]) {
        bias=maximum(minimum(TIMES(g->dist,slop),lim),ZERO);
    } else {
        c1=PLUS(c1,TIMES(CK(g->rate),PLUS(CK(ang),dot(a,g->norm,CK(rv)))));
        bias=minimum(TIMES(slop,c0),lim);
    }
    V diff=MINUS(g->dist,c0), mc=MINUS(minimum(c1,ZERO),diff);
    V gate=_mm_and_ps(mc,_mm_cmpgt_ps(mc,_mm_add_ps(lim,TIMES(bias,FN(2.0f)))));
    V tiny=FN(-0x1p-23f);
    V keep=_mm_and_ps(_mm_cmpgt_ps(_mm_add_ps(g->dist,lim),c1),_mm_cmpge_ps(c0,tiny));
    V low=MINUS(g->dist,bias);
    V corrected=MINUS(PLUS(bias,c0),gate);
    V next0=choose(keep,c0,minimum(maximum(corrected,low),tiny));
    V next1=choose(keep,g->dist,_mm_add_ps(MINUS(diff,bias),gate));
    V erp=CK(pair(step_at(in,0xe0))), b=_mm_mul_ps(neg(erp),CK(next1));
    V oa=g->offset[0],ob=g->offset[1];
    check_comparable(a,oa);
    check_comparable(a,ob);
    if (_mm_movemask_ps(_mm_cmpneq_ps(_mm_or_ps(absvec(oa),absvec(ob)),ZERO))) {
        V delta=dot(a,MINUS(CK(xyz(oa)),CK(xyz(ob))),g->norm);
        V x=MINUS(PLUS(next1,next0),delta);
        next1=maximum(x,TIMES(clamp,neg(soft)));
        next0=_mm_sub_ps(x,next1);
        b=_mm_mul_ps(_mm_sub_ps(ZERO,next1),erp);
    }
    wr(out+in->length,next0);
    wr(out+in->length+16,next1);
    _MM_TRANSPOSE4_PS(u.x,u.y,u.z,eff);
    _MM_TRANSPOSE4_PS(v.x,v.y,v.z,b);
    wr(out+64,u.x); wr(out+80,v.x);
    if (in->n>1) { wr(out+96,u.y); wr(out+112,v.y); }
    if (in->n>2) { wr(out+128,u.z); wr(out+144,v.z); }
    if (in->n>3) { wr(out+160,eff); wr(out+176,b); }
}

typedef struct { V t1,t2,n; } Axes;
typedef struct { V a,b,c,n; } Gram;

INLINE Gram gram(Audit *a,Axes axes,V inertia) {
    inertia=xyz(inertia);
    Gram r={TIMES(TIMES(axes.t1,axes.t1),inertia),TIMES(TIMES(axes.t2,axes.t2),inertia),
            TIMES(TIMES(axes.t1,axes.t2),inertia),TIMES(TIMES(axes.n,axes.n),inertia)};
    return r;
}
static void friction_rows(Audit *a,const ContactCall *c,const Inputs *in,const Geometry *g,Byte *out) {
    unsigned n=in->n;
    const Body *ba=&g->body[0],*bb=&g->body[1];
    V inv=FN(1.0f/(float)n), os=ZERO;
    float ds=0.0f;
    for (unsigned i=0;i<n;++i) {
        if (i) os=PLUS(os,xyz(g->offsets[i-1]));
        ds=first(PLUS(FN(ds),FN(rf(in->m+48+4*i))));
    }
    Position center=translate(a,g->base,TIMES(os,inv));
    V gc=difference(a,center,g->base),ga=difference(a,center,ba->center);
    V normal=g->norm,fa=PLUS(ga,TIMES(normal,TIMES(FN(ds),inv)));
    V sq=TIMES(normal,normal),xy=PLUS(SPLAT(sq,0),SPLAT(sq,1)),xz=PLUS(SPLAT(sq,0),SPLAT(sq,2));
    V tangent,length;
    if (first(xy)>first(xz)) {
        tangent=_mm_setr_ps(-first(SPLAT(normal,1)),first(normal),0,0);
        length=xy;
    } else {
        tangent=_mm_setr_ps(-first(SPLAT(normal,2)),0,first(normal),0);
        length=xz;
    }
    V il=CK(quotient(FN(1.0f),CK(_mm_sqrt_ps(length))));
    V t1=TIMES(tangent,il), t2=TIMES(cross(a,normal,tangent),il);
    Axes ar={combine(a,ba->col,cross(a,fa,t1)),combine(a,ba->col,cross(a,fa,t2)),g->normal_a};
    Axes br={ZERO,ZERO,ZERO};
    Gram terms=gram(a,ar,ba->inertia);
    V gb=ZERO;
    if (!c->one_body) {
        gb=difference(a,center,bb->center);
        br=(Axes){combine(a,bb->col,cross(a,t1,gb)),combine(a,bb->col,cross(a,t2,gb)),
                  combine(a,bb->col,_mm_sub_ps(ZERO,normal))};
        Gram v=gram(a,br,bb->inertia);
        terms=(Gram){PLUS(terms.a,v.a),PLUS(terms.b,v.b),PLUS(terms.c,v.c),PLUS(terms.n,v.n)};
    }
    V gg=_mm_add_ps(dot(a,gc,gc),FN(0x1p-46f));
    V h=CK(_mm_castsi128_ps(_mm_add_epi32(_mm_srai_epi32(_mm_castps_si128(gg),1),_mm_set1_epi32(0x1fbb4000))));
    _MM_TRANSPOSE4_PS(terms.a,terms.b,terms.c,terms.n);
    V kk=PLUS(_mm_movelh_ps(g->mass,ZERO),PLUS(PLUS(terms.a,terms.b),terms.c));
    V k11=SPLAT(kk,0), k22=SPLAT(kk,1), k12=SPLAT(kk,2), kn=SPLAT(kk,3);
    V det=MINUS(TIMES(k11,k22),TIMES(k12,k12));
    V divs=_mm_movelh_ps(det,TIMES(TIMES(h,h),kn));
    V qs=quotient(g->scale,divs), qa=CK(SPLAT(qs,0)),qb=CK(SPLAT(qs,1)),qn=SPLAT(qs,3);
    V mu=FN(rf(pair_at(in,0xd8)));
    if (!(c->friction&32)) {
        float impulse;
        memcpy(&impulse,&c->impulse_sum,4);
        V scale=TIMES(CK(FN(rf(step_at(in,0x88)))),CK(FN(impulse)));
        scale=TIMES(scale,CK(FN(rf(step_at(in,0x8c)))));
        scale=TIMES(scale,CK(FN(rf(step_at(in,0x80)))));
        mu=_mm_mul_ps(CK(mu),scale);
    }
    V damp=pair(step_at(in,0xe8)),dp1=ZERO,dp2=ZERO,nc=ZERO;
    V wa=combine(a,ba->row,CK(ba->angular)),wb=ZERO;
    V dv=_mm_add_ps(CK(ba->linear),cross(a,wa,ga));
    if (!c->one_body) {
        wb=combine(a,bb->row,CK(bb->angular));
        dv=_mm_sub_ps(CK(dv),PLUS(CK(bb->linear),cross(a,wb,gb)));
    }
    if (!word(pair_at(in,0xdc))) {
        V dw=c->one_body?wa:MINUS(wa,wb);
        V vr=last(CK(dv),dot(a,normal,dw));
        V cc=TIMES(PLUS(CK(rd(in->cache+32)),TIMES(CK(g->rate),vr)),CK(FN(rf(pair_at(in,0xe0)))));
        V ccxyz=xyz(cc),pn=dot(a,normal,ccxyz);
        nc=last(_mm_sub_ps(cc,TIMES(normal,pn)),cc);
        CK(damp);
        dp1=_mm_mul_ps(SPLAT(damp,0),dot(a,t1,ccxyz));
        dp2=_mm_mul_ps(SPLAT(damp,1),dot(a,t2,ccxyz));
    } else if (in->prop) {
        out[in->length+48]=*in->prop & ~8;
    }
    wr(out+in->length+32,nc);
    Byte *f=out+in->rows_end-128;
    wr(f,last(t1,dp1));
    wr(f+16,last(ar.t1,_mm_mul_ps(k22,qb)));
    wr(f+32,last(br.t1,neg(_mm_mul_ps(k12,qa))));
    wr(f+48,last(t2,dp2));
    wr(f+64,last(ar.t2,_mm_mul_ps(k11,qa)));
    wr(f+80,last(br.t2,mu));
    wr(f+96,last(_mm_mul_ps(h,ar.n),qn));
    V spin=_mm_mul_ps(TIMES(CK(SPLAT(damp,0)),h),SPLAT(nc,3));
    wr(f+112,last(_mm_mul_ps(h,br.n),spin));
}

INLINE V box_bound(Audit *a,D x,int upper) {
    D plus=upper?_mm_cmpge_pd(x,_mm_setzero_pd()):_mm_cmple_pd(x,_mm_setzero_pd());
    __m128i step=_mm_set1_epi64x(1LL<<28);
    __m128i delta=_mm_sub_epi64(_mm_and_si128(_mm_castpd_si128(plus),_mm_slli_epi64(step,1)),step);
    D moved=_mm_castsi128_pd(_mm_add_epi64(_mm_castpd_si128(x),delta));
    check_d(a,_mm_andnot_pd(_mm_cmpeq_pd(x,_mm_setzero_pd()),moved));
    return _mm_cvtpd_ps(moved);
}
static void box(Audit *a,const Inputs *in,const Geometry *g,Byte *out) {
    Position lo=g->base, hi=lo;
    for (unsigned i=1;i<in->n;++i) {
        Position pt=translate(a,g->base,CK(g->offsets[i-1]));
        lo.xy=_mm_min_pd(lo.xy,pt.xy); lo.z=_mm_min_pd(lo.z,pt.z);
        hi.xy=_mm_max_pd(hi.xy,pt.xy); hi.z=_mm_max_pd(hi.z,pt.z);
    }
    V d=g->dist, dx=SPLAT(d,0);
    if (in->n>=2) dx=maximum(dx,SPLAT(d,1));
    if (in->n==3) dx=maximum(SPLAT(d,2),dx);
    if (in->n==4) dx=maximum(dx,maximum(SPLAT(d,2),SPLAT(d,3)));
    V ex=TIMES(dx,g->norm);
    D x=_mm_cvtps_pd(ex), z=_mm_cvtps_pd(SPLAT(ex,2));
    lo.xy=_mm_min_pd(lo.xy,check_d(a,_mm_add_pd(lo.xy,x)));
    hi.xy=_mm_max_pd(hi.xy,check_d(a,_mm_add_pd(hi.xy,x)));
    lo.z=_mm_min_pd(lo.z,check_d(a,_mm_add_pd(lo.z,z)));
    hi.z=_mm_max_pd(hi.z,check_d(a,_mm_add_pd(hi.z,z)));
    wr(out,_mm_movelh_ps(box_bound(a,lo.xy,0),box_bound(a,lo.z,0)));
    wr(out+16,_mm_movelh_ps(box_bound(a,hi.xy,1),box_bound(a,hi.z,1)));
}
static void extras(Audit *a,unsigned e,const Inputs *in,const Geometry *g,Byte *x) {
    memcpy(x,pair_at(in,0xe8),8);
    x[8]=e;
    x+=16;
    if (e&1) { memset(x,0,16); x+=16; }
    if (e&2) { memset(x,0,16); x+=16; }
    if (e&4) { memcpy(x,in->m+0xd0,32); x+=32; }
    if (e&8) { memcpy(x,in->m+0xf0,32); x+=32; }
    if (e&16) { box(a,in,g,x); x+=32; }
    if (e>=32) memcpy(x,in->m+0xa8,8);
}

int physics_contact(const ContactCall *c,ContactOut *o,int *why) {
    Inputs in;
    int reason=resolve(c,&in,o);
    if (reason) { o->nstores=0; *why=reason; return 0; }
    Audit audit={ZERO};
    Geometry g;
    geometry(&audit,c,&in,&g);
    header(&audit,c,&in,&g,o->bytes);
    normal_rows(&audit,c,&in,&g,o->bytes);
    if (c->friction) friction_rows(&audit,c,&in,&g,o->bytes);
    if (c->extras) extras(&audit,c->extras,&in,&g,o->bytes+in.rows_end);
    if (_mm_movemask_ps(audit.bad)) {
        o->nstores=0;
        *why=CONTACT_VALUE;
        return 0;
    }
    *why=CONTACT_DONE;
    return 1;
}
