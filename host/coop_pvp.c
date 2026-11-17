/* (longshot) See coop_pvp.h. No game calls, no files, no allocation, no threads: the caller serializes every call. */
#include "coop_pvp.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { HELD_MS = 10000, DROP_LOG_MS = 1000 };   /* HELD_MS: a Ready that could not be taken yet (a menu is open) waits this long */
static const float PI_F = 3.14159265358979f;

/* ---- the authored numbers */
void coop_pvp_tune_default(CoopPvpTune *t) {
    *t = (CoopPvpTune){.reach = {1.5f, 1.9f}, .cone_deg = 60.0f, .height = 1.0f, .overlap = 0.3f, .shield_deg = 90.0f,
                       .window_lo = 3.0f, .window_hi = 14.0f, .fresh_ms = 1500};
}

static int number(const char *s, float lo, float hi, float *out) {
    char *end = NULL;
    const double v = strtod(s, &end);
    if (!*s || !end || *end || !isfinite(v) || v < lo || v > hi) return 0;
    *out = (float)v;
    return 1;
}

int coop_pvp_tune_parse(CoopPvpTune *t, const char *text) {
    if (!t || !text) return 0;
    CoopPvpTune n = *t;
    const char *p = text;
    while (*p) {
        const char *comma = strchr(p, ',');
        const size_t len = comma ? (size_t)(comma - p) : strlen(p);
        char item[48];
        if (!len || len >= sizeof item) return 0;
        memcpy(item, p, len), item[len] = 0;
        char *eq = strchr(item, '=');
        if (!eq || eq == item) return 0;
        *eq++ = 0;
        float v = 0;
        if (!strcmp(item, "reach_child")) { if (!number(eq, 0.3f, 4.0f, &v)) return 0; n.reach[0] = v; }
        else if (!strcmp(item, "reach_adult")) { if (!number(eq, 0.3f, 4.0f, &v)) return 0; n.reach[1] = v; }
        else if (!strcmp(item, "cone")) { if (!number(eq, 1.0f, 89.0f, &v)) return 0; n.cone_deg = v; }
        else if (!strcmp(item, "height")) { if (!number(eq, 0.1f, 3.0f, &v)) return 0; n.height = v; }
        else if (!strcmp(item, "overlap")) { if (!number(eq, 0.0f, 1.0f, &v)) return 0; n.overlap = v; }
        else if (!strcmp(item, "shield")) { if (!number(eq, 10.0f, 170.0f, &v)) return 0; n.shield_deg = v; }
        else if (!strcmp(item, "window_lo")) { if (!number(eq, 0.0f, 200.0f, &v)) return 0; n.window_lo = v; }
        else if (!strcmp(item, "window_hi")) { if (!number(eq, 0.0f, 400.0f, &v)) return 0; n.window_hi = v; }
        else if (!strcmp(item, "fresh")) { if (!number(eq, 250.0f, 10000.0f, &v)) return 0; n.fresh_ms = (unsigned)v; }
        else return 0;
        if (!comma) break;
        p = comma + 1;
        if (!*p) return 0;
    }
    if (n.window_hi <= n.window_lo) return 0;
    *t = n;
    return 1;
}

/* ---- geometry */
static float wrap_deg(float rad) {
    float d = rad * (180.0f / PI_F);
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
    return fabsf(d);
}

void coop_pvp_geometry(const CoopPvpTune *t, int adult, const float a[3], float a_yaw, const float v[3], float v_yaw,
                       CoopPvpGeometry *g) {
    const float dx = v[0] - a[0], dz = v[2] - a[2];
    memset(g, 0, sizeof *g);
    g->dy = v[1] - a[1];
    g->dist = hypotf(dx, dz);
    if (g->dist > 1e-4f) {
        const float heading = atan2f(dx, dz);
        g->facing_err_deg = wrap_deg(a_yaw - heading);
        g->shield_err_deg = wrap_deg(v_yaw - (heading + PI_F));
    }
    g->in_reach = g->dist <= t->reach[adult != 0];
    /* bodies inside each other have no direction between them (the heading of a 0.01 m offset is noise: two pilots stood 0.01 m apart and every
       swing of both was a "facing" miss), so inside the overlap distance the facing test passes; the reported error stays the real one */
    g->in_cone = g->facing_err_deg <= t->cone_deg || g->dist < t->overlap;
    g->in_height = fabsf(g->dy) <= t->height;
}

