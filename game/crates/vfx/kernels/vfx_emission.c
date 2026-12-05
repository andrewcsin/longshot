#define EMISSION_FLOAT_HELPERS
static _Thread_local int tiny_roundup;
#define EMISSION_ON_FZ_ROUNDUP() (tiny_roundup = 1)
#include "vfx_emission.h"
#include <limits.h>
#include <immintrin.h>

#define SIGN 0x80000000u
#define MAG 0x7fffffffu
#define ONE 0x3f800000u

static uint32_t word(const void *base, unsigned offset)
{
    uint32_t x;
    memcpy(&x, (const unsigned char *)base + offset, sizeof x);
    return x;
}

static uint64_t pointer_value(const void *base)
{
    uint64_t x;
    memcpy(&x, base, sizeof x);
    return x;
}

/* Difference tests also handle a span straddling UINT64_MAX. */
static int overlap(uint64_t a, unsigned na, uint64_t b, unsigned nb)
{
    return a - b < nb || b - a < na;
}

/* Check the only rounded magnitude that can conceal a required FZ decline.
   A binary64 product of two binary32 significands is exact. */
static uint32_t product(uint32_t a, uint32_t b, int fz)
{
    a = pa_in(a, fz);
    b = pa_in(b, fz);
    uint32_t r = pa_u32(pa_f32(a) * pa_f32(b));
    if (pa_isnan(r)) {
        if (pa_isnan(a) || pa_isnan(b)) return pa_nan2(a, b);
        return PA_DEFAULT_NAN;
    }
    if (fz && (r & MAG) == 0x00800000u) {
        double exact = (double)pa_f32(a & MAG) * (double)pa_f32(b & MAG);
        if (exact < 0x1p-126) tiny_roundup = 1;
    }
    return pa_in(r, fz);
}

/* Hardware FMA supplies the numeric rounding. The software helper resolves
   NaN precedence and tests the unrounded value at the FZ boundary. */
static inline uint32_t fused(uint32_t a, uint32_t b, uint32_t c, int fz)
{
#ifdef __FMA__
    __m128 add = _mm_set_ss(pa_f32(pa_in(a, fz)));
    __m128 x = _mm_set_ss(pa_f32(pa_in(b, fz)));
    __m128 y = _mm_set_ss(pa_f32(pa_in(c, fz)));
    uint32_t r = pa_u32(_mm_cvtss_f32(_mm_fmadd_ss(x, y, add)));
    if (!pa_isnan(r) && !(fz && (r & MAG) == 0x00800000u))
        return pa_in(r, fz);
#endif
    return pa_fma(a, b, c, fz);
}

static uint32_t quotient(uint32_t a, uint32_t b, int fz)
{
    a = pa_in(a, fz);
    b = pa_in(b, fz);
    if (pa_isnan(a) || pa_isnan(b)) return pa_nan2(a, b);
    if ((pa_iszero(a) && pa_iszero(b)) || (pa_isinf(a) && pa_isinf(b)))
        return PA_DEFAULT_NAN;
    double q = (double)pa_f32(a) / (double)pa_f32(b);
    if (q == 0.0) return (a ^ b) & SIGN;
    return pa_round(q, fz);
}

/* floor, preserving signed zero and payloads */
static uint32_t floor_word(uint32_t a, int fz)
{
    a = pa_in(a, fz);
    if (pa_isnan(a)) return a | 0x00400000u;
    uint32_t m = a & MAG;
    if (!m || m >= 0x4b000000u) return a;
    if (m < ONE) return a & SIGN ? (ONE | SIGN) : 0;
    unsigned unit = 1u << (150 - (m >> 23));
    unsigned frac = a & (unit - 1);
    return a - frac + ((a & SIGN) && frac ? unit : 0);
}

static int32_t integer_part(uint32_t a)
{
    if ((a & MAG) >= 0x4f000000u) {
        if (pa_isnan(a)) return 0;
        return a & SIGN ? INT32_MIN : INT32_MAX;
    }
    return (int32_t)pa_f32(a);
}

