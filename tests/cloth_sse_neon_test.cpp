// SPDX-License-Identifier: GPL-3.0-or-later
// game/crates/cloth/kernels/cloth_sse_neon.hpp, the cloth kernels' x86 intrinsics on NEON (AArch64), against Intel's definitions: every lane,
// NaNs of both kinds with payloads, zeros of both signs, infinities, subnormals, integer extremes. The expected bits are
// worked out here from the definitions (orders compared as integers, never with the floats under test).
// Run by tests/test_cloth_sse_neon.py.
#include <immintrin.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>

using U32 = std::uint32_t;
using U64 = std::uint64_t;
using W = std::array<U32, 4>;
using D = std::array<U64, 2>;
using H = std::array<std::uint16_t, 8>;
using B = std::array<std::uint8_t, 16>;

static unsigned checks, failures;

template<class To, class From>
To bits(const From &from) {
    static_assert(sizeof(To) == sizeof(From));
    To to;
    std::memcpy(&to, &from, sizeof to);
    return to;
}

template<class T>
void hex(const T &value) {
    const auto bytes = bits<std::array<unsigned char, sizeof(T)>>(value);
    std::printf("0x");
    for (auto i = bytes.rbegin(); i != bytes.rend(); ++i)
        std::printf("%02x", static_cast<unsigned>(*i));
}

template<class Got, class Want, class... Inputs>
void check(const char *name, const Got &got, const Want &want, const Inputs &...inputs) {
    static_assert(sizeof(Got) == sizeof(Want));
    ++checks;
    if (std::memcmp(&got, &want, sizeof got) == 0)
        return;
    ++failures;
    std::printf("%s inputs", name);
    ((std::printf(" "), hex(inputs)), ...);
    std::printf(" got ");
    hex(got);
    std::printf(" want ");
    hex(want);
    std::printf("\n");
}

#define CHECK(expr, want, ...) check(#expr, (expr), (want), __VA_ARGS__)

template<class T, std::size_t N>
std::array<T, N> runtime(std::array<T, N> input) {
    for (auto &lane : input) {
        volatile T value = lane;
        lane = value;
    }
    return input;
}

constexpr U32 sign = 0x80000000, inf = 0x7f800000, all = 0xffffffff;
constexpr U32 q1 = 0x7fc12345, q2 = 0xffc23456;
constexpr U32 s1 = 0x7f812345, s2 = 0xff823456, quiet = 0x00400000;
constexpr U64 dsign = 0x8000000000000000ULL, dinf = 0x7ff0000000000000ULL;
constexpr U64 dq = 0x7ff82468a0000000ULL, ds = 0xfff0468ac0000000ULL;

template<class T>
bool nan(T x, T sign_bit, T infinity) {
    return (x & ~sign_bit) > infinity;
}

// IEEE interchange encodings are monotonic by magnitude. Special-case signed
// zeros before ordering and let callers handle unordered lanes.
template<class T>
int order(T a, T b, T sign_bit) {
    if (a == b || ((a | b) & ~sign_bit) == 0)
        return 0;
    if ((a ^ b) & sign_bit)
        return (a & sign_bit) ? -1 : 1;
    return ((a < b) != ((a & sign_bit) != 0)) ? -1 : 1;
}