/* ---- the swing: one slash is one identity */
static int slash_node(const char *name) { return !strncmp(name, "CutS", 4); }

CoopPvpSwingState coop_pvp_swing_update(CoopPvpSwing *s, const CoopPos *peer, const CoopPvpTune *t) {
    CoopPvpSwingState out = {0};
    const char *node = NULL;
    float frame = 0;
    for (unsigned i = 0; i < peer->nslots && i < COOP_POS_SLOTS; i++)
        if (slash_node(peer->slot[i].node)) { node = peer->slot[i].node; frame = peer->slot[i].frame; break; }
    if (!node) {
        if (s->id) out.ended = 1, out.id = s->id, out.frame = s->frame;
        s->node[0] = 0, s->id = 0, s->frame = 0;
        return out;
    }
    if (!isfinite(frame)) frame = 0;
    if (!s->node[0] || strcmp(s->node, node) || frame + 1.0f < s->frame) {
        s->id = ++s->counter;
        s->resolved = 0;
        out.started = 1;
    }
    snprintf(s->node, sizeof s->node, "%s", node);
    s->frame = frame;
    out.id = s->id, out.frame = frame;
    out.in_window = frame >= t->window_lo && frame <= t->window_hi;
    out.passed = frame > t->window_hi;
    return out;
}

/* ---- the observer: every proof here is the receiver's own */
int coop_pvp_observe(const CoopDuelAttack *a, CoopDuelContact *out, void *local) {
    CoopPvpLocal *l = local;
    if (!l) return 0;
    l->why = "capability";
    if (!a || !out) return 0;
    memset(out, 0, sizeof *out);
    const CoopPos *peer = &l->peer;
    /* a pose that stands in no map, or shows nothing, proves no place; a missing native reading proves nothing: refuse */
    if (!(peer->flags & COOP_POS_IN_WORLD) || (peer->flags & COOP_POS_SLOW) || l->guard < 0 || l->invulnerable < 0 ||
        !l->native_units || l->native_units > 160) return 0;
    const int adult = (peer->flags & COOP_POS_ADULT) != 0;
    coop_pvp_geometry(&l->tune, adult, peer->pos, peer->yaw, l->self_pos, l->self_yaw, &l->geo);
    if (peer->sword != l->kit_sword || !(peer->hands & COOP_HAND_SWORD)) { l->why = "kit"; return 1; }
    if (!l->geo.in_reach) { l->why = "range"; return 1; }
    if (!l->geo.in_cone) { l->why = "facing"; return 1; }
    if (!l->geo.in_height) { l->why = "height"; return 1; }
    out->contact = 1;
    out->native_units = (uint16_t)l->native_units;
    out->invulnerable = l->invulnerable == 1;
    out->shielded = l->guard == 1 && l->geo.shield_err_deg <= l->tune.shield_deg;
    l->why = out->shielded ? "shielded" : out->invulnerable ? "invulnerable" : "hit";
    return 1;
}

/* ---- the match */
static const char *const state_name[] = {"Off", "Read terms", "Countdown", "Duel", "Finishing round", "Round ended", "Match ended", "Interrupted"};

void coop_pvp_init(CoopPvp *p, const CoopPvpTune *tune) {
    memset(p, 0, sizeof *p);
    if (tune) p->tune = *tune; else coop_pvp_tune_default(&p->tune);
}

void coop_pvp_prepare(CoopPvp *p, const CoopDuelTerms *base) {
    p->base = *base;
    p->base_ok = 1;
}

uint64_t coop_pvp_match_id(const CoopPvp *p, uint32_t epoch) { return ((p->serial + 1) << 32) | epoch; }

#ifdef __GNUC__
__attribute__((format(printf, 2, 3)))
#endif
static void note(CoopPvp *p, const char *fmt, ...) {
    if (p->note_n == COOP_PVP_NOTES) return;
    va_list args;
    va_start(args, fmt);
    vsnprintf(p->note[p->note_n++], COOP_PVP_NOTE, fmt, args);
    va_end(args);
}

static void queue(CoopPvp *p, const CoopDuelControl *m) {
    if (p->out_n == COOP_PVP_OUT) return;
    if (coop_duel_control_pack(p->out[p->out_n].bytes, COOP_DUEL_CONTROL_BYTES, m)) p->out_n++;
}