static uint32_t nearest_away(uint32_t a)
{
    uint32_t m = a & MAG;
    if (m >= 0x4b000000u) return pa_isnan(a) ? a | 0x00400000u : a;
    if (m < ONE) return (a & SIGN) | (m >= 0x3f000000u ? ONE : 0);
    unsigned unit = 1u << (150 - (m >> 23));
    return (a + unit / 2) & ~(unit - 1);
}

/* Within a binade the spacing is constant. After the first rounded step,
   even a halfway product advances by a fixed number of ulps (ties to even).
   Stop the jump strictly below the next binade. */
static uint32_t accumulate(uint32_t weight, uint32_t unit, int n, int fz)
{
    uint32_t a = 0;
    while (n > 0) {
        uint32_t b = fused(a, weight, unit, fz);
        --n;
        if (a == b) break;
        if (n > 8 && ((a ^ b) >> 23) == 0 && !pa_isnan(b) && !pa_isinf(b)) {
            uint32_t c = fused(b, weight, unit, fz);
            --n;
            if (c == b) return c;
            if (((b ^ c) >> 23) == 0 && c > b) {
                uint32_t stride = c - b;
                unsigned room = (0x007fffffu - (c & 0x007fffffu)) / stride;
                unsigned jump = (unsigned)n < room ? (unsigned)n : room;
                n -= (int)jump;
                c += jump * stride;
            }
            b = c;
        }
        a = b;
    }
    return a;
}

static int count_pass(const EmissionCall *call, EmissionResult *out)
{
    uint64_t m = call->module;
    const unsigned char *data = call->read(m + 0x58, 17);
    if (!data) return EMISSION_RANGE;
    int first = !(data[16] & 1);
    if (!call->writable(m + 0x60, 4) || (first && !call->writable(m + 0x68, 1)))
        return EMISSION_STORE;

    int fz = call->fz;
    uint32_t interval = word(data, 4);
    tiny_roundup = 0;
    int n = integer_part(quotient(word(data, 12), interval, fz));
    if (n > (int)EMISSION_MAX_PERIODS) return EMISSION_LIMIT;
    uint32_t unit = product(call->rate, call->rate_multiplier, fz);
    uint32_t inc = 0, carry = call->carry;
    if (n > 0) {
        uint32_t variation = quotient(word(data, 0), 0xc2c80000u, fz);
        uint32_t weight = pa_add(product(call->sample, variation, fz), ONE, fz);
        inc = accumulate(weight, unit, n, fz);
    }
    if (first) {
        if (pa_gt(call->step, interval, fz)) {
            uint32_t until = pa_add(call->step, call->clock, fz);
            if ((call->end_mode & 1) && pa_gt(until, call->end, fz))
                until = call->end;
            uint32_t ratio = quotient(pa_sub(until, call->start, fz), interval, fz);
            carry = pa_add(carry, pa_sub(ratio, floor_word(ratio, fz), fz), fz);
            uint32_t partial = product(unit, ratio, fz);
            inc = !(call->end_mode & 1) || pa_gt(partial, unit, fz) ? partial : unit;
        } else if (!pa_gt(inc, ONE, fz)) {
            inc = pa_issnan(inc) ? inc | 0x00400000u : ONE;
        }
    }
    if (tiny_roundup) return EMISSION_FZ_ROUNDUP;
    uint32_t credit = pa_add(inc, word(data, 8), fz);
    out->credit = credit;
    out->emitted = (uint32_t)integer_part(floor_word(credit, fz));
    out->increment = inc;
    out->carry = carry;
    out->mark_started = first;
    return EMISSION_DONE;
}

typedef struct PacketInputs {
    const unsigned char *frame, *context;
    const void *field[6]; /* dereferenced arrays for the two coefficient cells */
} PacketInputs;