void arithmetic() {
    const W x = runtime(W{0x3fc00000, 0xc0800000, 0x00800000, 0x7f7fffff});
    const W y = runtime(W{0x40000000, 0x3f000000, 0x3f000000, 0x40000000});
    const auto a = bits<__m128>(x), b = bits<__m128>(y);
    CHECK(_mm_add_ps(a,b), (W{0x40600000,0xc0600000,0x3f000000,0x7f7fffff}), x,y);
    CHECK(_mm_sub_ps(a,b), (W{0xbf000000,0xc0900000,0xbf000000,0x7f7fffff}), x,y);
    CHECK(_mm_mul_ps(a,b), (W{0x40400000,0xc0000000,0x00400000,inf}), x,y);
    CHECK(_mm_div_ps(a,b), (W{0x3f400000,0xc1000000,0x01000000,0x7effffff}), x,y);
    CHECK(_mm_add_ss(a,b), (W{0x40600000,x[1],x[2],x[3]}), x,y);
    CHECK(_mm_sub_ss(a,b), (W{0xbf000000,x[1],x[2],x[3]}), x,y);
    CHECK(_mm_mul_ss(a,b), (W{0x40400000,x[1],x[2],x[3]}), x,y);

    const W p = runtime(W{q1,0x3f800000,s1,0x40000000});
    const W r = runtime(W{0x40000000,q2,0x3f800000,s2});
    const W n{q1,q2,s1|quiet,s2|quiet};
    const auto c = bits<__m128>(p), d = bits<__m128>(r);
    CHECK(_mm_add_ps(c,d), n,p,r);
    CHECK(_mm_sub_ps(c,d), n,p,r);
    CHECK(_mm_mul_ps(c,d), n,p,r);
    CHECK(_mm_div_ps(c,d), n,p,r);
    for (unsigned i = 0; i < 4; ++i) {
        const W left{p[i],s2,sign,1}, right{r[i],s1,inf,all};
        const W want{n[i],s2,sign,1};
        const auto e = bits<__m128>(left), f = bits<__m128>(right);
        CHECK(_mm_add_ss(e,f), want,left,right);
        CHECK(_mm_sub_ss(e,f), want,left,right);
        CHECK(_mm_mul_ss(e,f), want,left,right);
    }

    const W z = runtime(W{sign,0,1,inf});
    const W t = runtime(W{sign,sign,0x3f800000,0x40000000});
    const auto e = bits<__m128>(z), f = bits<__m128>(t);
    CHECK(_mm_add_ps(e,f), (W{sign,0,0x3f800000,inf}), z,t);
    CHECK(_mm_sub_ps(e,f), (W{0,0,0xbf800000,inf}), z,t);
    CHECK(_mm_mul_ps(e,f), (W{0,sign,1,inf}), z,t);
    const W denominators{0x3f800000,0xbf800000,0x40000000,0xc0000000};
    CHECK(_mm_div_ps(e,bits<__m128>(denominators)), (W{sign,sign,0,sign|inf}), z,denominators);
    CHECK(_mm_add_ss(e,f), z,z,t);
    CHECK(_mm_sub_ss(e,f), (W{0,0,1,inf}), z,t);
    CHECK(_mm_mul_ss(e,f), (W{0,0,1,inf}), z,t);
    const W subnormal = runtime(W{1,sign,inf,s1});
    const W scalar = runtime(W{0x3f800000,inf,0,q2});
    const auto small = bits<__m128>(subnormal), one = bits<__m128>(scalar);
    CHECK(_mm_add_ss(small,one), (W{0x3f800000,sign,inf,s1}), subnormal,scalar);
    CHECK(_mm_sub_ss(small,one), (W{0xbf800000,sign,inf,s1}), subnormal,scalar);
    CHECK(_mm_mul_ss(small,one), subnormal,subnormal,scalar);

    const D dx = runtime(D{0x0010000000000000ULL,0x7fefffffffffffffULL});
    const D dy = runtime(D{0x3fe0000000000000ULL,0x4000000000000000ULL});
    CHECK(_mm_sub_pd(bits<__m128d>(dx),bits<__m128d>(dy)), (D{0xbfe0000000000000ULL,dx[1]}), dx,dy);
    CHECK(_mm_mul_pd(bits<__m128d>(dx),bits<__m128d>(dy)), (D{0x0008000000000000ULL,dinf}), dx,dy);
    for (const D &special : {D{dq,ds}, D{ds,dq}}) {
        const D want{special[0]|(1ULL<<51),special[1]|(1ULL<<51)};
        const auto g = bits<__m128d>(runtime(special)), h = bits<__m128d>(dy);
        CHECK(_mm_sub_pd(g,h), want,special,dy);
        CHECK(_mm_sub_pd(h,g), want,dy,special);
        CHECK(_mm_mul_pd(g,h), want,special,dy);
        CHECK(_mm_mul_pd(h,g), want,dy,special);
    }
    const D dz{dsign,0}, dt{0,dinf};
    CHECK(_mm_sub_pd(bits<__m128d>(dz),bits<__m128d>(dt)), (D{dsign,dsign|dinf}), dz,dt);
    const D df{0x3ff0000000000000ULL,dsign|dinf};
    const D dg{dsign,dinf};
    CHECK(_mm_mul_pd(bits<__m128d>(dg),bits<__m128d>(df)), (D{dsign,dsign|dinf}), dg,df);
    const D du = runtime(D{1,dsign|2}), dv = runtime(D{2,0x3ff0000000000000ULL});
    CHECK(_mm_sub_pd(bits<__m128d>(du),bits<__m128d>(dv)), (D{dsign|1,0xbff0000000000000ULL}), du,dv);
    const D factor = runtime(D{0x4000000000000000ULL,0xbff0000000000000ULL});
    CHECK(_mm_mul_pd(bits<__m128d>(du),bits<__m128d>(factor)), (D{2,2}), du,factor);
}

