/* ---- display-model placeholders (longshot): included by control.c after control_aim.inc.
   {"cmd":"placeholders","op":"set","map":"<Sequence_CurrentBanc>","spots":"Enemy_Moblin x y z yawdeg\n...","on":true}: the spots a
   client has put an enemy marker at (at most PH_MAX; kind = the actor pack's name, the yaw in degrees as the radar marks', forward
   (sin, cos)); op "on" / "off"; op "options" (range, cap); op "clear" (no spots); op "get" (or none): the state; op "check": one
   look at the game now (is each model there, alive, drawn, at its spot; which other display actors are in the scene); op "sweep": ask
   the game to delete every display actor in the scene that the worker does not hold.
   While on, a worker (every 0.5 s, in play only) keeps one `<KIND>_Dictionary` actor, the game's static display copy of the enemy's
   model (no AI, no life component, Link walks through it), at each spot within `range` of Link (default 25 m, at most `cap` at once,
   default 8, nearest first, at most PH_STEP made a round), made by spawnat at the spot's place and yaw, and takes it away again when
   the spot goes, moves, the range is left by more than PH_HYST, or placeholders go off. A new map drops the worker's list (the
   game removes them with the map) and makes them again for the spots of that map.
   REMOVAL (rewritten 23 Nov, the request completed 24 Nov): every model is tracked by its address from the moment it is made until it
   is CONFIRMED gone. To remove one the worker sends the host's `phsync` verb a kill request: the game's own delete request as its kill
   paths make it (flag 0x10000 at actor +0x30 AND the actor on the actor system's request list, whose worker takes it through state 7
   to 11 and out of the lists; hos_main.c oot_ph_request_kill) and the model is hidden at once. The model is then "removing": it
   still counts toward the cap, matches no spot, and is probed every round (one list walk for all of them) until the slot no longer
   holds an actor or holds another one, twice in a row (placeholders.h ph_apply), or until the slot holds the next model we make. If it
   is still there 5 s after the request, whatever the game says (it was sent again at 2 s), it "did not go" (logged) and is "stuck":
   the request is taken back (the flag cleared, so no half-made destroy waits for the map's unload), it is held hidden and below the
   world (the old banish, dropped when the slot holds a new actor), and it no longer counts toward the cap or blocks its spot.
   A model that is listed no more for 8 s though nobody asked is asked to go too, and made again. Nothing is ever "let go" while it
   may still be in the scene. Any other display actor in the scene (made by `spawn`, or lost track of) is an "orphan": counted, drawn
   ones count toward the cap, listed by get/check, removed by `sweep`.
   NEVER IN ANOTHER MAP (25 Nov): the map is read again right before each spawn, the spawnat request carries the spot's map (map=NAME) and
   the host refuses it when the game is elsewhere (same game-thread call as the spawn); a map change in the middle of a make asks the
   model to go at once, and for 10 s after one (or after a make not seen in 3 s) any `*_Dictionary` not ours is asked to go at once. Read from the code, not run.
   A kind whose actor does not appear in 3 s is skipped for 8 s, one the game refuses for 60 s (listed as failed). The pure decisions
   are host/placeholders.h; the verbs used are linkpose (Link's map and place), spawnat and spawncheck (an actor with no life
   component is found in the game's own actor list: hos_main.c oot_spawn_walk_find) and phsync (hos_main.c oot_ph_run). The worker
   holds spawn_busy while it spawns, so a `spawn` command asks again later. The data side (list, hide, ban) was seen in games; the
   kill request (with the request list) is read from the game's code and not yet run. ---- */
#include "placeholders.h"
#define PH_FAIL_MS 60000
#define PH_SEEN_FAIL_MS 8000
size_t hos_oot_ph_text(char *out, size_t cap);
static struct {
    ctl_mutex mu, sync;
    int on, started, cap, nspots, skipped, nents, nfail, sweep, nunban;
    float range, link[3];
    char map[80], ent_map[80], link_map[80], last[200];
    PhSpot spots[PH_MAX];
    PhEnt ents[PH_MAX];
    uint64_t unban[16];
    struct { char kind[PH_KIND]; int64_t until; } fail[16];
    unsigned made, removed, requested, stuck, failed, map_changes, ticks, probes, strays, refused_map;
    int in_game, drawn_game, orphans, orphans_drawn;
    float walk_us;
    int64_t tick_ns, sweep_ms, stray_until;
    float tick_ms;
} ph = {.mu = CTL_MUTEX_INIT, .sync = CTL_MUTEX_INIT, .range = 25.0f, .cap = 8};