static int packet_inputs(const EmissionCall *call, PacketInputs *p)
{
    p->frame = call->read(call->frame, 112);
    p->context = call->read(call->context, 44);
    const uint64_t *address = call->numeric_addresses;
    const void *s = call->read(address[EMISSION_SINE_CELL], 8);
    const void *c = call->read(address[EMISSION_COSINE_CELL], 8);
    if (!p->frame || !p->context || !s || !c) return EMISSION_RANGE;
    uint64_t dest = call->frame + 112;
    if (!call->writable(dest, 44) || !call->writable(dest + 48, 128))
        return EMISSION_STORE;
    if (overlap(dest, 176, call->context, 44) || overlap(dest, 176, address[0], 8)
        || overlap(dest, 176, address[1], 8)) return EMISSION_ALIAS;
    uint64_t source[6] = {pointer_value(s), pointer_value(c), address[2],
                          address[3], address[4], address[5]};
    static const unsigned char size[6] = {20, 20, 8, 8, 16, 16};
    for (unsigned i = 0; i < 6; ++i) {
        if (overlap(dest, 176, source[i], size[i])) return EMISSION_ALIAS;
        p->field[i] = call->read(source[i], size[i]);
        if (!p->field[i]) return EMISSION_RANGE;
    }
    return EMISSION_DONE;
}

static uint32_t polynomial(const void *coeff, uint32_t z, int fz)
{
    uint32_t v = fused(word(coeff, 4), pa_neg(z), word(coeff, 0), fz);
    v = fused(pa_neg(word(coeff, 8)), z, v, fz);
    v = fused(word(coeff, 12), z, v, fz);
    v = fused(pa_neg(word(coeff, 16)), z, v, fz);
    return fused(ONE, z, v, fz);
}

static int packet_pass(const EmissionCall *call, EmissionResult *out)
{
    PacketInputs p;
    int reason = packet_inputs(call, &p);
    if (reason != EMISSION_DONE) return reason;
    int fz = call->fz;
    uint32_t s[3], c[3], row[3][4];
    tiny_roundup = 0;
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t a = product(call->angle[i], 0x3c8efa35u, fz);
        uint32_t turns = pa_rint(product(a, 0x3e22f983u, fz), fz);
        uint32_t y = fused(a, 0xc0c90fdbu, turns, fz);
        int upper = pa_gt(y, 0x3fc90fdbu, fz);
        if (upper) y = pa_sub(0x40490fdbu, y, fz);
        int lower = pa_gt(0xbfc90fdbu, y, fz);
        if (lower) y = pa_sub(0xc0490fdbu, y, fz);
        uint32_t z = product(y, y, fz);
        s[i] = product(y, polynomial(p.field[0], z, fz), fz);
        c[i] = polynomial(p.field[1], z, fz) ^ (upper || lower ? SIGN : 0);
    }
    uint32_t latitude[4] = {c[1], c[1], s[1], 0};
    uint32_t tilt[4] = {s[1], s[1], c[1], 0};
    uint32_t plane[4] = {s[2], c[2], 0, 0};
    uint32_t lon[4] = {c[2], s[2], word(p.field[2], 0), word(p.field[2], 4)};
    uint32_t cross[4] = {c[2], s[2], word(p.field[3], 0), word(p.field[3], 4)};
    for (unsigned k = 0; k < 4; ++k) {
        row[0][k] = product(product(latitude[k], lon[k], fz), word(p.frame, 0), fz);
        uint32_t mixed = product(tilt[k], cross[k], fz);
        for (unsigned r = 1; r <= 2; ++r) {
            uint32_t left = product(mixed, r == 1 ? s[0] : c[0], fz);
            uint32_t right = product(plane[k], r == 1 ? c[0] : s[0], fz);
            right = product(right, word(p.field[r + 3], k * 4), fz);
            row[r][k] = product(pa_add(left, right, fz), word(p.frame, r * 16), fz);
        }
    }
    if (tiny_roundup) return EMISSION_FZ_ROUNDUP;
    memcpy(out->context_prefix, p.context, 44);
    for (unsigned r = 0; r < 4; ++r)
        memcpy(out->basis[r], p.frame + 96 - r * 16, 16);
    memcpy(out->rows, row, sizeof row);
    memcpy(out->translation, call->translation, 12);
    out->translation[3] = 0;
    return EMISSION_DONE;
}