void comparisons(const W &x, const W &y) {
    const auto a = bits<__m128>(runtime(x)), b = bits<__m128>(runtime(y));
    W lt{}, le{}, gt{}, ge{}, eq{}, ne{}, un{}, ord{}, nlt{}, nle{}, min{}, max{};
    for (unsigned i = 0; i < 4; ++i) {
        const bool unordered = nan(x[i],sign,inf) || nan(y[i],sign,inf);
        const int cmp = order(x[i],y[i],sign);
        lt[i] = !unordered && cmp < 0 ? all : 0;
        le[i] = !unordered && cmp <= 0 ? all : 0;
        gt[i] = !unordered && cmp > 0 ? all : 0;
        ge[i] = !unordered && cmp >= 0 ? all : 0;
        eq[i] = !unordered && cmp == 0 ? all : 0;
        ne[i] = ~eq[i];
        un[i] = unordered ? all : 0;
        ord[i] = ~un[i];
        nlt[i] = ~lt[i];
        nle[i] = ~le[i];
        min[i] = lt[i] ? x[i] : y[i];
        max[i] = gt[i] ? x[i] : y[i];
    }
    CHECK(_mm_min_ps(a,b), min,x,y);
    CHECK(_mm_max_ps(a,b), max,x,y);
    CHECK(_mm_cmpeq_ps(a,b), eq,x,y);
    CHECK(_mm_cmplt_ps(a,b), lt,x,y);
    CHECK(_mm_cmpgt_ps(a,b), gt,x,y);
    CHECK(_mm_cmpge_ps(a,b), ge,x,y);
    CHECK(_mm_cmpneq_ps(a,b), ne,x,y);
    CHECK(_mm_cmpnle_ps(a,b), nle,x,y);
    CHECK(_mm_cmpunord_ps(a,b), un,x,y);
    CHECK(_mm_cmp_ps(a,b,_CMP_LT_OQ), lt,x,y);
    CHECK(_mm_cmp_ps(a,b,_CMP_LE_OQ), le,x,y);
    CHECK(_mm_cmp_ps(a,b,_CMP_GT_OQ), gt,x,y);
    CHECK(_mm_cmp_ps(a,b,_CMP_GE_OQ), ge,x,y);
    CHECK(_mm_cmp_ps(a,b,_CMP_EQ_OQ), eq,x,y);
    CHECK(_mm_cmp_ps(a,b,_CMP_NEQ_UQ), ne,x,y);
    CHECK(_mm_cmp_ps(a,b,_CMP_UNORD_Q), un,x,y);
    CHECK(_mm_cmp_ps(a,b,_CMP_ORD_Q), ord,x,y);
    CHECK(_mm_cmp_ps(a,b,_CMP_NLT_UQ), nlt,x,y);
    CHECK(_mm_cmp_ps(a,b,_CMP_NLE_UQ), nle,x,y);
}

void double_comparisons(const D &x, const D &y) {
    D le{}, ge{}, and_bits{};
    for (unsigned i = 0; i < 2; ++i) {
        const bool ordered = !nan(x[i],dsign,dinf) && !nan(y[i],dsign,dinf);
        const int cmp = order(x[i],y[i],dsign);
        le[i] = ordered && cmp <= 0 ? ~U64{0} : 0;
        ge[i] = ordered && cmp >= 0 ? ~U64{0} : 0;
        and_bits[i] = x[i] & y[i];
    }
    const auto a = bits<__m128d>(runtime(x)), b = bits<__m128d>(runtime(y));
    CHECK(_mm_cmple_pd(a,b), le,x,y);
    CHECK(_mm_cmpge_pd(a,b), ge,x,y);
    CHECK(_mm_and_pd(a,b), and_bits,x,y);
}