static void ph_norm(char *s) {
    for (; *s; s++)
        if (*s == ' ') *s = '_';
}
static int64_t ph_ms(void) {
    return ctl_now_ns() / 1000000;
}
static void ph_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void ph_say(const char *fmt, ...) {
    char t[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    ctl_lock(&ph.mu);
    snprintf(ph.last, sizeof ph.last, "%s", t);
    ctl_unlock(&ph.mu);
    ctl_log("placeholders: %s", t);
}
static int ph_blocked(const char *kind, int64_t now) {   /* (the mutex is held) */
    for (int i = 0; i < ph.nfail; i++)
        if (!strcmp(ph.fail[i].kind, kind) && ph.fail[i].until > now) return 1;
    return 0;
}
static void ph_block(const char *kind, int64_t ms) {
    ctl_lock(&ph.mu);
    int at = -1;
    for (int i = 0; i < ph.nfail && at < 0; i++)
        if (!strcmp(ph.fail[i].kind, kind)) at = i;
    if (at < 0 && ph.nfail < 16) at = ph.nfail++;
    if (at < 0) at = 0;
    snprintf(ph.fail[at].kind, sizeof ph.fail[at].kind, "%s", kind);
    ph.fail[at].until = ctl_now_ns() + ms * 1000000LL;
    ph.failed++;
    ctl_unlock(&ph.mu);
}
/* one phsync call (the game thread does it at Link's next update): the requests in rq (n up to PH_REQ), the answer parsed into *out.
   1 taken, 0 not (err says why). One caller at a time (the answer is in the host's side buffer). */
static int ph_sync(const PhReq *rq, int n, PhReply *out, char *err, size_t ecap) {
    char arg[1400], msg[200] = "", text[8192];
    err[0] = 0;
    if (!G.game->extra) return snprintf(err, ecap, "this game has no actor list"), 0;
    if (!ph_req_text(arg, sizeof arg, rq, n)) return snprintf(err, ecap, "request text too long"), 0;
    ctl_lock(&ph.sync);
    const int ok = G.game->extra("phsync", arg, 0, msg, sizeof msg);
    if (ok) hos_oot_ph_text(text, sizeof text);
    ctl_unlock(&ph.sync);
    if (!ok) return snprintf(err, ecap, "%s", msg[0] ? msg : "not taken"), 0;
    if (!ph_reply_parse(text, out)) ctl_log("placeholders: %d line(s) of the host's answer were not understood", out->lines_bad);
    return 1;
}
static const PhRes *ph_find(const PhReply *r, uint64_t id) {
    for (int i = 0; i < r->ne; i++)
        if (r->e[i].id == id) return &r->e[i];
    return NULL;
}
static int ph_going_state(int state) {
    return state >= 7 && state <= 11;
}
/* probe every model in ents (chunks of PH_REQ; the first chunk also carries the forget requests in fg) and fill res / have for each, and
   the other display actors (not any of ents) into oth. 1 when every chunk was taken */
static int ph_probe(const PhEnt *ents, int ne, const uint64_t *fg, int nfg, PhRes *res, int *have, PhOther *oth, int *noth, int *total, int *drawn, float *walk_us, char *err, size_t ecap) {
    static PhReply rep;
    *noth = 0, *total = 0, *drawn = 0, *walk_us = 0;
    for (int i = 0; i < ne; i++) have[i] = 0;
    for (int from = 0; from < ne || from == 0; from += PH_REQ) {
        PhReq rq[PH_REQ];
        int nr = 0;
        for (int i = from; i < ne && nr < PH_REQ; i++) {
            rq[nr].op = 'p', rq[nr].addr = ents[i].actor, rq[nr].x = ents[i].s.p[0], rq[nr].z = ents[i].s.p[2];
            snprintf(rq[nr].name, sizeof rq[nr].name, "%s", ents[i].name[0] ? ents[i].name : "?");
            nr++;
        }
        for (int i = 0; from == 0 && i < nfg && nr < PH_REQ; i++) {
            rq[nr].op = 'g', rq[nr].addr = fg[i], rq[nr].x = 0, rq[nr].z = 0;
            snprintf(rq[nr].name, sizeof rq[nr].name, "?");
            nr++;
        }
        if (!ph_sync(rq, nr, &rep, err, ecap)) return 0;
        for (int i = from; i < ne && i < from + PH_REQ; i++) {
            const PhRes *r = ph_find(&rep, ents[i].actor);
            if (r) res[i] = *r, have[i] = 1;
        }
        *total = rep.total, *drawn = rep.drawn, *walk_us = rep.walk_us;
        for (int k = 0; k < rep.no; k++) {
            int mine = 0, dup = 0;
            for (int i = 0; i < ne; i++) mine |= ents[i].actor == rep.o[k].id;
            for (int j = 0; j < *noth; j++) dup |= oth[j].id == rep.o[k].id;
            if (!mine && !dup && *noth < PH_OTHERS) oth[(*noth)++] = rep.o[k];
        }
        if (ne <= PH_REQ) break;
    }
    return 1;
}
/* one display actor: 1 made (its address in *id), 0 not made (*block_ms the time to skip this kind, 0 none), -1 busy */
static int ph_make(const PhSpot *s, const char *map, uint64_t *id, char *aname, size_t acap, int64_t *block_ms, int *wrong_map) {
    char pack[64], arg[200], msg[200] = "";
    *block_ms = 0, *wrong_map = 0;
    if (!ph_pack(s->kind, pack, sizeof pack)) return *block_ms = PH_FAIL_MS, ph_say("%s: no display model for this kind (not an Enemy_ pack)", s->kind), 0;
    if (!__sync_bool_compare_and_swap(&spawn_busy, 0, 1)) return -1;
    int r = 0;
    if (!ph_spawn_text(arg, sizeof arg, pack, s->p, s->yaw, map)) {
        __atomic_store_n(&spawn_busy, 0, __ATOMIC_RELEASE);
        return ph_say("%s: spawn request too long (map name?)", pack), 0;
    }
    if (!G.game->extra("spawnat", arg, 0, msg, sizeof msg)) {
        *block_ms = strstr(msg, "refused by the game") != NULL ? PH_FAIL_MS : 0;
        *wrong_map = strstr(msg, "wrong map") != NULL;   /* (the game is not in the spot's map: this round's makes are dropped) */
        ph_say("%s: spawn not taken: %s", pack, msg[0] ? msg : "?");
    } else if (strstr(msg, "already there id=0x")) {   /* (a model is already at the spot: it is adopted unless we hold it already, no second one) */
        *id = strtoull(strstr(msg, "id=0x") + 3, NULL, 16);
        r = *id != 0;
        snprintf(aname, acap, "%s", pack);
        if (r) ph_say("%s at %.1f %.1f %.1f: %s", pack, s->p[0], s->p[1], s->p[2], msg);
    } else {
        const int64_t until = ctl_now_ns() + 3000000000LL;
        for (;;) {
            ctl_sleep_ms(150);
            char seen[200] = "";
            if (G.game->extra("spawncheck", "", 0, seen, sizeof seen)) {
                const char *at = strstr(seen, "id=0x");
                *id = at ? strtoull(at + 3, NULL, 16) : 0;
                r = *id != 0;
                const char *nm = strstr(seen, "named ");   /* (found by its place: the name it has) */
                snprintf(aname, acap, "%s", pack);
                if (nm) sscanf(nm + 6, "%47[A-Za-z0-9_]", aname);
                if (r) ph_say("%s at %.1f %.1f %.1f: %s", pack, s->p[0], s->p[1], s->p[2], seen);
                break;
            }
            if (ctl_now_ns() > until) {
                *block_ms = PH_SEEN_FAIL_MS;
                *wrong_map = -1;   /* (it may still appear, late: a watch for strays is started) */
                ph_say("%s: not seen within 3 s (no pack in this map?)", pack);
                break;
            }
        }
    }
    __atomic_store_n(&spawn_busy, 0, __ATOMIC_RELEASE);
    return r;
}
static void ph_commit(const PhEnt *ents, int ne) {
    ctl_lock(&ph.mu);
    memcpy(ph.ents, ents, sizeof(PhEnt) * (size_t)ne);
    ph.nents = ne;
    ctl_unlock(&ph.mu);
}
static void ph_tick(void) {
    static PhSpot spots[PH_MAX];
    static PhEnt ents[PH_MAX];
    static PhRes res[PH_MAX];
    static int have[PH_MAX];
    static PhOther oth[PH_OTHERS];
    static PhPlan plan;
    ctl_lock(&ph.mu);
    const int on = ph.on, cap = ph.cap, want_n = ph.nspots, held = ph.nents, sweep = ph.sweep;
    const int64_t sweep_ms = ph.sweep_ms;
    const float range = ph.range;
    char want_map[80];
    snprintf(want_map, sizeof want_map, "%s", ph.map);
    memcpy(spots, ph.spots, sizeof(PhSpot) * (size_t)want_n);
    ctl_unlock(&ph.mu);
    if ((!on && !held && !sweep) || !G.game->extra || G.state != S_PLAY) return;
    char msg[200] = "", map[80] = "", err[200];
    float lp[3] = {0};
    if (!G.game->extra("linkpose", "", 0, msg, sizeof msg) || sscanf(msg, "%79s %f %f %f", map, &lp[0], &lp[1], &lp[2]) != 4) return;
    ph_norm(map);
    ph_norm(want_map);
    const int64_t t0 = ctl_now_ns(), now = ph_ms();
    uint64_t fg[16];
    int nfg = 0;
    ctl_lock(&ph.mu);
    snprintf(ph.link_map, sizeof ph.link_map, "%s", map);
    memcpy(ph.link, lp, sizeof lp);
    if (strcmp(map, ph.ent_map)) {   /* (a new map: the game took the old one's actors with it, and its holds) */
        if (ph.nents) ph.removed += (unsigned)ph.nents;
        ph.nents = 0, ph.nunban = 0;
        ph.map_changes++;
        snprintf(ph.ent_map, sizeof ph.ent_map, "%s", map);
    }
    const int n = on && !strcmp(want_map, map) ? want_n : 0;
    for (int i = 0; i < n; i++) spots[i].skip = ph_blocked(spots[i].kind, t0);
    int ne = ph.nents;
    memcpy(ents, ph.ents, sizeof(PhEnt) * (size_t)ne);
    nfg = ph.nunban;
    memcpy(fg, ph.unban, sizeof(uint64_t) * (size_t)nfg);
    ph.nunban = 0;
    ctl_unlock(&ph.mu);

    /* 1. look at every model we hold, in one list walk: what became of each, and the other display actors of the scene */
    int total = 0, drawn_game = 0, noth = 0;
    float walk_us = 0;
    if (!ph_probe(ents, ne, fg, nfg, res, have, oth, &noth, &total, &drawn_game, &walk_us, err, sizeof err)) {
        ctl_lock(&ph.mu);   /* (not taken: the forget requests are kept for the next round) */
        for (int i = 0; i < nfg && ph.nunban < 16; i++) ph.unban[ph.nunban++] = fg[i];
        ctl_unlock(&ph.mu);
        return;
    }
    int dropped[PH_MAX] = {0};
    PhReq hold[PH_REQ];
    int nhold = 0, hidx[PH_REQ];
    for (int i = 0; i < ne; i++) {
        if (!have[i]) continue;
        const int act = ph_apply(&ents[i], &res[i], now);
        if (act == PH_ACT_DROP) {
            dropped[i] = 1;
            ctl_log("placeholders: confirmed gone %s %#llx (%s%s)", ents[i].name, (unsigned long long)ents[i].actor, ph_st_name(res[i].st),
                    ents[i].removing ? ", asked to go" : ", not asked: the game took it");
            if (ents[i].stuck) {
                ctl_lock(&ph.mu);
                if (ph.nunban < 16) ph.unban[ph.nunban++] = ents[i].actor;
                ctl_unlock(&ph.mu);
            }
        } else if (act == PH_ACT_HOLD && nhold >= PH_REQ) ents[i].stuck = 0;   /* (no room in this call: next round) */
        else if (act == PH_ACT_HOLD) {
            hold[nhold].op = 'h', hold[nhold].addr = ents[i].actor, hold[nhold].x = ents[i].s.p[0], hold[nhold].z = ents[i].s.p[2];
            snprintf(hold[nhold].name, sizeof hold[nhold].name, "%s", ents[i].name);
            hidx[nhold++] = i;
            ctl_log("placeholders: did not go: %s %#llx is still there %d s after the delete request (%s, state %d, flags %#x): the request is taken back and it is "
                    "held hidden below the world instead; it no longer counts toward the cap", ents[i].name, (unsigned long long)ents[i].actor, PH_STUCK_MS / 1000,
                    ph_st_name(res[i].st), res[i].state, ents[i].flags);
        }
    }
    if (nhold) {
        static PhReply hrep;
        if (ph_sync(hold, nhold, &hrep, err, sizeof err)) {
            ctl_lock(&ph.mu);
            ph.stuck += (unsigned)nhold;
            ctl_unlock(&ph.mu);
        } else
            for (int k = 0; k < nhold; k++) ents[hidx[k]].stuck = 0;   /* (not taken: asked again next round) */
    }
    int keep = 0, gone_now = 0;
    for (int i = 0; i < ne; i++) {
        if (dropped[i]) {
            gone_now++;
            continue;
        }
        ents[keep++] = ents[i];
    }
    ne = keep;
    int outside = 0, orphan_going = 0;
    for (int k = 0; k < noth; k++) {
        const int going = ph_going_state(oth[k].state);
        outside += !going && oth[k].hidden != 1 && oth[k].p[1] > -1000.0f;
        orphan_going += going;
    }
    ctl_lock(&ph.mu);
    ph.removed += (unsigned)gone_now;
    ph.in_game = total, ph.drawn_game = drawn_game, ph.orphans = noth, ph.orphans_drawn = outside, ph.walk_us = walk_us, ph.probes++;
    ctl_unlock(&ph.mu);
    ph_commit(ents, ne);
    if (sweep) {   /* (the explicit sweep: ask the game to delete every display actor we do not hold; it stays on until none is left alive) */
        PhReq kr[PH_REQ];
        int nk = 0;
        for (int k = 0; k < noth && nk < PH_REQ; k++) {
            if (ph_going_state(oth[k].state)) continue;
            kr[nk].op = 'k', kr[nk].addr = oth[k].id, kr[nk].x = oth[k].p[0], kr[nk].z = oth[k].p[2];
            snprintf(kr[nk].name, sizeof kr[nk].name, "%s", oth[k].name);
            nk++;
        }
        static PhReply srep;
        if (nk && now - sweep_ms > 10000) {   /* (the sweep times out: these did not go) */
            ctl_lock(&ph.mu);
            ph.sweep = 0, ph.stuck += (unsigned)nk;
            ctl_unlock(&ph.mu);
            ph_say("sweep: did not go: %d display actor(s) still there 10 s after the delete request (first %s %#llx)", nk, kr[0].name, (unsigned long long)kr[0].addr);
        } else if (nk && ph_sync(kr, nk, &srep, err, sizeof err)) {
            unsigned asked = 0;
            for (int k = 0; k < srep.ne; k++) asked += srep.e[k].st == PH_ST_KILLED;
            ctl_lock(&ph.mu);
            ph.requested += asked;
            ctl_unlock(&ph.mu);
            ph_say("sweep: asked the game to delete %u of %d other display actor(s)", asked, noth);
        } else if (!nk) {
            ctl_lock(&ph.mu);
            ph.sweep = 0;
            ctl_unlock(&ph.mu);
            ph_say("sweep: no other display actor is left alive in the scene (%d going)", orphan_going);
        }
    }

    if (!sweep && now < __atomic_load_n(&ph.stray_until, __ATOMIC_ACQUIRE)) {   /* (the stray watch: a display actor that appears while no spot of ours holds it is
                                                                                    deleted at once, not left for a manual sweep) */
        PhReq tr[PH_REQ];
        int nt = 0;
        for (int k = 0; k < noth && nt < PH_REQ; k++) {
            if (ph_going_state(oth[k].state) || !ph_is_display_name(oth[k].name)) continue;
            tr[nt].op = 'k', tr[nt].addr = oth[k].id, tr[nt].x = oth[k].p[0], tr[nt].z = oth[k].p[2];
            snprintf(tr[nt].name, sizeof tr[nt].name, "%s", oth[k].name);
            nt++;
        }
        static PhReply trep;
        if (nt && ph_sync(tr, nt, &trep, err, sizeof err)) {
            ctl_lock(&ph.mu);
            ph.strays += (unsigned)nt, ph.requested += (unsigned)nt;
            ctl_unlock(&ph.mu);
            ph_say("stray: %d display actor(s) not ours appeared right after a map change or a lost make (first %s %#llx at %.1f %.1f): asked to go at once", nt, tr[0].name,
                   (unsigned long long)tr[0].addr, (double)tr[0].x, (double)tr[0].z);
        }
    }

    /* 2. what to do: remove the models whose spot is gone, moved or far; make the ones that are missing (the cap counts the ones being removed) */
    ph_plan(spots, n, ents, ne, lp, range, cap, outside, &plan);
    PhReq kq[PH_REQ];
    int nk = 0, kidx[PH_REQ];
    for (int k = 0; k < plan.nkill && nk < PH_REQ; k++) {
        const PhEnt *e = &ents[plan.kill[k]];
        kq[nk].op = 'k', kq[nk].addr = e->actor, kq[nk].x = e->s.p[0], kq[nk].z = e->s.p[2];
        snprintf(kq[nk].name, sizeof kq[nk].name, "%s", e->name[0] ? e->name : "?");
        kidx[nk++] = plan.kill[k];
    }
    if (nk) {
        static PhReply krep;
        if (!ph_sync(kq, nk, &krep, err, sizeof err)) ph_say("remove: not taken: %s", err);
        else {
            for (int k = 0; k < nk; k++) {
                PhEnt *e = &ents[kidx[k]];
                const PhRes *r = ph_find(&krep, e->actor);
                if (!r) continue;
                const int was = e->removing;
                if (!e->removing) e->removing = 1, e->kill_ms = ph_ms();   /* (asked: from now it times out after PH_STUCK_MS whatever the answer) */
                if (ph_apply(e, r, ph_ms()) == PH_ACT_HOLD) e->stuck = 0;   /* (a gone or other answer counts as the first of two looks; a timeout is acted on by the next probe) */
                if (r->st == PH_ST_KILLED) {
                    ctl_lock(&ph.mu);
                    ph.requested++;
                    ctl_unlock(&ph.mu);
                }
                e->resend = 0;
                ctl_log("placeholders: remove %s %#llx at %.1f %.1f %.1f: %s%s", e->name, (unsigned long long)e->actor, e->s.p[0], e->s.p[1], e->s.p[2], ph_st_name(r->st),
                        was ? " (asked again)" : "");
                ctl_lock(&ph.mu);
                snprintf(ph.last, sizeof ph.last, "remove %s %#llx: %s", e->name, (unsigned long long)e->actor, ph_st_name(r->st));
                ctl_unlock(&ph.mu);
            }
            ph_commit(ents, ne);
        }
    }
    for (int k = 0; k < plan.nspawn; k++) {
        uint64_t id = 0;
        int64_t block_ms = 0;
        char aname[PH_KIND + 16] = "";
        const PhSpot *s = &spots[plan.spawn[k]];
        char cur[80] = "", cmsg[200] = "";
        float cp[3];
        /* (25 Nov) the map is read again right before each spawn, and the request carries it: the host refuses a spawn in any other map, in
           the same game-thread call. State must be play (not a load) too. Whatever is in flight after a map change is dropped. */
        if (G.state != S_PLAY || !G.game->extra("linkpose", "", 0, cmsg, sizeof cmsg) || sscanf(cmsg, "%79s %f %f %f", cur, &cp[0], &cp[1], &cp[2]) != 4) break;
        ph_norm(cur);
        if (strcmp(cur, map)) {
            ph_say("map changed to %s during the round (it began in %s): no model made, the rest of the round dropped", cur, map);
            break;
        }
        int wrong = 0;
        const int r = ph_make(s, map, &id, aname, sizeof aname, &block_ms, &wrong);
        if (r < 0) break;
        if (wrong == 1) {   /* (the host refused: the map is not the spot's) */
            ctl_lock(&ph.mu);
            ph.refused_map++;
            ctl_unlock(&ph.mu);
            break;
        }
        if (wrong == -1) {   /* (not seen in 3 s: a late actor, maybe in a map we have left, is deleted at once if it shows up in the next 10 s) */
            ctl_lock(&ph.mu);
            ph.stray_until = ph_ms() + 10000;
            ctl_unlock(&ph.mu);
        }
        if (block_ms) ph_block(s->kind, block_ms);
        if (!r) continue;
        char after[80] = "", amsg[200] = "";
        if (G.game->extra("linkpose", "", 0, amsg, sizeof amsg) && sscanf(amsg, "%79s", after) == 1) ph_norm(after);
        if (after[0] && strcmp(after, map)) {   /* (the map changed while it was being made: the model is in the wrong map: asked to go at once, not held) */
            PhReq sr[1];
            sr[0].op = 'k', sr[0].addr = id, sr[0].x = s->p[0], sr[0].z = s->p[2];
            snprintf(sr[0].name, sizeof sr[0].name, "%s", aname);
            static PhReply stray_rep;
            const int sent = ph_sync(sr, 1, &stray_rep, err, sizeof err);
            ctl_lock(&ph.mu);
            ph.strays++, ph.stray_until = ph_ms() + 10000;
            ctl_unlock(&ph.mu);
            ph_say("stray: %s %#llx was made as the game changed from %s to %s: %s", aname, (unsigned long long)id, map, after, sent ? "asked to go at once" : "delete not taken, the stray watch will ask");
            break;
        }
        int dup = 0;
        for (int i = 0; i < ne; i++) {
            if (ents[i].actor != id) continue;
            if (!ents[i].removing) {
                dup = 1;
                continue;
            }
            /* (the slot of a model being removed (or stuck) holds the model just made: the old one is gone, and its entry with it) */
            ctl_log("placeholders: confirmed gone %s %#llx (its slot holds the new %s)", ents[i].name, (unsigned long long)ents[i].actor, aname);
            ents[i] = ents[--ne];
            i--;
            ctl_lock(&ph.mu);
            ph.removed++;
            ctl_unlock(&ph.mu);
        }
        if (dup) {   /* (the game reported an actor we already hold at this spot: it is not ours to adopt twice) */
            ph_say("%s %#llx at %.1f %.1f %.1f is held already: not adopted again", aname, (unsigned long long)id, s->p[0], s->p[1], s->p[2]);
            ph_commit(ents, ne);
            continue;
        }
        if (ne < PH_MAX) {
            memset(&ents[ne], 0, sizeof ents[ne]);
            ents[ne].s = *s, ents[ne].actor = id, ents[ne].born_ms = ph_ms(), ents[ne].st = PH_ST_LISTED, ents[ne].state = 4;
            snprintf(ents[ne].name, sizeof ents[ne].name, "%s", aname);
            ne++;
            ctl_lock(&ph.mu);
            ph.made++;
            ctl_unlock(&ph.mu);
            ph_commit(ents, ne);
        }
    }
    ctl_lock(&ph.mu);
    ph.ticks++;
    ph.tick_ns = ctl_now_ns();
    ph.tick_ms = (float)((ph.tick_ns - t0) / 1000) / 1000.0f;
    ctl_unlock(&ph.mu);
}
static void ph_main(void) {
    for (;;) {
        ctl_sleep_ms(500);
        ph_tick();
    }
}
static void ph_start(void) {
    if (!__sync_bool_compare_and_swap(&ph.started, 0, 1)) return;
    if (!ctl_worker(ph_main)) __atomic_store_n(&ph.started, 0, __ATOMIC_RELEASE);
}
static const char *ph_phase(const PhEnt *e) {
    return e->stuck ? "stuck" : e->removing ? "removing" : "held";
}
/* a model's row: kind, id, spot, the last probe's reading (the mutex is held) */
static void ph_row(Buf *b, const PhEnt *e, int64_t now) {
    buf_puts(b, "{\"kind\":");
    buf_str(b, e->s.kind);
    buf_printf(b, ",\"id\":\"%#llx\",\"x\":%.3f,\"y\":%.3f,\"z\":%.3f,\"yaw\":%.2f,\"phase\":\"%s\",\"st\":\"%s\",\"state\":%d,\"flags\":\"%#x\",\"hidden\":%d,\"now_y\":%.3f,\"age_ms\":%lld",
               (unsigned long long)e->actor, e->s.p[0], e->s.p[1], e->s.p[2], e->s.yaw, ph_phase(e), ph_st_name(e->st), e->state, e->flags, e->hidden, e->y, (long long)(now - e->born_ms));
    if (e->removing) buf_printf(b, ",\"asked_ms_ago\":%lld", (long long)(now - e->kill_ms));
    buf_puts(b, "}");
}
/* op check: one probe now of every model held, read-only (the worker's list is not changed) */
static void ph_check(Buf *b) {
    static PhEnt ents[PH_MAX];
    static PhRes res[PH_MAX];
    static int have[PH_MAX];
    static PhOther oth[PH_OTHERS];
    char err[200];
    ctl_lock(&ph.mu);
    const int ne = ph.nents, cap = ph.cap;
    memcpy(ents, ph.ents, sizeof(PhEnt) * (size_t)ne);
    ctl_unlock(&ph.mu);
    int total = 0, drawn = 0, noth = 0;
    float walk_us = 0;
    if (!ph_probe(ents, ne, NULL, 0, res, have, oth, &noth, &total, &drawn, &walk_us, err, sizeof err)) {
        buf_puts(b, ",\"check\":{\"ok\":false,\"error\":");
        buf_str(b, err);
        buf_puts(b, "}");
        return;
    }
    int ok = 1, nheld = 0, nremoving = 0, nothers_drawn = 0;
    buf_puts(b, ",\"check\":{\"models\":[");
    for (int i = 0; i < ne; i++) {
        const PhRes *r = have[i] ? &res[i] : NULL;
        const int alive = r && (r->st == PH_ST_LISTED || r->st == PH_ST_GOING);
        const int is_drawn = r && r->st == PH_ST_LISTED && r->hidden != 1 && r->y > -1000.0f && !ph_going_state(r->state);
        const int at_spot = r && r->st == PH_ST_LISTED && fabsf(r->y - ents[i].s.p[1]) < 3.0f;
        if (ents[i].removing) nremoving++;
        else nheld++, ok &= is_drawn && at_spot;
        buf_puts(b, i ? ",{\"kind\":" : "{\"kind\":");
        buf_str(b, ents[i].s.kind);
        buf_printf(b, ",\"id\":\"%#llx\",\"phase\":\"%s\",\"st\":\"%s\",\"state\":%d,\"flags\":\"%#x\",\"alive\":%s,\"drawn\":%s,\"at_spot\":%s,\"y\":%.3f,\"spot_y\":%.3f}",
                   (unsigned long long)ents[i].actor, ph_phase(&ents[i]), r ? ph_st_name(r->st) : "?", r ? r->state : -1, r ? r->flags : 0u, alive ? "true" : "false",
                   is_drawn ? "true" : "false", at_spot ? "true" : "false",
                   r ? (double)r->y : 0.0, (double)ents[i].s.p[1]);
    }
    buf_puts(b, "],\"orphans\":[");
    for (int k = 0; k < noth; k++) {
        const int is_drawn = !ph_going_state(oth[k].state) && oth[k].hidden != 1 && oth[k].p[1] > -1000.0f;
        nothers_drawn += is_drawn;
        buf_puts(b, k ? ",{\"name\":" : "{\"name\":");
        buf_str(b, oth[k].name);
        buf_printf(b, ",\"id\":\"%#llx\",\"state\":%d,\"flags\":\"%#x\",\"drawn\":%s,\"x\":%.3f,\"y\":%.3f,\"z\":%.3f}", (unsigned long long)oth[k].id, oth[k].state, oth[k].flags,
                   is_drawn ? "true" : "false",
                   (double)oth[k].p[0], (double)oth[k].p[1], (double)oth[k].p[2]);
    }
    ok &= nothers_drawn == 0 && drawn <= cap;
    buf_printf(b, "],\"held\":%d,\"removing\":%d,\"in_game\":%d,\"drawn_in_game\":%d,\"cap\":%d,\"cap_holds\":%s,\"walk_us\":%.1f,\"ok\":%s}", nheld, nremoving, total, drawn, cap,
               drawn <= cap ? "true" : "false", (double)walk_us, ok ? "true" : "false");
}
static void cmd_placeholders(int ci, const JDoc *d, int req, const char *id) {
    Conn *c = &G.conns[ci];
    const char *op = str_arg(d, req, "op");
    int bad = 0, skipped = 0;
    if (op && *op && strcmp(op, "get") && strcmp(op, "set") && strcmp(op, "on") && strcmp(op, "off") && strcmp(op, "options") && strcmp(op, "clear") && strcmp(op, "check") && strcmp(op, "sweep"))
        return reply_error(c, id, "bad_request", "op: set, on, off, options, clear, get, check or sweep");
    const double range = num_arg(d, req, "range", ph.range, &bad), cap = num_arg(d, req, "cap", ph.cap, &bad);
    if (bad || !(range >= 1 && range <= 80) || !(cap >= 1 && cap <= 24) || cap != floor(cap))
        return reply_error(c, id, "bad_request", "range: 1 to 80 metres; cap: a whole number, 1 to 24");
    const int is_check = op && !strcmp(op, "check");
    if ((is_check || (op && !strcmp(op, "sweep"))) && G.state != S_PLAY) return reply_error(c, id, "refused", "not in play: it is done at Link's next update, with a save loaded");
    if (op && !strcmp(op, "set")) {
        const char *map = str_arg(d, req, "map"), *text = str_arg(d, req, "spots");
        if (!map || !*map || strlen(map) >= sizeof ph.map) return reply_error(c, id, "bad_request", "map: the map's name (status's game.map), at most 79 characters");
        if (!text) return reply_error(c, id, "bad_request", "spots: \"KIND x y z yaw\" lines");
        static PhSpot parsed[PH_MAX];   /* (the bridge's thread only) */
        const int n = ph_parse(text, parsed, PH_MAX, &skipped);
        ctl_lock(&ph.mu);
        snprintf(ph.map, sizeof ph.map, "%s", map);
        memcpy(ph.spots, parsed, sizeof(PhSpot) * (size_t)n);
        ph.nspots = n, ph.skipped = skipped;
        ctl_unlock(&ph.mu);
    } else if (op && !strcmp(op, "clear")) {
        ctl_lock(&ph.mu);
        ph.nspots = 0, ph.map[0] = 0;
        ctl_unlock(&ph.mu);
    } else if (op && !strcmp(op, "sweep")) {
        ctl_lock(&ph.mu);
        ph.sweep = 1, ph.sweep_ms = ph_ms();
        ctl_unlock(&ph.mu);
    }
    ctl_lock(&ph.mu);
    ph.range = (float)range, ph.cap = (int)cap;
    const int was = ph.on;
    if (op && !strcmp(op, "on")) ph.on = 1;
    else if (op && !strcmp(op, "off")) ph.on = 0;
    else if (op && (!strcmp(op, "set") || !strcmp(op, "options"))) ph.on = bool_arg(d, req, "on", ph.on);
    const int on = ph.on;
    const int sweeping = ph.sweep;
    ctl_unlock(&ph.mu);
    if (on != was) ctl_log("placeholders: %s range=%g cap=%d", on ? "on" : "off", range, (int)cap);
    if (on || was || sweeping) ph_start();
    Buf b = {0};
    reply_start(&b, id, 1);
    ctl_lock(&ph.mu);
    const int64_t now = ph_ms(), now_ns = ctl_now_ns();
    int nheld = 0;
    for (int i = 0; i < ph.nents; i++) nheld += !ph.ents[i].removing;
    buf_printf(&b, ",\"placeholders\":{\"on\":%s,\"map\":", ph.on ? "true" : "false");
    buf_str(&b, ph.map);
    buf_puts(&b, ",\"link_map\":");
    buf_str(&b, ph.link_map);
    buf_printf(&b, ",\"spots\":%d,\"skipped\":%d,\"models\":%d,\"held_n\":%d,\"removing_n\":%d,\"made\":%u,\"removed\":%u,\"requested\":%u,\"stuck\":%u,\"failed\":%u,\"map_changes\":%u,\"strays\":%u,\"refused_map\":%u,"
                   "\"in_game\":%d,\"drawn_in_game\":%d,\"orphans\":%d,\"orphans_drawn\":%d,\"sweeping\":%s,\"probe_us\":%.1f,\"range\":%g,\"cap\":%d,"
                   "\"ticks\":%u,\"tick_ms\":%.2f,\"age_ms\":%lld,\"last\":",
               ph.nspots, ph.skipped, ph.nents, nheld, ph.nents - nheld, ph.made, ph.removed, ph.requested, ph.stuck, ph.failed, ph.map_changes, ph.strays, ph.refused_map, ph.in_game, ph.drawn_game, ph.orphans,
               ph.orphans_drawn, ph.sweep ? "true" : "false", (double)ph.walk_us, (double)ph.range, ph.cap, ph.ticks, (double)ph.tick_ms,
               ph.tick_ns ? (long long)((now_ns - ph.tick_ns) / 1000000) : -1LL);
    buf_str(&b, ph.last);
    buf_puts(&b, ",\"skipped_kinds\":[");
    int first = 1;
    for (int i = 0; i < ph.nfail; i++)
        if (ph.fail[i].until > now_ns) buf_puts(&b, first ? "" : ","), buf_str(&b, ph.fail[i].kind), first = 0;
    buf_puts(&b, "],\"held\":[");
    first = 1;
    for (int i = 0; i < ph.nents; i++)
        if (!ph.ents[i].removing) buf_puts(&b, first ? "" : ","), ph_row(&b, &ph.ents[i], now), first = 0;
    buf_puts(&b, "],\"pending\":[");
    first = 1;
    for (int i = 0; i < ph.nents; i++)
        if (ph.ents[i].removing) buf_puts(&b, first ? "" : ","), ph_row(&b, &ph.ents[i], now), first = 0;
    buf_puts(&b, "]}");
    ctl_unlock(&ph.mu);
    if (is_check) ph_check(&b);
    reply_end(c, &b);
}