static void new_match_state(CoopPvp *p) {
    p->has = 1;
    p->sent_sequence = 0;
    p->cancel_sent = 0;
    p->best_valid = 0;
    p->note_any = 0;
}

static int begin_match(CoopPvp *p, uint64_t id, const CoopDuelContext *c, uint64_t now) {
    CoopDuelTerms t;
    if (!p->base_ok || !coop_duel_terms(&t, &p->base.rules, &p->base.arena, id, p->base.maker_key, p->base.member, p->base.session))
        return COOP_DUEL_TERMS;
    const int why = coop_duel_begin(&p->duel, &t, c, now);
    if (why) return why;
    p->serial = id >> 32;
    new_match_state(p);
    return COOP_DUEL_OK;
}

static int terminal(const CoopPvp *p) {
    return !p->has || p->duel.state == COOP_DUEL_OFF || p->duel.state == COOP_DUEL_FINISHED || p->duel.state == COOP_DUEL_INTERRUPTED;
}

int coop_pvp_ready(CoopPvp *p, const CoopDuelContext *c, uint64_t now) {
    if (!p || !c) return COOP_DUEL_DISABLED;
    int why;
    if (terminal(p)) {
        if ((why = begin_match(p, coop_pvp_match_id(p, p->base.rules.epoch), c, now))) return why;
    } else if (p->duel.state == COOP_DUEL_ROUND_END) {
        if ((why = coop_duel_next_round(&p->duel, c, now))) return why;
        p->sent_sequence = 0, p->best_valid = 0;
    } else if (p->duel.state != COOP_DUEL_PREVIEW) return COOP_DUEL_CONTEXT;
    CoopDuelControl m;
    if ((why = coop_duel_ready(&p->duel, c, p->duel.terms.digest, p->duel.terms.rules.epoch, now, &m))) return why;
    queue(p, &m);
    return COOP_DUEL_OK;
}

static void cancel_message(CoopPvp *p) {
    const CoopDuel *d = &p->duel;
    CoopDuelControl m = {.kind = COOP_DUEL_CANCEL, .epoch = d->terms.rules.epoch, .round = d->round, .duel = d->terms.id,
                         .session = d->terms.session[d->context.self]};
    memcpy(m.digest, d->terms.digest, 32);
    queue(p, &m);
    p->cancel_sent = 1;
}

void coop_pvp_cancel(CoopPvp *p, const CoopDuelContext *c, uint64_t now) {
    (void)c, (void)now;
    if (!p || terminal(p)) return;
    coop_duel_interrupt(&p->duel, COOP_DUEL_PEER);
    if (!p->cancel_sent) cancel_message(p);
}

int coop_pvp_push(CoopPvp *p, int from, uint64_t session, const uint8_t *bytes, size_t n) {
    if (!p || !bytes || n != COOP_DUEL_CONTROL_BYTES || from < 1 || from > COOP_MAX_MEMBERS || p->in_n == COOP_PVP_IN) return 0;
    p->in[p->in_n].from = from, p->in[p->in_n].session = session, p->in[p->in_n].rx_ms = 0;
    memcpy(p->in[p->in_n].bytes, bytes, n);
    p->in_n++;
    return 1;
}

/* Another game's Ready: the match it names is adopted when this game has none running and the terms digest it carries is
   exactly the signed terms' digest under that id. A running duel is never replaced; a stranger's message is dropped. */
static int adopt(CoopPvp *p, const CoopDuelControl *m, const CoopDuelContext *c, uint64_t now) {
    if (!p->base_ok || m->epoch != p->base.rules.epoch || m->round != 1 || (m->duel >> 32) <= p->serial) return COOP_DUEL_STALE;
    CoopDuelTerms t;
    if (!coop_duel_terms(&t, &p->base.rules, &p->base.arena, m->duel, p->base.maker_key, p->base.member, p->base.session) ||
        memcmp(t.digest, m->digest, 32)) return COOP_DUEL_STALE;
    const int was_ready = p->has && p->duel.state == COOP_DUEL_PREVIEW && p->duel.ready[c->self];
    const int why = begin_match(p, m->duel, c, now);
    if (why) return why;
    if (was_ready) {   /* this player had pressed Ready for the match this replaces: it stands for the adopted one */
        CoopDuelControl mine;
        if (!coop_duel_ready(&p->duel, c, p->duel.terms.digest, p->duel.terms.rules.epoch, now, &mine)) queue(p, &mine);
    }
    return COOP_DUEL_OK;
}