template<unsigned Imm>
void immediate(const W &x, const W &y) {
    const auto a = bits<__m128>(x), b = bits<__m128>(y);
    const auto i = bits<__m128i>(x);
    W ps{}, epi{}, insert = x, blend{};
    H lo = bits<H>(x);
    const H src = lo;
    for (unsigned lane = 0; lane < 4; ++lane) {
        const unsigned select = (Imm >> (2 * lane)) & 3;
        ps[lane] = (lane < 2 ? x : y)[select];
        epi[lane] = x[select];
        lo[lane] = src[select];
        blend[lane] = (Imm & (1u << lane)) ? y[lane] : x[lane];
    }
    insert[(Imm >> 4) & 3] = y[Imm >> 6];
    for (unsigned lane = 0; lane < 4; ++lane)
        if (Imm & (1u << lane))
            insert[lane] = 0;
    CHECK(_mm_shuffle_ps(a,b,Imm), ps,x,y,Imm);
    CHECK(_mm_shuffle_epi32(i,Imm), epi,x,Imm);
    CHECK(_mm_shufflelo_epi16(i,Imm), lo,x,Imm);
    CHECK(_mm_insert_ps(a,b,Imm), insert,x,y,Imm);
    CHECK(_mm_blend_ps(a,b,(Imm & 15)), blend,x,y,Imm);
}

template<unsigned Lane>
void extract(const W &x) {
    const auto a = bits<__m128>(x);
    const auto i = bits<__m128i>(x);
    const H h = bits<H>(x);
    CHECK(_mm_extract_ps(a,Lane), x[Lane],x,Lane);
    CHECK(_mm_extract_epi32(i,Lane), x[Lane],x,Lane);
    CHECK(_mm_extract_epi16(i,Lane), static_cast<int>(h[Lane]),x,Lane);
    CHECK(_mm_extract_epi16(i,Lane+4), static_cast<int>(h[Lane+4]),x,Lane+4);
}

void lanes() {
    const W x = runtime(W{0x80010002,0x7f810003,0xffff0004,0x00800005});
    const W y = runtime(W{0x00000000,0xff800000,0x7fc54321,0x00000001});
    const auto a = bits<__m128>(x), b = bits<__m128>(y);
    const auto i = bits<__m128i>(x), j = bits<__m128i>(y);
    immediate<0x00>(x,y);
    immediate<0x55>(x,y);
    immediate<0xaa>(x,y);
    immediate<0xff>(x,y);
    immediate<0x1b>(x,y);
    immediate<0xe4>(x,y);
    immediate<0x70>(x,y);
    immediate<0x90>(x,y);
    extract<0>(x);
    extract<1>(x);
    extract<2>(x);
    extract<3>(x);
    CHECK(_mm_movehl_ps(a,b), (W{y[2],y[3],x[2],x[3]}), x,y);
    CHECK(_mm_movelh_ps(a,b), (W{x[0],x[1],y[0],y[1]}), x,y);
    CHECK(_mm_movehdup_ps(a), (W{x[1],x[1],x[3],x[3]}), x);
    CHECK(_mm_unpacklo_ps(a,b), (W{x[0],y[0],x[1],y[1]}), x,y);
    CHECK(_mm_unpackhi_ps(a,b), (W{x[2],y[2],x[3],y[3]}), x,y);
    CHECK(_mm_unpacklo_epi32(i,j), (W{x[0],y[0],x[1],y[1]}), x,y);
    CHECK(_mm_unpacklo_epi64(i,j), (W{x[0],x[1],y[0],y[1]}), x,y);
    CHECK(_MM_SHUFFLE(3,1,2,0), 0xd8, 3,1,2,0);
    CHECK(_MM_SHUFFLE(0,3,1,2), 0x36, 0,3,1,2);

    const W z{1,2,3,4}, t{5,6,7,8};
    auto r0 = a, r1 = b, r2 = bits<__m128>(z), r3 = bits<__m128>(t);
    _MM_TRANSPOSE4_PS(r0,r1,r2,r3);
    const std::array<W,4> got{bits<W>(r0),bits<W>(r1),bits<W>(r2),bits<W>(r3)};
    std::array<W,4> want{};
    for (unsigned lane = 0; lane < 4; ++lane)
        want[lane] = W{x[lane],y[lane],z[lane],t[lane]};
    check("_MM_TRANSPOSE4_PS", got,want,x,y,z,t);

    for (unsigned lane = 0; lane < 16; ++lane) {
        B bytes{};
        for (unsigned k = 0; k < 16; ++k)
            bytes[k] = static_cast<std::uint8_t>(k + 1);
        bytes[lane] |= 0x80;
        CHECK(_mm_movemask_epi8(bits<__m128i>(bytes)), 1u << lane,bytes);
        if (lane < 4) {
            W signs{0,inf,s1,1};
            signs[lane] |= sign;
            CHECK(_mm_movemask_ps(bits<__m128>(signs)), 1u << lane,signs);
        }
        if (lane < 2) {
            D signs{dinf,dq};
            signs[lane] |= dsign;
            CHECK(_mm_movemask_pd(bits<__m128d>(signs)), 1u << lane,signs);
        }
    }

    for (const W &mask : {W{sign,0x7fffffff,0x80000001,1}, W{q1,s2,0,all}}) {
        W selected{};
        for (unsigned lane = 0; lane < 4; ++lane)
            selected[lane] = (mask[lane] & sign) ? y[lane] : x[lane];
        CHECK(_mm_blendv_ps(a,b,bits<__m128>(mask)), selected,x,y,mask);
    }
}

