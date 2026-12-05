#include "vfx_ecalc.h"

#include <immintrin.h>
#include <string.h>

enum {
    MODE = 0x20,
    MODULE_MASK = 0x28,
    CAPACITY = 0x7c,
    LAST = 0xc8,
    FIRST = 0xcc,
    COUNT = 0xd0,
    SECONDARY = 0xdc,
    PRIMARY = 0xe4,
    PARTICLE_TIME = 0xe8,
    LIST = 0x2c8,
    CLEAR_COUNT = 0x2d0,
    TIME_TABLE = 0x970,
    CLOCK_BYTES = 0xe8,
    LIVE_BYTES = 0x978
};

static inline uint32_t load_word(const unsigned char *p)
{
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static inline uint64_t load_address(const unsigned char *p)
{
    uint64_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static inline void store_word(unsigned char *p, uint32_t value)
{
    memcpy(p, &value, sizeof(value));
}

static inline int fits(uint64_t address, uint64_t bytes)
{
    return address <= UINT64_MAX - (bytes - 1);
}

/* Both intervals are nonempty and their last bytes have been checked. */
static inline int overlaps(uint64_t a, uint64_t a_bytes, uint64_t b, uint64_t b_bytes)
{
    return a - b < b_bytes || b - a < a_bytes;
}

static inline uint32_t flush_word(uint32_t bits)
{
    return (bits & 0x7fffffffU) < 0x00800000U ? bits & 0x80000000U : bits;
}

static inline int is_nan(uint32_t bits)
{
    return (bits & 0x7fffffffU) > 0x7f800000U;
}

static inline uint32_t arm_sum_nan(uint32_t step, uint32_t previous)
{
    const uint32_t quiet = 0x00400000U;

    if (is_nan(step) && !(step & quiet))
        return step | quiet;
    if (is_nan(previous) && !(previous & quiet))
        return previous | quiet;
    if (is_nan(step))
        return step;
    if (is_nan(previous))
        return previous;
    return 0x7fc00000U;
}

static enum EcalcReason update_clocks(const EcalcCall *call)
{
    const uint64_t address = call->emitter;
    if (!fits(address, CLOCK_BYTES))
        return ECALC_RANGE;
    const unsigned char *record = call->read_range(address, CLOCK_BYTES);
    if (!record)
        return ECALC_RANGE;

    unsigned char *mask = call->write_range(address + MODULE_MASK, 8);
    if (!mask)
        return ECALC_STORE;
    unsigned char *primary_out = call->write_range(address + PRIMARY, 4);
    if (!primary_out)
        return ECALC_STORE;
    unsigned char *secondary_out = NULL;
    if (load_word(record + MODE) == 2) {
        secondary_out = call->write_range(address + SECONDARY, 4);
        if (!secondary_out)
            return ECALC_STORE;
    }

    uint32_t step = call->step_bits;
    uint32_t primary = load_word(record + PRIMARY);
    uint32_t secondary = secondary_out ? load_word(record + SECONDARY) : 0;
    const int fz = call->fz;
    if (fz) {
        step = flush_word(step);
        primary = flush_word(primary);
        secondary = flush_word(secondary);
    }

    unsigned mxcsr = _mm_getcsr();
    __m128 addend = _mm_castsi128_ps(_mm_set1_epi32((int)step));
    __m128 elapsed = _mm_castsi128_ps(_mm_set_epi32(0, 0, (int)secondary, (int)primary));
    /* Keep host arithmetic between the MXCSR snapshot and restoration. */
    __asm__ volatile ("" : "+x"(addend) : "r"(mxcsr));
    __m128 sums = _mm_add_ps(addend, elapsed);
    __asm__ volatile ("" : : "x"(sums) : "memory");
    _mm_setcsr(mxcsr);

    __m128i words = _mm_castps_si128(sums);
    uint32_t sum = (uint32_t)_mm_cvtsi128_si32(words);
    if (is_nan(sum))
        sum = arm_sum_nan(step, primary);
    if (fz)
        sum = flush_word(sum);
    memset(mask, 0, 8);
    store_word(primary_out, sum);

    if (secondary_out) {
        sum = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(words, 4));
        if (is_nan(sum))
            sum = arm_sum_nan(step, secondary);
        if (fz)
            sum = flush_word(sum);
        store_word(secondary_out, sum);
    }
    return ECALC_DONE;
}

static int32_t find_live(const unsigned char *table, int32_t capacity, int32_t first,
                         int32_t last, uint32_t time_bits, int fz)
{
    unsigned mxcsr = _mm_getcsr();
    if (fz)
        _mm_setcsr(mxcsr | _MM_FLUSH_ZERO_ON | _MM_DENORMALS_ZERO_ON);

    __m128 now = _mm_castsi128_ps(_mm_cvtsi32_si128((int)time_bits));
    __asm__ volatile ("" : "+x"(now) : : "memory");
    __m128 zero = _mm_setzero_ps();
    int32_t index = first;
    int32_t live = -1;
    for (;;) {
        const unsigned char *row = table + 8 * (uint64_t)index;
        __m128 birth = _mm_castsi128_ps(_mm_cvtsi32_si128((int)load_word(row)));
        if (_mm_movemask_ps(_mm_cmple_ss(zero, birth)) & 1) {
            __m128 age = _mm_sub_ss(now, birth);
            __m128 lifetime = _mm_cvtsi32_ss(zero, (int32_t)load_word(row + 4));
            __m128 nonnegative = _mm_cmple_ss(zero, age);
            __m128 before_death = _mm_cmplt_ss(age, lifetime);
            if (_mm_movemask_ps(_mm_and_ps(nonnegative, before_death)) & 1) {
                live = index;
                break;
            }
        }
        if (index == last)
            break;
        index++;
        if (index == capacity)
            index = 0;
    }
    __asm__ volatile ("" : : "r"(live) : "memory");
    _mm_setcsr(mxcsr);
    return live;
}

static enum EcalcReason rebuild_list(const EcalcCall *call)
{
    const uint64_t address = call->emitter;
    if (!fits(address, LIVE_BYTES))
        return ECALC_RANGE;
    const unsigned char *record = call->read_range(address, LIVE_BYTES);
    if (!record)
        return ECALC_RANGE;

    const int32_t clear_count = (int32_t)load_word(record + CLEAR_COUNT);
    if (clear_count < 0)
        return ECALC_RING;
    uint64_t clear_bytes = 16 * (uint64_t)clear_count;
    const uint64_t list_address = load_address(record + LIST);
    if (clear_bytes && !fits(list_address, clear_bytes))
        return ECALC_STORE;
    if (clear_bytes && overlaps(list_address, clear_bytes, address, LIVE_BYTES))
        return ECALC_ALIAS;

    const int32_t first = (int32_t)load_word(record + FIRST);
    const int active = (call->update_flags & 1) && first >= 0;
    int32_t capacity = 0;
    int32_t new_first = first;
    uint32_t count = 0;
    uint64_t table_address = 0;
    uint64_t table_bytes = 0;
    if (active) {
        capacity = (int32_t)load_word(record + CAPACITY);
        const int32_t last = (int32_t)load_word(record + LAST);
        if (capacity <= first || last < 0 || last >= capacity)
            return ECALC_RING;

        table_address = load_address(record + TIME_TABLE);
        table_bytes = 8 * (uint64_t)capacity;
        if (!fits(table_address, table_bytes))
            return ECALC_RANGE;
        if (overlaps(table_address, table_bytes, address, LIVE_BYTES) ||
            (clear_bytes && overlaps(list_address, clear_bytes, table_address, table_bytes)))
            return ECALC_ALIAS;
        const unsigned char *table = call->read_range(table_address, table_bytes);
        if (!table)
            return ECALC_RANGE;

        int32_t live = find_live(table, capacity, first, last,
                                 load_word(record + PARTICLE_TIME), call->fz);
        new_first = last;
        if (live >= 0) {
            new_first = live;
            count = (uint32_t)(last >= live ? last - live + 1 : capacity - live + last + 1);
        }
    }

    uint64_t used_bytes = clear_bytes;
    if (count) {
        uint64_t index_bytes = 16 * (uint64_t)(count - 1) + 4;
        if (index_bytes > used_bytes) {
            used_bytes = index_bytes;
            if (!fits(list_address, used_bytes))
                return ECALC_STORE;
            if (overlaps(list_address, used_bytes, address, LIVE_BYTES) ||
                overlaps(list_address, used_bytes, table_address, table_bytes))
                return ECALC_ALIAS;
        }
    }

    unsigned char *count_out = call->write_range(address + COUNT, 4);
    if (!count_out)
        return ECALC_STORE;
    unsigned char *first_out = NULL;
    if (active) {
        first_out = call->write_range(address + FIRST, 4);
        if (!first_out)
            return ECALC_STORE;
    }

    unsigned char *list = NULL;
    if (used_bytes) {
        list = call->write_range(list_address, used_bytes);
        if (!list)
            return ECALC_STORE;
    }
    if (clear_bytes)
        memset(list, 0, clear_bytes);
    uint32_t index = (uint32_t)new_first;
    for (uint32_t slot = 0; slot < count; slot++) {
        store_word(list + 16 * (uint64_t)slot, index);
        if (++index == (uint32_t)capacity)
            index = 0;
    }
    if (first_out)
        store_word(first_out, (uint32_t)new_first);
    store_word(count_out, count);
    return ECALC_DONE;
}

int vfx_ecalc(const EcalcCall *call, enum EcalcReason *reason)
{
    *reason = call->pass == ECALC_CLOCKS ? update_clocks(call) : rebuild_list(call);
    return *reason == ECALC_DONE;
}
