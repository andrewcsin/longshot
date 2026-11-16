// Co-op, the other players' places (coop_players.h): which position messages are taken, and who is shown where.
#include "coop_players.h"

#include <math.h>
#include <string.h>

static int member_ok(int id) { return id >= 1 && id <= COOP_MAX_MEMBERS; }

void coop_players_roster(CoopPlayers *p, int self, const int *ids, const uint64_t *sessions, int n) {
    uint8_t listed[COOP_MAX_MEMBERS + 1] = {0};
    uint64_t session[COOP_MAX_MEMBERS + 1] = {0};
    int others = 0;
    for (int i = 0; i < n; i++) {
        if (!member_ok(ids[i]) || listed[ids[i]]) continue;
        listed[ids[i]] = 1, session[ids[i]] = sessions[i];
        others += ids[i] != self;
    }
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++)
        if (!listed[id] || !p->listed[id] || session[id] != p->session[id]) memset(&p->r[id], 0, sizeof p->r[id]);
    if (!n) p->taken = p->refused = 0, p->sent_any = 0;
    memcpy(p->listed, listed, sizeof listed), memcpy(p->session, session, sizeof session);
    p->self = n ? self : 0, p->others = others;
}

// The delay a member is shown behind at now: where it was at the last position, moving toward where the arrivals ask for it to be
// (receive), at the allowed speed up or down.
static double behind_now(const CoopPlayerTrack *r, uint64_t now_ms) {
    const double dt = now_ms > r->behind_at ? (double)(now_ms - r->behind_at) / 1000.0 : 0.0;
    if (r->behind_to > r->behind_from) return fmin(r->behind_to, r->behind_from + COOP_PLAYERS_GROW_MS_S * dt);
    return fmax(r->behind_to, r->behind_from - COOP_PLAYERS_SHRINK_MS_S * dt);
}

int coop_players_receive(CoopPlayers *p, int from, const uint8_t *bytes, size_t n, uint64_t now_ms) {
    CoopPos pos;
    int ok = member_ok(from) && from != p->self && p->listed[from] && coop_pos_parse(bytes, n, &pos);
    for (int k = 0; ok && k < 3; k++) ok = fabsf(pos.pos[k]) <= COOP_PLAYERS_FAR;
    if (!ok) {
        p->refused++;
        return 0;
    }
    // Honest senders use atan2. Normalize other finite rotations before subtraction can overflow in interpolation.
    if (fabsf(pos.yaw) > 3.14159265f) pos.yaw = remainderf(pos.yaw, 6.28318531f);
    CoopPlayerTrack *r = &p->r[from];
    const int fresh = coop_pos_fresh(&r->seen, p->session[from], pos.pseq, now_ms);
    if (!fresh) {   // sent again, or older than the last one taken
        p->refused++;
        return 0;
    }
    // another session's, or from before a silence; or the sender starts or stops showing the others (its slow places are
    // seconds apart): not places to move between now
    if (fresh == 2 || (r->n && ((r->pose[r->head].flags ^ pos.flags) & (COOP_POS_SLOW | COOP_POS_ADULT)))) r->n = 0;
    const int first = !r->n, was_held = !first && (r->pose[r->head].flags & COOP_POS_EVENT) != 0;
    const int32_t off = (int32_t)((uint32_t)now_ms - pos.t_ms);
    r->offset = first || off < r->offset ? off : r->offset == INT32_MAX ? INT32_MAX : r->offset + 1;
    if (first) {
        r->need_n = r->need_head = 0;
        r->behind_from = r->behind_to = COOP_PLAYERS_BEHIND_MS, r->behind_at = now_ms;
    } else if (!((pos.flags | r->pose[r->head].flags) & COOP_POS_EVENT)) {   // (a held pose, and the first after one, come 500 ms or so apart: that says nothing of the link)
        // how old the newest pose got, in the sender's time, before this one came in: the gap between their stamps and how much
        // later this one arrived than the earliest did. The delay has to exceed it for the body never to run dry.
        int64_t late = (int64_t)off - r->offset, gap = (int32_t)(pos.t_ms - r->pose[r->head].t_ms);
        late = late < 0 ? 0 : late > UINT16_MAX ? UINT16_MAX : late, gap = gap < 0 ? 0 : gap > UINT16_MAX ? UINT16_MAX : gap;
        r->need[r->need_head] = (uint16_t)(late + gap > UINT16_MAX ? UINT16_MAX : late + gap);
        r->need_head = (r->need_head + 1) % COOP_PLAYERS_NEED_N;
        if (r->need_n < COOP_PLAYERS_NEED_N) r->need_n++;
        uint16_t top[COOP_PLAYERS_NEED_RANK] = {0};   // the largest few, descending
        const int keep = r->need_n < COOP_PLAYERS_NEED_RANK ? r->need_n : COOP_PLAYERS_NEED_RANK;
        for (int i = 0; i < r->need_n; i++) {
            uint16_t v = r->need[i];
            for (int k = 0; k < COOP_PLAYERS_NEED_RANK; k++)
                if (v > top[k]) {
                    const uint16_t t = top[k];
                    top[k] = v, v = t;
                }
        }
        const int rank = top[keep - 1] - COOP_PLAYERS_NEED_LEAD_MS;
        r->behind_from = behind_now(r, now_ms), r->behind_at = now_ms;
        r->behind_to = rank < COOP_PLAYERS_BEHIND_MS ? COOP_PLAYERS_BEHIND_MS : rank > COOP_PLAYERS_BEHIND_MAX_MS ? COOP_PLAYERS_BEHIND_MAX_MS : rank;
    }
    r->head = (r->head + 1) % COOP_PLAYERS_HIST;
    r->pose[r->head] = pos, r->recv_ms[r->head] = now_ms;
    if ((pos.flags & COOP_POS_EVENT) && !was_held) r->event_ms = now_ms;
    if (r->n < COOP_PLAYERS_HIST) r->n++;
    p->taken++;
    return 1;
}