void constructors_and_memory() {
    using F = std::array<float,4>;
    const W x = runtime(W{sign,s1,inf,1});
    const F f = bits<F>(x);
    for (unsigned lane = 0; lane < 4; ++lane) {
        const float value = f[lane];
        CHECK(_mm_set1_ps(value), (W{x[lane],x[lane],x[lane],x[lane]}), x[lane]);
        CHECK(_mm_set_ss(value), (W{x[lane],0,0,0}), x[lane]);
        CHECK(_mm_set1_epi32(bits<int>(x[lane])), (W{x[lane],x[lane],x[lane],x[lane]}), x[lane]);
        const auto half = static_cast<std::uint16_t>(x[lane] >> 16);
        H h{};
        h.fill(half);
        CHECK(_mm_set1_epi16(bits<short>(half)), h,half);
    }
    CHECK(_mm_set_ps(f[3],f[2],f[1],f[0]), x,x[3],x[2],x[1],x[0]);
    CHECK(_mm_setr_ps(f[0],f[1],f[2],f[3]), x,x);
    CHECK(_mm_set_epi32(bits<int>(x[3]),bits<int>(x[2]),bits<int>(x[1]),bits<int>(x[0])), x,x[3],x[2],x[1],x[0]);
    const W extremes{all,sign,0x7fffffff,0};
    CHECK(_mm_set_epi32(0,0x7fffffff,bits<int>(sign),bits<int>(all)), extremes,0,0x7fffffff,sign,all);
    CHECK(_mm_set1_epi32(bits<int>(all)), (W{all,all,all,all}), all);
    H full{};
    full.fill(0xffff);
    CHECK(_mm_set1_epi16(-1), full,std::uint16_t{0xffff});
    check("_mm_setzero_ps", _mm_setzero_ps(), W{});
    check("_mm_setzero_si128", _mm_setzero_si128(), W{});
    for (U64 value : {dsign,dinf,ds,U64{1},U64{0x7fefffffffffffffULL}}) {
        CHECK(_mm_set1_pd(bits<double>(value)), (D{value,value}), value);
        const double d = bits<double>(value);
        CHECK(_mm_load_sd(&d), (D{value,0}), value);
    }

    constexpr U32 guard = 0x12345678;
    alignas(16) F aligned = f;
    alignas(16) std::array<float,6> unaligned{bits<float>(guard),f[0],f[1],f[2],f[3],bits<float>(guard)};
    CHECK(_mm_load_ps(aligned.data()), x,x);
    CHECK(_mm_loadu_ps(unaligned.data()+1), x,x);
    for (unsigned lane = 0; lane < 4; ++lane)
        CHECK(_mm_load_ss(unaligned.data()+1+lane), (W{x[lane],0,0,0}), x[lane]);
    const auto a = bits<__m128>(x);
    aligned.fill(0);
    _mm_store_ps(aligned.data(),a);
    check("_mm_store_ps", aligned,x,x);
    const std::array<U32,6> guarded{guard,x[0],x[1],x[2],x[3],guard};
    unaligned.fill(bits<float>(guard));
    _mm_storeu_ps(unaligned.data()+1,a);
    check("_mm_storeu_ps", unaligned,guarded,x,guard);

    alignas(16) __m128i ia = bits<__m128i>(x);
    alignas(16) std::array<U32,6> iu = guarded;
    const auto *ip = reinterpret_cast<const __m128i *>(iu.data()+1);
    CHECK(_mm_load_si128(&ia), x,x);
    CHECK(_mm_loadu_si128(ip), x,x);
    CHECK(_mm_loadl_epi64(&ia), (W{x[0],x[1],0,0}), x);
    CHECK(_mm_loadl_epi64(ip), (W{x[0],x[1],0,0}), x);
    const auto iv = ia;
    ia = bits<__m128i>(W{});
    _mm_store_si128(&ia,iv);
    check("_mm_store_si128", ia,x,x);
    iu.fill(guard);
    _mm_storeu_si128(reinterpret_cast<__m128i *>(iu.data()+1),iv);
    check("_mm_storeu_si128", iu,guarded,x,guard);
}