static int handle(CoopPvp *p, const CoopDuelContext *c, int from, uint64_t session, const CoopDuelControl *m, uint64_t now) {
    const unsigned peer = 1 - c->self;
    const int idle = !p->has || p->duel.state == COOP_DUEL_PREVIEW || p->duel.state == COOP_DUEL_ROUND_END || terminal(p);
    /* A Ready that opens a NEW match is judged against the room's CURRENT terms: the opponent may have come back under a new session (it left the room and
       joined again, or the relay gave it another) since the last match this game kept, and that record still names the old one, so the Ready was dropped as a
       stranger's and the game that pressed Ready second counted down alone. adopt() checks the digest under the new id, which covers both sessions. */
    const int opens = m->kind == COOP_DUEL_READY && idle && (m->duel >> 32) > p->serial;
    const CoopDuelTerms *bound = p->has && !opens ? &p->duel.terms : &p->base;
    if (!p->base_ok || c->self > 1 || from != bound->member[peer] || session != bound->session[peer] || m->session != session)
        return COOP_DUEL_PEER;
    /* This game's own capabilities (his placement included) must be whole before another game's Ready can begin a match or ready one:
       the engine demands every capability from the first ready flag on, so a Ready that arrived while this player was still being
       placed (the first real run: pvp2-c-01) interrupted both games and cancelled the other. It waits (drain holds it) for this
       player's own Ready, which places him. */
    if (m->kind == COOP_DUEL_READY && c->capabilities != COOP_DUEL_CAP_REQUIRED) return COOP_DUEL_CAPABILITY;
    if (m->kind == COOP_DUEL_READY) {
        if (opens) {
            const int why = adopt(p, m, c, now);
            if (why) return why;
        } else if (p->has && p->duel.state == COOP_DUEL_ROUND_END && m->duel == p->duel.terms.id && m->round == p->duel.round + 1) {
            const int why = coop_duel_next_round(&p->duel, c, now);
            if (why) return why;
            p->sent_sequence = 0, p->best_valid = 0;
        }
    }
    if (!p->has) return COOP_DUEL_STALE;
    if (m->kind == COOP_DUEL_CANCEL) p->cancel_sent = 1;   /* the other game stopped it: no echo */
    return coop_duel_receive(&p->duel, c, (unsigned)from, session, m, now);
}

static const char *kind_name(unsigned kind) {
    return kind == COOP_DUEL_READY ? "Ready" : kind == COOP_DUEL_STATUS ? "status" : kind == COOP_DUEL_CANCEL ? "cancel" : "unknown";
}

/* A control message that changed nothing says why: a duel that ignores the other game without a word is a defect of its own. At most
   one line a second; what it kept back is counted into the next line. */
static void dropped(CoopPvp *p, const CoopDuelContext *c, int from, const CoopDuelControl *m, int why, const char *how, uint64_t now) {
    if (p->drop_any && now - p->drop_ms < DROP_LOG_MS) { p->drop_more++; return; }
    char more[24] = "";
    if (p->drop_more) snprintf(more, sizeof more, " (+%u more)", p->drop_more);
    p->drop_any = 1, p->drop_ms = now, p->drop_more = 0;
    if (!m) note(p, "coop: duel: a message from member %d %s%s", from, how, more);
    else note(p, "coop: duel: a %s message from member %d (match %llu round %u) %s: %s%s", kind_name(m->kind), from,
              (unsigned long long)m->duel, m->round, how, coop_duel_reason(why, c->capabilities), more);
}