// Whether every other member of the room is known to stand in a map that is not me's: each one's newest position, heard within
// COOP_PLAYERS_FRESH_MS, names an area, and another one. A member never heard, or heard longer ago, or in no map, is not known to be anywhere.
static int all_apart(const CoopPlayers *p, const CoopPos *me, uint64_t now_ms) {
    int others = 0;
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        if (id == p->self || !p->listed[id]) continue;
        const CoopPlayerTrack *r = &p->r[id];
        if (!r->n) return 0;
        const CoopPos *last = &r->pose[r->head];
        if (now_ms - r->recv_ms[r->head] >= COOP_PLAYERS_FRESH_MS || !last->area[0] || !strcmp(last->area, me->area)) return 0;
        others++;
    }
    return others > 0;
}

size_t coop_players_send(CoopPlayers *p, uint8_t *out, size_t cap, CoopPos *me, uint64_t now_ms) {
    if (!p->others) return 0;
    if (p->sent_any) {
        const uint64_t since = now_ms - p->sent_ms;
        const int full = (me->flags & COOP_POS_IN_WORLD) && !(me->flags & COOP_POS_SLOW);
        const int changed = me->flags != p->sent_flags || strcmp(me->area, p->sent_area);
        // (a held pose says the same thing again: one in COOP_PLAYERS_EVENT_MS, not the full rate, and not the sparser one for a room that is elsewhere either)
        const uint64_t wait = !full ? COOP_PLAYERS_SLOW_MS : (me->flags & COOP_POS_EVENT) ? COOP_PLAYERS_EVENT_MS :
                              all_apart(p, me, now_ms) ? COOP_PLAYERS_APART_MS : COOP_PLAYERS_SEND_MS;
        if (since < COOP_PLAYERS_SEND_MS || (!changed && since < wait)) return 0;
    }
    // (the slots Link does not use come with no node: a receiver skips such a slot, so those past the last one with a node are not sent)
    while (me->nslots && !me->slot[me->nslots - 1].node[0]) me->nslots--;
    me->pseq = p->pseq + 1, me->t_ms = (uint32_t)now_ms;
    const size_t n = coop_pos_pack(out, cap, me);
    if (n) {
        p->pseq++, p->sent_ms = now_ms, p->sent_any = 1, p->sent_flags = me->flags;
        memcpy(p->sent_area, me->area, sizeof p->sent_area);
    }
    return n;
}