void conversions() {
    const W x = runtime(W{sign,s1,inf,1});
    for (unsigned lane = 0; lane < 4; ++lane) {
        const W w{x[lane],x[(lane+1)%4],x[(lane+2)%4],x[(lane+3)%4]};
        const auto a = bits<__m128>(w);
        const auto i = bits<__m128i>(w);
        CHECK(_mm_castps_si128(a), w,w);
        CHECK(_mm_castsi128_ps(i), w,w);
        CHECK(_mm_castpd_ps(bits<__m128d>(w)), w,w);
        CHECK(_mm_cvtss_f32(a), w[0],w);
        CHECK(_mm_cvtsi32_si128(bits<int>(w[0])), (W{w[0],0,0,0}), w[0]);
        CHECK(_mm_cvtsi128_si32(i), w[0],w);
    }
    const W ints = runtime(W{0x01000001,0x01000003,0x80000000,0xffffffff});
    CHECK(_mm_cvtepi32_ps(bits<__m128i>(ints)), (W{0x4b800000,0x4b800002,0xcf000000,0xbf800000}), ints);
    const W ints2 = runtime(W{0x7fffffff,0xfeffffff,0xfefffffd,0});
    CHECK(_mm_cvtepi32_ps(bits<__m128i>(ints2)), (W{0x4f000000,0xcb800000,0xcb800002,0}), ints2);

    const W f0 = runtime(W{1,sign,0x7f7fffff,0x00800000});
    const W f1 = runtime(W{q1,s2,0,inf});
    const W f2 = runtime(W{0x7f7fffff,0x00800000,q2,s1});
    const W f3 = runtime(W{inf,sign|inf,1,sign});
    CHECK(_mm_cvtps_pd(bits<__m128>(f0)), (D{0x36a0000000000000ULL,dsign}), f0);
    CHECK(_mm_cvtps_pd(bits<__m128>(f1)), (D{0x7ff82468a0000000ULL,0xfff8468ac0000000ULL}), f1);
    CHECK(_mm_cvtps_pd(bits<__m128>(f2)), (D{0x47efffffe0000000ULL,0x3810000000000000ULL}), f2);
    CHECK(_mm_cvtps_pd(bits<__m128>(f3)), (D{dinf,dsign|dinf}), f3);

    // Halfway from 1 to the next float rounds down. Halfway from that
    // next float to its successor rounds up.
    const D ties = runtime(D{0x3ff0000010000000ULL,0x3ff0000030000000ULL});
    const D ties2 = runtime(D{0xbff0000010000000ULL,0x3ff0000010000001ULL});
    const D tiny = runtime(D{0x3690000000000000ULL,0x3690000000000001ULL});
    const D big = runtime(D{0x47efffffe0000000ULL,0x7fefffffffffffffULL});
    const D specials = runtime(D{dq,ds});
    const D zeros = runtime(D{dsign,1});
    const D infinities = runtime(D{dinf,dsign|dinf});
    CHECK(_mm_cvtpd_ps(bits<__m128d>(ties)), (W{0x3f800000,0x3f800002,0,0}), ties);
    CHECK(_mm_cvtpd_ps(bits<__m128d>(ties2)), (W{0xbf800000,0x3f800001,0,0}), ties2);
    CHECK(_mm_cvtpd_ps(bits<__m128d>(tiny)), (W{0,1,0,0}), tiny);
    CHECK(_mm_cvtpd_ps(bits<__m128d>(big)), (W{0x7f7fffff,inf,0,0}), big);
    CHECK(_mm_cvtpd_ps(bits<__m128d>(specials)), (W{q1,s2|quiet,0,0}), specials);
    CHECK(_mm_cvtpd_ps(bits<__m128d>(zeros)), (W{sign,0,0,0}), zeros);
    CHECK(_mm_cvtpd_ps(bits<__m128d>(infinities)), (W{inf,sign|inf,0,0}), infinities);

    const B bytes{0,0x80,0xfe,0xff,4,5,6,7,8,9,10,11,12,13,14,15};
    const H halves{0,0x8000,0xfffe,0xffff,4,5,6,7};
    CHECK(_mm_cvtepu8_epi32(bits<__m128i>(bytes)), (W{0,0x80,0xfe,0xff}), bytes);
    CHECK(_mm_cvtepu16_epi32(bits<__m128i>(halves)), (W{0,0x8000,0xfffe,0xffff}), halves);
}