static void drain(CoopPvp *p, const CoopDuelContext *c, uint64_t now) {
    unsigned keep = 0;
    for (unsigned i = 0; i < p->in_n; i++) {
        CoopDuelControl m;
        const int first = !p->in[i].rx_ms;
        if (first) p->in[i].rx_ms = now;
        if (!coop_duel_control_parse(p->in[i].bytes, COOP_DUEL_CONTROL_BYTES, &m)) {
            dropped(p, c, p->in[i].from, NULL, 0, "is not a duel control message", now);
            continue;
        }
        const int why = handle(p, c, p->in[i].from, p->in[i].session, &m, now);
        /* a Ready that met a closed menu or an unfinished acceptance waits a little: the other game will not send it again */
        const int wait = m.kind == COOP_DUEL_READY && (why == COOP_DUEL_CONTEXT || why == COOP_DUEL_NOT_ACCEPTED || why == COOP_DUEL_DISABLED ||
                                                       (why == COOP_DUEL_CAPABILITY && c->capabilities != COOP_DUEL_CAP_REQUIRED));
        if (wait && now - p->in[i].rx_ms < HELD_MS) {
            if (first) dropped(p, c, p->in[i].from, &m, why, "is held for up to 10 s", now);
            if (keep != i) p->in[keep] = p->in[i];
            keep++;
        } else if (why != COOP_DUEL_OK) {
            dropped(p, c, p->in[i].from, &m, why, wait ? "was dropped after 10 s" : "was ignored", now);
        }
    }
    p->in_n = keep;
}

static const char *result_name(int why, const CoopPvpLocal *l) {
    switch (why) {
    case COOP_DUEL_OK: return "hit";
    case COOP_DUEL_MISS: return l->why ? l->why : "miss";
    case COOP_DUEL_GRACE: return "grace";
    case COOP_DUEL_REPLAY: return "replay";
    case COOP_DUEL_STALE: return "stale";
    case COOP_DUEL_CAPABILITY: return "capability";
    case COOP_DUEL_LIMIT: return "limit";
    case COOP_DUEL_TERMS: return "terms";
    default: return "refused";
    }
}

static void swing_note(CoopPvp *p, unsigned member, uint64_t id, const CoopPvpSwingState *st, const CoopPvpGeometry *g,
                       const char *result, unsigned native, unsigned amount, unsigned hearts) {
    note(p, "coop: duel: swing member %u id %llu node %s frame %.1f dist %.2f bearing %.0f dy %.2f result %s native %u amount %u self_hearts %u",
         member, (unsigned long long)id, p->swing.node[0] ? p->swing.node : "CutS", st->frame, g->dist, g->facing_err_deg, g->dy, result, native,
         amount, hearts);
}

static void run_swings(CoopPvp *p, const CoopDuelContext *c, const CoopPvpFrame *f) {
    CoopDuel *d = &p->duel;
    if (!f->peer_valid || c->self > 1) return;
    const unsigned self = c->self, peer = 1 - self, member = d->terms.member[peer];
    const CoopPvpSwingState st = coop_pvp_swing_update(&p->swing, &f->local.peer, &p->tune);
    if (st.started) {
        p->best_valid = 0;
        p->swing.started_ms = f->now_ms;
        if (d->state != COOP_DUEL_ACTIVE) p->swing.resolved = 1;   /* a swing begun before the fight (or after the round began settling) is nobody's hit */
    }
    /* A swing that this game saw begin while the round was still live is judged in Finishing round too, as the engine's 500 ms collection barrier intends for hits
       observed before the settle began: on a clean link the other game's death can arrive before the in-window frames of a swing that was under way (hold n1). The
       attack is stamped with the moment the swing was first seen, which the engine checks against the settle and the 250 ms age. */
    const int settling = d->state == COOP_DUEL_SETTLING && p->swing.started_ms && p->swing.started_ms <= d->settle_ms;
    CoopPvpLocal l = f->local;
    l.tune = p->tune;
    if (st.in_window && !p->swing.resolved && (d->state == COOP_DUEL_ACTIVE || settling) && d->hp[self]) {
        coop_pvp_geometry(&p->tune, (l.peer.flags & COOP_POS_ADULT) != 0, l.peer.pos, l.peer.yaw, l.self_pos, l.self_yaw, &l.geo);
        if (!p->best_valid || l.geo.dist < p->best.dist) p->best = l.geo, p->best_valid = 1;
        if (l.geo.in_reach && l.geo.in_cone && l.geo.in_height) {
            const CoopDuelAttack a = {.duel = d->terms.id, .session = d->terms.session[peer], .attack = st.id, .observed_ms = settling ? p->swing.started_ms : f->now_ms,
                                      .epoch = d->terms.rules.epoch, .round = d->round, .from = (unsigned)member};
            const unsigned before = d->hp[self];
            const int why = coop_duel_hit(d, c, &a, f->now_ms, coop_pvp_observe, &l);
            p->swing.resolved = 1;
            swing_note(p, member, st.id, &st, &l.geo, result_name(why, &l), l.native_units, before - d->hp[self], d->hp[self]);
            return;
        }
    }
    if (!p->swing.resolved && p->swing.id && (st.passed || st.ended || (!st.in_window && st.frame > p->tune.window_hi))) {
        p->swing.resolved = 1;
        const CoopPvpGeometry *g = p->best_valid ? &p->best : &l.geo;
        const char *why = !p->best_valid ? "window" : !g->in_reach ? "range" : !g->in_cone ? "facing" : !g->in_height ? "height" : "window";
        swing_note(p, member, st.id, &st, g, why, 0, 0, d->hp[self]);
    }
}

