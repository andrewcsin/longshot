/* (longshot) Gameplay's Day length (HOS_OPT_DAY_LENGTH): the day and night last 1 to 5 times as long as the game's own.

   The time of day (f_803edf70) adds (int)(2 * step) game seconds a frame to the seconds of the day: 2 a 60th at the console's
   60 fps, a day of 86400 in 12 minutes. The hook site frame.wholeTimeOfDay (game/oot_sites.c hos_site_whole_time_of_day) hands that cut to hos_oot_day_whole, here. At
   x1 it is host/nn_vi.c's hos_frame_whole, exactly as without the row: the fractions carried under a cap other than 60 and
   at 60 below 60 fps (HOS_FRAME_CARRY), cut as the game cuts them otherwise. Longer, the amount is divided by the length and
   its fractions are always carried, per counter (its own remainders here, as host/frame_whole.h keeps hos_frame_whole's), whatever the step: 2 / 3 of a game second a frame at
   x3 and 60 fps, 1 / 3 at 120 fps (step 0.5), 4 / 3 at 30 fps (step 2), so the day keeps its new length against the clock
   whatever the Frame rate cap and Game speed (Real time or Per frame: Per frame below 60 fps slows the day with the rest
   of the game, as it does at x1). The row applies at once; a change of length starts the carry again from 0, less than a
   game second. */
#include <stdint.h>
#include <string.h>

#include "game_host.h"   /* (what the host gives the game: rx_option, hos_frame_whole) */

/* (the row's 0 to 4: x1 to x5; anything else x1, the game's) */
static int day_length(int option) {
    return option >= 1 && option <= 4 ? option + 1 : 1;
}

/* (the amount's bits divided by the length: a NaN, an amount not above 0, or one too large to cut stays as it is, and the
   carry cuts it as the game would) */
static uint32_t day_amount(uint32_t amount_bits, int length) {
    float amount;
    memcpy(&amount, &amount_bits, 4);
    if (!(amount > 0.0f) || amount >= 2147483648.0f) return amount_bits;
    amount /= (float)length;
    memcpy(&amount_bits, &amount, 4);
    return amount_bits;
}

/* (the counters' remainders, by their address: the game has one clock, a few slots keep a second one apart; the oldest is
   reused) */
#define DAY_SLOTS 8
static struct {
    uint64_t at[DAY_SLOTS];
    float rem[DAY_SLOTS];
    uint32_t used[DAY_SLOTS], calls;
} day_whole_state;

/* (as the lifted code cuts it: toward zero, NaN and below zero to 0, at most 0x7fffffff) */
static uint32_t day_cut(float f) {
    if (!(f > 0.0f)) return 0;
    if (f >= 2147483648.0f) return 0x7fffffffu;
    return (uint32_t)f;
}

/* (the whole game seconds of an amount (its bits), its fraction kept for the counter at `at`) */
static uint32_t day_carry(uint64_t at, uint32_t amount_bits) {
    float amount;
    memcpy(&amount, &amount_bits, 4);
    if (!(amount > 0.0f) || amount >= 2147483648.0f) return day_cut(amount);
    int slot = -1, oldest = 0;
    day_whole_state.calls++;
    for (int i = 0; i < DAY_SLOTS; i++) {
        if (day_whole_state.at[i] == at) { slot = i; break; }
        if (day_whole_state.used[i] < day_whole_state.used[oldest]) oldest = i;
    }
    if (slot < 0) slot = oldest, day_whole_state.at[slot] = at, day_whole_state.rem[slot] = 0.0f;
    day_whole_state.used[slot] = day_whole_state.calls;
    const float sum = day_whole_state.rem[slot] + amount;
    const uint32_t whole = day_cut(sum);
    day_whole_state.rem[slot] = sum - (float)whole;
    return whole;
}
static int day_whole_lock;   /* (the game's update threads: a spin on an int, held for a few loads) */

uint32_t hos_oot_day_whole(uint64_t at, uint32_t amount_bits) {
    const int length = day_length(rx_option(HOS_OPT_DAY_LENGTH, 0));
    if (length == 1) return hos_frame_whole(at, amount_bits);
    const uint32_t bits = day_amount(amount_bits, length);
    while (__atomic_exchange_n(&day_whole_lock, 1, __ATOMIC_ACQUIRE)) {
    }
    const uint32_t whole = day_carry(at, bits);
    __atomic_store_n(&day_whole_lock, 0, __ATOMIC_RELEASE);
    return whole;
}