template<unsigned Count>
void shift(const W &x) {
    W want{};
    if constexpr (Count < 32)
        for (unsigned lane = 0; lane < 4; ++lane)
            want[lane] = x[lane] << Count;
    CHECK(_mm_slli_epi32(bits<__m128i>(x),Count), want,x,Count);
}

void integers_and_logic(const W &x, const W &y) {
    const auto a = bits<__m128>(x), b = bits<__m128>(y);
    const auto i = bits<__m128i>(x), j = bits<__m128i>(y);
    const H hx = bits<H>(x), hy = bits<H>(y);
    W ba{}, bo{}, bx{}, bn{}, add{}, sub{}, eq{}, gt{}, lt{}, mn{}, mx{};
    H heq{}, hmin{}, hmax{};
    for (unsigned lane = 0; lane < 4; ++lane) {
        const U32 p = x[lane], q = y[lane];
        ba[lane] = p & q;
        bo[lane] = p | q;
        bx[lane] = p ^ q;
        bn[lane] = ~p & q;
        add[lane] = p + q;
        sub[lane] = p - q;
        eq[lane] = p == q ? all : 0;
        gt[lane] = (p ^ sign) > (q ^ sign) ? all : 0;
        lt[lane] = (p ^ sign) < (q ^ sign) ? all : 0;
        mn[lane] = p < q ? p : q;
        mx[lane] = p > q ? p : q;
    }
    for (unsigned lane = 0; lane < 8; ++lane) {
        heq[lane] = hx[lane] == hy[lane] ? 0xffff : 0;
        hmin[lane] = hx[lane] < hy[lane] ? hx[lane] : hy[lane];
        hmax[lane] = hx[lane] > hy[lane] ? hx[lane] : hy[lane];
    }
    CHECK(_mm_and_ps(a,b), ba,x,y);
    CHECK(_mm_or_ps(a,b), bo,x,y);
    CHECK(_mm_xor_ps(a,b), bx,x,y);
    CHECK(_mm_andnot_ps(a,b), bn,x,y);
    CHECK(_mm_and_si128(i,j), ba,x,y);
    CHECK(_mm_or_si128(i,j), bo,x,y);
    CHECK(_mm_xor_si128(i,j), bx,x,y);
    CHECK(_mm_andnot_si128(i,j), bn,x,y);
    CHECK(_mm_add_epi32(i,j), add,x,y);
    CHECK(_mm_sub_epi32(i,j), sub,x,y);
    CHECK(_mm_cmpeq_epi32(i,j), eq,x,y);
    CHECK(_mm_cmpgt_epi32(i,j), gt,x,y);
    CHECK(_mm_cmplt_epi32(i,j), lt,x,y);
    CHECK(_mm_cmpeq_epi16(i,j), heq,x,y);
    CHECK(_mm_min_epu32(i,j), mn,x,y);
    CHECK(_mm_max_epu32(i,j), mx,x,y);
    CHECK(_mm_min_epu16(i,j), hmin,x,y);
    CHECK(_mm_max_epu16(i,j), hmax,x,y);
    CHECK(_mm_testz_si128(i,j), (ba[0]|ba[1]|ba[2]|ba[3]) == 0 ? 1 : 0, x,y);
}