static float turn_between(float a, float b, float t) {   // from angle a toward b the short way
    float d = fmodf(b - a + 3.14159265f, 6.28318531f);
    if (d < 0) d += 6.28318531f;
    return a + (d - 3.14159265f) * t;
}

// How fast the path from a to b goes, span ms apart, metres a second, into vel; 0 for a slope that is no speed (COOP_PLAYERS_VEL_MAX).
static void slope(const CoopPos *a, const CoopPos *b, int32_t span, float vel[3]) {
    float v[3] = {0}, sq = 0.0f;
    if (span > 0)
        for (int i = 0; i < 3; i++) v[i] = (b->pos[i] - a->pos[i]) * 1000.0f / (float)span, sq += v[i] * v[i];
    const int ok = span > 0 && isfinite(sq) && sq <= COOP_PLAYERS_VEL_MAX * COOP_PLAYERS_VEL_MAX;
    for (int i = 0; i < 3; i++) vel[i] = ok ? v[i] : 0.0f;
}

// The time shown is at or past the newest position: carry on from it at the speed of the last two, for at most
// COOP_PLAYERS_EXTRAP_MS, in one map and age and from two near enough in time, neither of them held (COOP_POS_EVENT: the body stays where it was
// told, and a pose that is not held after one is a new place, not a speed). past (ms, 0 or more) is how far.
static void carry_on(const CoopPlayerTrack *r, int32_t past, CoopPos *out, CoopPlaceInfo *info) {
    if (r->n < 2 || past < 0) return;
    const CoopPos *newest = &r->pose[r->head], *before = &r->pose[(r->head - 1 + COOP_PLAYERS_HIST) % COOP_PLAYERS_HIST];
    const int32_t span = (int32_t)(newest->t_ms - before->t_ms);
    if (span <= 0 || span > COOP_PLAYERS_EXTRAP_GAP_MS || strcmp(before->area, newest->area) || ((before->flags ^ newest->flags) & COOP_POS_ADULT) ||
        !(before->flags & newest->flags & COOP_POS_IN_WORLD) || ((before->flags | newest->flags) & COOP_POS_EVENT))
        return;
    const double ahead = past < COOP_PLAYERS_EXTRAP_MS ? past : COOP_PLAYERS_EXTRAP_MS;
    for (int i = 0; i < 3; i++) out->pos[i] = (float)(newest->pos[i] + ((double)newest->pos[i] - before->pos[i]) / span * ahead);
    if (info) {
        info->at = COOP_PLACE_EXTRAPOLATED, info->f = (float)(ahead / COOP_PLAYERS_EXTRAP_MS);
        if (past < COOP_PLAYERS_EXTRAP_MS) slope(before, newest, span, info->vel);   // (past the carrying on it holds where it is: still)
    }
}

// 1 when the pose k back from the newest (0: the newest) is a held one (COOP_POS_EVENT) or the first after one: a place that is at it, or goes on from it, is the
// event's. (A pose that is not held after a held one is a new place, not a speed: nothing is carried on from it, and the place goes there from the last held pose
// in the poses' own gap, and for the next gap on from it.)
static int held_from(const CoopPlayerTrack *r, int k) {
    const CoopPos *at = &r->pose[(r->head - k + COOP_PLAYERS_HIST) % COOP_PLAYERS_HIST];
    const CoopPos *before = &r->pose[(r->head - k - 1 + COOP_PLAYERS_HIST) % COOP_PLAYERS_HIST];
    return (at->flags & COOP_POS_EVENT) != 0 || (k + 1 < r->n && (before->flags & COOP_POS_EVENT) != 0);
}