static uint32_t advance_nan_time(const EmissionCall *call)
{
    int fz = call->fz;
    uint32_t duration = call->step;
    if (call->end_mode) {
        uint32_t left = pa_sub(call->end, pa_add(duration, call->clock, fz), fz);
        if (pa_gt(0, left, fz)) left = 0;
        if (!pa_gt(left, duration, fz)) duration = left;
    }
    return pa_add(call->carry, duration, fz);
}

/* Sums and differences of binary32 inputs cannot round up from below the
   normal boundary. DAZ/FTZ therefore implement their flushing exactly.
   MAXSS and MINSS return operand two on ties and unordered comparisons. */
static uint32_t advance_time(const EmissionCall *call, unsigned saved)
{
    if (call->fz) _mm_setcsr(saved | 0x8040u);
    __m128 step = _mm_set_ss(pa_f32(call->step));
    __m128 duration = step;
    if (call->end_mode) {
        __m128 until = _mm_add_ss(step, _mm_set_ss(pa_f32(call->clock)));
        __m128 left = _mm_sub_ss(_mm_set_ss(pa_f32(call->end)), until);
        left = _mm_max_ss(_mm_setzero_ps(), left);
        duration = _mm_min_ss(step, left);
    }
    __m128 sum = _mm_add_ss(_mm_set_ss(pa_f32(call->carry)), duration);
    uint32_t time = pa_u32(_mm_cvtss_f32(sum));
    return pa_isnan(time) ? advance_nan_time(call) : time;
}

static int reschedule_pass(const EmissionCall *call, EmissionResult *out, unsigned saved)
{
    uint64_t m = call->module, ptr = call->context + 8;
    if (!call->writable(m + 0x64, 4)) return EMISSION_STORE;
    const void *data = call->read(m + 0x54, 16);
    const void *set = call->read(ptr, 8);
    if (!data || !set) return EMISSION_RANGE;
    if (overlap(m + 0x5c, 4, ptr, 8)) return EMISSION_ALIAS;
    uint64_t addr = pointer_value(set) + 0x398;
    const void *scale = call->read(addr, 4);
    if (!scale) return EMISSION_RANGE;
    if (overlap(m + 0x5c, 4, addr, 4)) return EMISSION_ALIAS;
    if (!call->writable(m + 0x5c, 8)) return EMISSION_STORE;
    int fz = call->fz;
    tiny_roundup = 0;
    uint32_t variation = nearest_away(product(call->sample, word(data, 0), fz));
    uint32_t provisional = pa_add(call->interval_base, variation, fz);
    uint32_t interval = product(word(scale, 0), provisional, fz);
    if (tiny_roundup) return EMISSION_FZ_ROUNDUP;
    out->interval = interval;
    out->credit = pa_sub(word(data, 12), pa_u32((float)call->emitted), fz);
    out->time = advance_time(call, saved);
    return EMISSION_DONE;
}

int vfx_emission(const EmissionCall *call, EmissionResult *result, int *reason)
{
    unsigned saved = _mm_getcsr();
    int status;
    switch (call->pass) {
    case EMISSION_COUNT:
        status = count_pass(call, result);
        break;
    case EMISSION_PACKET:
        status = packet_pass(call, result);
        break;
    case EMISSION_RESCHEDULE:
        status = reschedule_pass(call, result, saved);
        break;
    case EMISSION_ADVANCE:
        if (!call->writable(call->module + 0x64, 4)) {
            status = EMISSION_STORE;
        } else {
            result->time = advance_time(call, saved);
            status = EMISSION_DONE;
        }
        break;
    default:
        status = EMISSION_RANGE;
        break;
    }
    _mm_setcsr(saved);
    *reason = status;
    return status == EMISSION_DONE;
}