void integer_edges() {
    const W x = runtime(W{sign,all,0x7fffffff,0x00010001});
    const W y = runtime(W{all,1,0x7fffffff,0x00020000});
    integers_and_logic(x,y);
    integers_and_logic(y,x);
    integers_and_logic(W{q1,s2,sign,inf},W{1,0x00800000,0x7fffffff,0x7f7fffff});
    integers_and_logic(W{0x11,0x22,0x44,0x88},W{0x22,0x44,0x88,0x11});
    for (unsigned lane = 0; lane < 4; ++lane) {
        W one{};
        one[lane] = 1u << (lane * 9);
        CHECK(_mm_testz_si128(bits<__m128i>(one),bits<__m128i>(one)), 0,one,one);
    }
    shift<0>(x);
    shift<1>(x);
    shift<17>(x);
    shift<31>(x);
    shift<32>(x);
    shift<255>(x);

    for (unsigned lane = 0; lane < 8; ++lane) {
        H h{0xffff,0x8000,0xfffe,0x8001,0x8002,0x8003,0x9000,0xa001};
        h[lane] = static_cast<std::uint16_t>(lane);
        const H want{h[lane],static_cast<std::uint16_t>(lane)};
        CHECK(_mm_minpos_epu16(bits<__m128i>(h)), want,h);
    }
    const H ties{0xffff,0x8000,0xfffe,7,0x8001,7,0xff00,0x9000};
    CHECK(_mm_minpos_epu16(bits<__m128i>(ties)), (H{7,3}), ties);
    const H unsigned_min{0xffff,0x8001,0xfffe,0x8002,0xf000,0x8000,0xff00,0x9000};
    CHECK(_mm_minpos_epu16(bits<__m128i>(unsigned_min)), (H{0x8000,5}), unsigned_min);
}

void csr() {
    // Repeat the same arithmetic with freshly read operands on each side.
    const W x{1,0x3f800000,sign,0x7f7fffff}, y{1,0x33800000,sign,1};
    const auto before = _mm_add_ps(bits<__m128>(runtime(x)),bits<__m128>(runtime(y)));
    const unsigned saved = _mm_getcsr();
    _mm_setcsr(saved);
    check("_mm_setcsr(_mm_getcsr())", _mm_getcsr(),saved,saved);
    const auto after = _mm_add_ps(bits<__m128>(runtime(x)),bits<__m128>(runtime(y)));
    check("_mm_add_ps after _mm_setcsr", after,before,x,y,saved);
}

int main() {
    csr();
    arithmetic();
    comparisons(W{sign,0,q1,s1},W{0,sign,0x7f7fffff,0xff800000});
    comparisons(W{0x00800000,1,inf,sign|inf},W{q2,s2,0x7f7fffff,0x80000001});
    comparisons(W{1,sign|inf,0x7f7fffff,0xbf800000},W{2,sign|inf,inf,0xc0000000});
    comparisons(W{q1,s1,q2,s2},W{s2,q2,s1,q1});
    double_comparisons(D{dsign,0},D{0,dsign});
    double_comparisons(D{dq,ds},D{dinf,1});
    double_comparisons(D{dinf,1},D{ds,dq});
    double_comparisons(D{dinf,dsign|dinf},D{0x7fefffffffffffffULL,0x8000000000000001ULL});
    double_comparisons(D{dsign|dinf,1},D{dsign|dinf,2});
    lanes();
    constructors_and_memory();
    conversions();
    integer_edges();
    std::printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