// The place of r shown at now: between the two positions around its delay ago by the sender's clock, carried on from the newest
// one when that is older, the oldest kept when all are newer. info (NULL: not wanted) says which poses it used, and whether the place
// is a held pose's (info->held: COOP_POS_EVENT; the follower, coop_follow.h, is told, so that it neither runs over the event's place nor eases the way out of it).
static void place_at(const CoopPlayerTrack *r, uint64_t now_ms, CoopPos *out, CoopPlaceInfo *info) {
    const int behind = (int)behind_now(r, now_ms);
    const uint32_t t = (uint32_t)now_ms - (uint32_t)r->offset - (uint32_t)behind;
    const CoopPos *newest = &r->pose[r->head];
    *out = *newest;
    if (info) {
        *info = (CoopPlaceInfo){.newest_pseq = newest->pseq, .newest_t_ms = newest->t_ms, .a_pseq = newest->pseq, .b_pseq = newest->pseq,
                                .target_t_ms = t, .offset_ms = r->offset, .behind_ms = behind, .f = 1.0f, .n = (uint8_t)r->n, .at = COOP_PLACE_NEWEST,
                                .held = (uint8_t)held_from(r, 0)};
    }
    if ((int32_t)(t - newest->t_ms) >= 0) {
        carry_on(r, (int32_t)(t - newest->t_ms), out, info);
        return;
    }
    for (int k = 0; k + 1 < r->n; k++) {
        const CoopPos *b = &r->pose[(r->head - k + COOP_PLAYERS_HIST) % COOP_PLAYERS_HIST];
        const CoopPos *a = &r->pose[(r->head - k - 1 + COOP_PLAYERS_HIST) % COOP_PLAYERS_HIST];
        if ((int32_t)(t - a->t_ms) < 0) {
            *out = *a;
            if (info) info->a_pseq = info->b_pseq = a->pseq, info->f = 0.0f, info->at = COOP_PLACE_OLDEST, info->held = (uint8_t)held_from(r, k + 1);
            continue;
        }
        const int32_t span = (int32_t)(b->t_ms - a->t_ms);
        const float f = span > 0 ? fminf(1.0f, fmaxf(0.0f, (float)(int32_t)(t - a->t_ms) / (float)span)) : 1.0f;
        if (info) info->a_pseq = a->pseq, info->b_pseq = b->pseq, info->f = f, info->at = COOP_PLACE_BETWEEN, info->held = (uint8_t)held_from(r, k + 1);
        *out = f < 0.5f ? *a : *b;
        // Never blend different ages/maps or a pose with no place. Gear remains discrete, not an interpolated ID.
        if (strcmp(a->area, b->area) || ((a->flags ^ b->flags) & COOP_POS_ADULT) || !(a->flags & b->flags & COOP_POS_IN_WORLD)) return;
        for (int i = 0; i < 3; i++) out->pos[i] = a->pos[i] + (b->pos[i] - a->pos[i]) * f;
        out->yaw = turn_between(a->yaw, b->yaw, f);
        if (info && span > 0) slope(a, b, span, info->vel);
        for (int i = 0; i < out->nslots && i < a->nslots && i < b->nslots; i++)
            if (!strcmp(a->slot[i].node, b->slot[i].node) && b->slot[i].frame >= a->slot[i].frame)
                out->slot[i].frame = (float)((double)a->slot[i].frame + ((double)b->slot[i].frame - a->slot[i].frame) * f);
        return;
    }
}

