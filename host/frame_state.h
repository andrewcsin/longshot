/* Optional host-present frame-state trace. Hints are consumed once at the next
   boundary. The decoder count survives until each active decoder stops. */
#ifndef HOS_FRAME_STATE_H
#define HOS_FRAME_STATE_H

#include <stdint.h>

enum HosFrameHint {
    HOS_FRAME_PLAY = 1u << 0,
    HOS_FRAME_UNVERIFIED = 1u << 1,
    HOS_FRAME_GUEST_MENU = 1u << 2,
    HOS_FRAME_LOADING = 1u << 3,
    HOS_FRAME_MOVIE_TICK = 1u << 4,
    HOS_FRAME_DECODED = 1u << 5,
    HOS_FRAME_VIDEO_CHANGE = 1u << 6,
    HOS_FRAME_ONE_DECODER = 1u << 7,
    HOS_FRAME_HINT_MASK = HOS_FRAME_ONE_DECODER - 1
};

typedef enum {
    HOS_STATE_UNKNOWN, HOS_STATE_GAMEPLAY, HOS_STATE_INSERT_MENU,
    HOS_STATE_GAME_MENU, HOS_STATE_MOVIE, HOS_STATE_LOADING, HOS_STATE_TRANSITION
} HosFrameState;

typedef struct {
    int64_t at_ns;
    HosFrameState state;
} HosFrameBoundary;

typedef struct {
    HosFrameState state;
    int64_t ns;   /* zero when there is no interval */
    int64_t uncertain_ns;   /* boundary time excluded from the stable state */
} HosFrameInterval;

static inline HosFrameState hos_frame_state_classify(int insert_open, uint64_t evidence) {
    const int decoder_active = evidence >= HOS_FRAME_ONE_DECODER;
    if (insert_open > 0) return HOS_STATE_INSERT_MENU;
    if (evidence & HOS_FRAME_GUEST_MENU) return HOS_STATE_GAME_MENU;
    if ((evidence & HOS_FRAME_DECODED) || (decoder_active && (evidence & HOS_FRAME_MOVIE_TICK)))
        return HOS_STATE_MOVIE;
    if (evidence & HOS_FRAME_LOADING) return HOS_STATE_LOADING;
    if (insert_open < 0 || decoder_active ||
        (evidence & (HOS_FRAME_UNVERIFIED | HOS_FRAME_MOVIE_TICK | HOS_FRAME_VIDEO_CHANGE))) return HOS_STATE_UNKNOWN;
    return evidence & HOS_FRAME_PLAY ? HOS_STATE_GAMEPLAY : HOS_STATE_UNKNOWN;
}

static inline HosFrameInterval hos_frame_state_interval(HosFrameBoundary before, HosFrameBoundary now, int64_t cut_begin,
                                                         uint64_t evidence) {
    if (!before.at_ns || now.at_ns <= before.at_ns || cut_begin > now.at_ns)
        return (HosFrameInterval){HOS_STATE_UNKNOWN, 0, 0};
    const HosFrameState state = before.state == now.state && !(evidence & HOS_FRAME_VIDEO_CHANGE)
        ? now.state : HOS_STATE_TRANSITION;
    /* For stable states, only count time between the two clock brackets. */
    if (state == HOS_STATE_TRANSITION) return (HosFrameInterval){state, now.at_ns - before.at_ns, 0};
    const int64_t end = cut_begin > before.at_ns ? cut_begin : before.at_ns;
    return (HosFrameInterval){state, end - before.at_ns, now.at_ns - end};
}

void hos_frame_state_end(void);
int hos_frame_state_enabled(void);
void hos_frame_state_note(unsigned hints);
void hos_frame_state_decoder(int *active, int decoded);

#endif