static void announce(CoopPvp *p, const CoopDuelContext *c, uint64_t now) {
    CoopDuel *d = &p->duel;
    if ((d->state == COOP_DUEL_ACTIVE || d->state == COOP_DUEL_SETTLING || d->state == COOP_DUEL_ROUND_END ||
         d->state == COOP_DUEL_FINISHED) && d->sequence != p->sent_sequence) {
        CoopDuelControl m;
        if (coop_duel_status(d, &m)) { queue(p, &m); p->sent_sequence = d->sequence; }
    }
    if (d->state == COOP_DUEL_INTERRUPTED && !p->cancel_sent) cancel_message(p);
    const unsigned key[10] = {d->state, d->round, d->score[0], d->score[1], d->hp[0], d->hp[1], d->ready[0], d->ready[1],
                              (unsigned)d->reason, (unsigned)d->terms.id};
    if (p->note_any && !memcmp(key, p->note_key, sizeof key) && !(d->state == COOP_DUEL_ACTIVE && now - p->note_ms >= 1000)) return;
    memcpy(p->note_key, key, sizeof key), p->note_any = 1, p->note_ms = now;
    const unsigned s = d->state <= COOP_DUEL_INTERRUPTED ? d->state : COOP_DUEL_INTERRUPTED;
    note(p, "coop: duel: state %s match %llu round %u score %u-%u hearts %u/%u self %u ready %u%u reason %s", state_name[s],
         (unsigned long long)d->terms.id, d->round, d->score[0], d->score[1], d->hp[0], d->hp[1], c->self, d->ready[0], d->ready[1],
         s == COOP_DUEL_INTERRUPTED || d->reason ? coop_duel_reason(d->reason, c->capabilities) : "none");
}

void coop_pvp_frame(CoopPvp *p, const CoopDuelContext *c, const CoopPvpFrame *f) {
    if (!p || !c || !f) return;
    drain(p, c, f->now_ms);
    if (!p->has) return;
    if (p->duel.state != COOP_DUEL_FINISHED) coop_duel_update(&p->duel, c, f->now_ms);   /* a result is not re-proven */
    run_swings(p, c, f);
    announce(p, c, f->now_ms);
}

unsigned coop_pvp_take_out(CoopPvp *p, CoopPvpMsg *out, unsigned cap) {
    unsigned n = p->out_n < cap ? p->out_n : cap;
    memcpy(out, p->out, n * sizeof *out);
    memmove(p->out, p->out + n, (p->out_n - n) * sizeof *out);
    p->out_n -= n;
    return n;
}

unsigned coop_pvp_take_notes(CoopPvp *p, char (*out)[COOP_PVP_NOTE], unsigned cap) {
    unsigned n = p->note_n < cap ? p->note_n : cap;
    memcpy(out, p->note, (size_t)n * COOP_PVP_NOTE);
    memmove(p->note, p->note + n, (size_t)(p->note_n - n) * COOP_PVP_NOTE);
    p->note_n -= n;
    return n;
}

void coop_pvp_hud(const CoopPvp *p, char *out, size_t cap) {
    if (!out || !cap) return;
    if (!p || !p->has) { snprintf(out, cap, "Duel: not started"); return; }
    const CoopDuel *d = &p->duel;
    const unsigned me = d->context.self > 1 ? 0 : d->context.self, them = 1 - me;
    const unsigned s = d->state <= COOP_DUEL_INTERRUPTED ? d->state : COOP_DUEL_INTERRUPTED;
    snprintf(out, cap, "%s | round %u (best of %u) | hearts: you %u.%02u, them %u.%02u | score %u-%u (you first)", state_name[s], d->round,
             d->terms.rounds, d->hp[me] / 4, d->hp[me] % 4 * 25, d->hp[them] / 4, d->hp[them] % 4 * 25, d->score[me], d->score[them]);
}