int coop_players_show_info(const CoopPlayers *p, int id, uint32_t accepted, const char *map, uint64_t now_ms, CoopPos *out, CoopPlaceInfo *info) {
    if (info) *info = (CoopPlaceInfo){0};
    if (!member_ok(id) || id == p->self || !p->listed[id]) return COOP_PLAYER_ABSENT;
    if (!(accepted >> id & 1)) return COOP_PLAYER_NOT_ACCEPTED;
    const CoopPlayerTrack *r = &p->r[id];
    if (!r->n) return COOP_PLAYER_NOT_HEARD;
    const CoopPos *latest = &r->pose[r->head];
    if (out) *out = *latest;
    if (latest->flags & COOP_POS_SLOW) return COOP_PLAYER_SLOW;
    if (!(latest->flags & COOP_POS_IN_WORLD) || !latest->area[0]) return COOP_PLAYER_NOT_IN_MAP;
    if (!map || strcmp(latest->area, map)) return COOP_PLAYER_OTHER_MAP;
    const uint64_t age = now_ms - r->recv_ms[r->head];
    if (age >= COOP_PLAYERS_GRACE_MS) return COOP_PLAYER_TIMED_OUT;
    if (age >= COOP_PLAYERS_FRESH_MS) return COOP_PLAYER_HELD;
    CoopPos at;
    place_at(r, now_ms, &at, info);
    if (out) *out = at;
    if (!(at.flags & COOP_POS_IN_WORLD) || !at.area[0]) return COOP_PLAYER_NOT_IN_MAP;
    if (!map || strcmp(at.area, map)) return COOP_PLAYER_OTHER_MAP;
    return COOP_PLAYER_SHOWN;
}

void coop_players_follow(CoopFollowBody *body, CoopCadence *cadence, CoopPos *at, const CoopPlaceInfo *info, const float *read, int held, uint64_t now_ms,
                         CoopFollowDrawn *drawn) {
    static const float still[3] = {0};
    CoopFollowDrawn local;
    if (!drawn) drawn = &local;
    coop_follow_body_frame(body, read, at->pos, info ? info->vel : still, at->yaw, held, now_ms, coop_cadence_at(cadence, now_ms), drawn);
    memcpy(at->pos, drawn->pos, sizeof at->pos);
    at->yaw = drawn->yaw;
}

int coop_players_show(const CoopPlayers *p, int id, uint32_t accepted, const char *map, uint64_t now_ms, CoopPos *out) {
    return coop_players_show_info(p, id, accepted, map, now_ms, out, NULL);
}

const char *coop_players_why(int reason) {
    switch (reason) {
    case COOP_PLAYER_SHOWN: return "shown";
    case COOP_PLAYER_ABSENT: return "left the room";
    case COOP_PLAYER_NOT_ACCEPTED: return "not accepted or not identified";
    case COOP_PLAYER_SLOW: return "its game shows nobody";
    case COOP_PLAYER_NOT_HEARD: return "not heard";
    case COOP_PLAYER_TIMED_OUT: return "not heard";
    case COOP_PLAYER_HELD: return "waiting for a fresh pose";
    case COOP_PLAYER_NOT_IN_MAP: return "in no map";
    case COOP_PLAYER_OTHER_MAP: return "in another map";
    }
    return "?";
}

int coop_players_last(const CoopPlayers *p, int id, uint64_t now_ms, CoopPos *out, uint64_t *age_ms) {
    if (!member_ok(id) || id == p->self || !p->listed[id] || !p->r[id].n) return 0;
    const CoopPlayerTrack *r = &p->r[id];
    if (out) *out = r->pose[r->head];
    if (age_ms) *age_ms = now_ms - r->recv_ms[r->head];
    return 1;
}

int coop_players_event(const CoopPlayers *p, int id, uint64_t now_ms, uint64_t *for_ms) {
    if (for_ms) *for_ms = 0;
    if (!member_ok(id) || id == p->self || !p->listed[id] || !p->r[id].n) return 0;
    const CoopPlayerTrack *r = &p->r[id];
    if (!(r->pose[r->head].flags & COOP_POS_EVENT)) return 0;
    if (for_ms) *for_ms = now_ms > r->event_ms ? now_ms - r->event_ms : 0;
    return 1;
}
