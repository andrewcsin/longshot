/* (longshot) Display-model placeholders: the pure part, no game and no bridge needed so tests/placeholders_test.c
   can run it in seconds. A client (an enemy placer) sends the spots where it has put an enemy marker, "KIND x y z yaw" one per line (the
   kind is the actor pack name, the yaw in degrees as the radar marks yaw: forward (sin, cos)). The host keeps one display actor
   (`<KIND>_Dictionary`, a static copy of the enemy model with no AI and no life) at each spot that is within range of Link, at most
   cap at a time, and takes each one away again when the spot is gone, moved or farther than range + PH_HYST. host/control_placeholders.inc
   does the bridge side (the worker, the spawn and the removal); this header decides what to do:

   ph_parse   the text into spots (a bad line is counted, not fatal)
   ph_pack    the pack name of a kind's display model
   ph_plan    given the spots, the actors the worker holds (PhEnt: the spot it was made for, its id) and Link's place: which held
              actors to remove (no such spot any more, the spot is skipped, or beyond range + PH_HYST) and which spots to make one
              for (in range, none held, nearest first, only so many that held + being removed + outside <= cap, at most PH_STEP a round)
   ph_req_text / ph_reply_parse   the text the worker sends the host's `phsync` verb (one request per actor it holds: probe, kill,
              hold, forget) and the text the host answers with (one line per request, the other display actors in the list, the totals)
   ph_apply   what one probe answer means for one held actor: still there, being deleted, gone (confirmed only after PH_ABSENT
              probes in a row), stuck (the delete request did not take), lost (listed no more though nobody asked)

   A model we made is tracked by its address until it is CONFIRMED gone (the slot no longer holds an actor, or holds another one):
   a kill request is not a removal. The request is the game's own, made as its kill paths make it: bit 0x10000 of the actor's flags at
   +0x30 AND the actor put on the actor system's request list, whose worker then takes it out of the lists and frees it (the bit alone,
   23 Nov, was never seen by anything); see host/hos_main.c oot_ph_request_kill. A model asked to go that is still there after
   PH_STUCK_MS, whatever the game says of it, is "stuck": the host takes the request back and banishes it, and it no longer counts toward
   the cap (it is hidden and below the world) nor blocks a new model at its spot. */
#ifndef OOT_PLACEHOLDERS_H
#define OOT_PLACEHOLDERS_H
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PH_MAX 256
#define PH_KIND 40
#define PH_HYST 2.0f
#define PH_STEP 3
#define PH_ABSENT 2         /* (probes in a row that must find the slot empty or another actor before a model is called gone) */
#define PH_STUCK_MS 5000    /* (a model asked to go that is still listed alive after this long is held hidden instead) */
#define PH_RESEND_MS 2000   /* (the delete request is sent again once after this long) */
#define PH_UNL_GONE_MS 3000 /* (a model asked to go that is not in the list for this long, though its memory still looks like an actor, is gone) */
#define PH_LOST_MS 8000     /* (a held model not in the list for this long is asked to go: it will be made again) */
#define PH_REQ 16           /* (requests in one phsync call) */
#define PH_OTHERS 16

enum { PH_ST_NONE = 0, PH_ST_LISTED, PH_ST_GOING, PH_ST_UNLISTED, PH_ST_GONE, PH_ST_OTHER, PH_ST_KILLED, PH_ST_HELD, PH_ST_REFUSED };
enum { PH_ACT_NONE = 0, PH_ACT_DROP, PH_ACT_HOLD };

typedef struct {
    char kind[PH_KIND];
    float p[3], yaw; /* (yaw in degrees) */
    int skip;        /* (the worker sets it: this kind has failed to appear lately) */
} PhSpot;
typedef struct {
    PhSpot s;
    uint64_t actor;
    char name[PH_KIND + 16]; /* (the name the actor has in the game's list: the pack's, or what spawncheck saw there) */
    int tries;               /* (requests the host refused) */
    int removing;            /* (the game has been asked to delete it: it counts toward the cap until it is confirmed gone, and is matched to no spot) */
    int resend;              /* (a removing model whose request is to be sent again) */
    int resent;
    int stuck;               /* (the request did not take: it is held hidden and below the world, and still counted) */
    int absent;              /* (probes in a row that found the slot not holding it) */
    int unlisted;            /* (probes in a row that found it alive in memory but not in the list) */
    int64_t born_ms, kill_ms, unl_ms;
    int st, state, hidden;   /* (the last probe's answer: a PH_ST_*, the actor's state (4 alive, 7 to 11 going), 1 hidden / 0 shown / -1 no model) */
    unsigned flags;          /* (and its raw flags word at +0x30: 0x10000 is the delete request) */
    float y;                 /* (its height in the last probe) */
} PhEnt;
typedef struct {
    int kill[PH_MAX], nkill;
    int spawn[PH_MAX], nspawn;
} PhPlan;

/* text: lines "KIND x y z [yaw]"; the spots into out (cap), *skipped counts the lines that are not one. The kind is letters, digits
   and _ (1 to PH_KIND - 1 characters) */
static inline int ph_parse(const char* text, PhSpot* out, int cap, int* skipped) {
    int n = 0;
    *skipped = 0;
    for (const char* p = text; *p;) {
        const char* e = strchr(p, '\n');
        const size_t len = e ? (size_t)(e - p) : strlen(p);
        char buf[160];
        const size_t take = len < sizeof buf - 1 ? len : sizeof buf - 1;
        memcpy(buf, p, take);
        buf[take] = 0;
        p += len + (e ? 1 : 0);
        char* q = buf;
        while (*q == ' ' || *q == '\t' || *q == '\r') q++;
        if (!*q) continue;
        PhSpot s;
        memset(&s, 0, sizeof s);
        char kind[64] = "";
        float v[4] = {0, 0, 0, 0};
        const int got = sscanf(q, "%63s %f %f %f %f", kind, &v[0], &v[1], &v[2], &v[3]);
        const size_t kl = strlen(kind);
        int ok = (got == 4 || got == 5) && kl >= 1 && kl < PH_KIND && n < cap;
        for (size_t i = 0; ok && i < kl; i++) ok = isalnum((unsigned char)kind[i]) || kind[i] == '_';
        for (int i = 0; ok && i < 4; i++) ok = isfinite(v[i]) && fabsf(v[i]) < 1e6f;
        if (!ok) {
            (*skipped)++;
            continue;
        }
        memcpy(s.kind, kind, kl + 1);
        s.p[0] = v[0], s.p[1] = v[1], s.p[2] = v[2], s.yaw = got == 5 ? v[3] : 0.0f;
        out[n++] = s;
    }
    return n;
}
static inline int ph_same(const PhSpot* a, const PhSpot* b) {
    return !strcmp(a->kind, b->kind) && a->p[0] == b->p[0] && a->p[1] == b->p[1] && a->p[2] == b->p[2] && a->yaw == b->yaw;
}
static inline float ph_dist(const PhSpot* s, const float link[3]) {
    const float dx = s->p[0] - link[0], dy = s->p[1] - link[1], dz = s->p[2] - link[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}
/* outside: display actors in the game that are drawn and that the worker does not hold (they count toward the cap too) */
static inline void ph_plan(const PhSpot* spots, int n, const PhEnt* ents, int ne, const float link[3], float range, int cap, int outside, PhPlan* plan) {
    int used[PH_MAX];
    memset(plan, 0, sizeof *plan);
    memset(used, 0, sizeof used);
    if (n > PH_MAX) n = PH_MAX;
    int keep = outside > 0 ? outside : 0;
    for (int i = 0; i < ne && i < PH_MAX; i++) {
        if (ents[i].removing) {   /* (asked to go: it is still in the game, so it counts, unless it is stuck: hidden below the world, not drawn; its request is sent again when due) */
            keep += !ents[i].stuck;
            if (ents[i].resend) plan->kill[plan->nkill++] = i;
            continue;
        }
        int at = -1;
        for (int j = 0; j < n && at < 0; j++)
            if (!used[j] && !spots[j].skip && ph_same(&ents[i].s, &spots[j])) at = j;
        if (at >= 0 && ph_dist(&spots[at], link) <= range + PH_HYST) {
            used[at] = 1;
            keep++;
        } else plan->kill[plan->nkill++] = i;
    }
    for (int round = 0; round < PH_STEP && keep + plan->nspawn < cap; round++) {
        int best = -1;
        float bd = 0;
        for (int j = 0; j < n; j++) {
            if (used[j] || spots[j].skip) continue;
            const float d = ph_dist(&spots[j], link);
            if (d > range || (best >= 0 && d >= bd)) continue;
            best = j, bd = d;
        }
        if (best < 0) break;
        used[best] = 1;
        plan->spawn[plan->nspawn++] = best;
    }
}
/* the pack that holds a kind's display model: "<KIND>_Dictionary" (into out); 0 when the kind is not an enemy pack name or is
   already a Dictionary or Undefeated pack (no model), or out is too small */
static inline int ph_pack(const char* kind, char* out, size_t cap) {
    if (strncmp(kind, "Enemy_", 6) || strstr(kind, "_Dictionary") || strstr(kind, "_Undefeated")) return 0;
    return snprintf(out, cap, "%s_Dictionary", kind) < (int)cap;
}

/* ---- the host's phsync verb: a request per actor, "OP ADDR NAME X Z" joined with ';' (OP p probe, k kill request + hide, h hide and hold
   below the world, g forget a hold). The answer: "E ID ST STATE Y HIDDEN" per p/k/h request in order, "O ID NAME STATE X Y Z HIDDEN" per
   other display actor in the list (not asked about), "T total drawn walked walk_us" ---- */
typedef struct {
    char op;
    uint64_t addr;
    char name[PH_KIND + 16];
    float x, z;
} PhReq;
typedef struct {
    uint64_t id;
    int st, state, hidden;
    float y;
    unsigned flags;
} PhRes;
typedef struct {
    uint64_t id;
    char name[PH_KIND + 16];
    int state, hidden;
    float p[3];
    unsigned flags;
} PhOther;
typedef struct {
    PhRes e[PH_REQ];
    int ne;
    PhOther o[PH_OTHERS];
    int no, total, drawn, walked, lines_bad;
    float walk_us;
} PhReply;

static inline int ph_req_text(char* out, size_t cap, const PhReq* r, int n) {
    size_t used = 0;
    out[0] = 0;
    for (int i = 0; i < n; i++) {
        const int w = snprintf(out + used, cap - used, "%s%c %#llx %s %.3f %.3f", i ? ";" : "", r[i].op, (unsigned long long)r[i].addr, r[i].name[0] ? r[i].name : "?",
                               (double)r[i].x, (double)r[i].z);
        if (w < 0 || (size_t)w >= cap - used) return 0;
        used += (size_t)w;
    }
    return 1;
}
static inline int ph_st_code(const char* s) {
    static const char* const names[] = {"", "listed", "going", "unlisted", "gone", "other", "killed", "held", "refused"};
    for (int i = 1; i < 9; i++)
        if (!strcmp(s, names[i])) return i;
    return PH_ST_NONE;
}
static inline const char* ph_st_name(int st) {
    static const char* const names[] = {"?", "listed", "going", "unlisted", "gone", "other", "killed", "held", "refused"};
    return st >= 1 && st < 9 ? names[st] : names[0];
}
static inline int ph_reply_parse(const char* text, PhReply* r) {
    memset(r, 0, sizeof *r);
    for (const char* p = text; *p;) {
        const char* e = strchr(p, '\n');
        const size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[240];
        const size_t take = len < sizeof line - 1 ? len : sizeof line - 1;
        memcpy(line, p, take);
        line[take] = 0;
        p += len + (e ? 1 : 0);
        if (!line[0]) continue;
        unsigned long long id = 0;
        char st[24], name[PH_KIND + 16];
        int state = 0, hidden = 0, got = 0;
        unsigned flags = 0;   /* (the last field, the raw flags word, is optional: an older host does not send it) */
        float y = 0, x = 0, z = 0;
        if (line[0] == 'E' && (got = sscanf(line + 1, " %llx %23s %d %f %d %x", &id, st, &state, &y, &hidden, &flags)) >= 5 && r->ne < PH_REQ) {
            r->e[r->ne].id = id, r->e[r->ne].st = ph_st_code(st), r->e[r->ne].state = state, r->e[r->ne].y = y, r->e[r->ne].hidden = hidden;
            r->e[r->ne].flags = got == 6 ? flags : 0;
            r->ne++;
        } else if (line[0] == 'O' && (got = sscanf(line + 1, " %llx %55s %d %f %f %f %d %x", &id, name, &state, &x, &y, &z, &hidden, &flags)) >= 7) {
            if (r->no < PH_OTHERS) {
                PhOther* o = &r->o[r->no++];
                o->id = id, o->state = state, o->hidden = hidden, o->p[0] = x, o->p[1] = y, o->p[2] = z, o->flags = got == 8 ? flags : 0;
                snprintf(o->name, sizeof o->name, "%s", name);
            }
        } else if (line[0] == 'T' && sscanf(line + 1, " %d %d %d %f", &r->total, &r->drawn, &r->walked, &r->walk_us) == 4) {
        } else if (line[0] == 'G') {
        } else r->lines_bad++;
    }
    return r->lines_bad == 0;
}
/* what one answer means for one held model. PH_ACT_DROP: confirmed gone, forget it. PH_ACT_HOLD: the request did not take in PH_STUCK_MS
   (whatever the answer: listed, going, killed or refused), take it back and hold it hidden; it is stuck from then on and asked no more.
   A model not in the list is not called gone at once: the list is a snapshot taken while the game runs, so it takes PH_ABSENT looks in a
   row that find the slot empty (not an actor any more) or holding another actor */
/* (25 Nov) A model is never made in a map other than its marker's: the spawn request carries the map the spot belongs to as a trailing
   " map=NAME" and the host refuses it when the game is in another map, in the same game-thread call that spawns (so a map change between
   the worker's read and the spawn cannot slip through). ph_map_same compares map names as the bridge gives them (a space and _ are one);
   ph_arg_map splits the token off the host's argument text (1 present, 0 absent, -1 malformed); ph_is_display_name tells the `*_Dictionary`
   actors the worker may delete at once when one shows up where it should not. */
#define PH_MAP 80
static inline int ph_map_same(const char* a, const char* b) {
    for (;; a++, b++) {
        const char x = *a == ' ' ? '_' : *a, y = *b == ' ' ? '_' : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}
static inline int ph_arg_map(char* arg, char* map, size_t cap) {
    char* at = strstr(arg, " map=");
    if (!at) return map[0] = 0, 0;
    size_t n = 0;
    for (const char* q = at + 5; *q && *q != ' '; q++) n++;
    if (!n || n >= cap) return map[0] = 0, *at = 0, -1;
    memcpy(map, at + 5, n), map[n] = 0, *at = 0;
    return 1;
}
static inline int ph_is_display_name(const char* name) {
    const size_t n = strlen(name);
    return n > 11 && !strcmp(name + n - 11, "_Dictionary");
}
static inline int ph_spawn_text(char* out, size_t cap, const char* pack, const float p[3], float yaw_deg, const char* map) {
    const int n = snprintf(out, cap, "%s %.4f %.4f %.4f %.5f 3 map=%s", pack, (double)p[0], (double)p[1], (double)p[2], (double)yaw_deg * 0.017453292519943295, map);
    return n > 0 && (size_t)n < cap;
}
/* the host's side of that check, as one function: 1 spawn may go on, 0 refused (why in msg) */
static inline int ph_spawn_guard(const char* expect, const char* game_map, int loading, char* msg, size_t cap) {
    if (loading) return snprintf(msg, cap, "a map is loading"), 0;
    if (expect[0] && !ph_map_same(expect, game_map)) return snprintf(msg, cap, "wrong map: the game is in %s, the spot's map is %s", game_map, expect), 0;
    return 1;
}
static inline int ph_apply(PhEnt* e, const PhRes* a, int64_t now_ms) {
    e->st = a->st, e->state = a->state, e->hidden = a->hidden, e->y = a->y, e->flags = a->flags;
    if (a->st == PH_ST_GONE || a->st == PH_ST_OTHER) return ++e->absent >= PH_ABSENT ? PH_ACT_DROP : PH_ACT_NONE;
    e->absent = 0;
    if (e->removing && !e->stuck && a->st != PH_ST_UNLISTED && now_ms - e->kill_ms >= PH_STUCK_MS) return e->stuck = 1, e->resend = 0, PH_ACT_HOLD;
    if (a->st == PH_ST_REFUSED) {
        e->tries++;
        return PH_ACT_NONE;
    }
    if (a->st == PH_ST_UNLISTED) {
        if (!e->unlisted++) e->unl_ms = now_ms;
        if (e->removing && now_ms - e->unl_ms >= PH_UNL_GONE_MS) return PH_ACT_DROP;
        if (!e->removing && now_ms - e->unl_ms >= PH_LOST_MS) e->removing = 1, e->resend = 1, e->kill_ms = now_ms;
        return PH_ACT_NONE;
    }
    e->unlisted = 0;
    if (a->st == PH_ST_KILLED || a->st == PH_ST_GOING) {
        if (!e->removing) e->removing = 1, e->kill_ms = now_ms;
        e->resend = 0;
        return PH_ACT_NONE;
    }
    if (e->removing && !e->stuck && a->st == PH_ST_LISTED && now_ms - e->kill_ms >= PH_RESEND_MS && !e->resent) e->resent = 1, e->resend = 1;   /* (asked to go, still listed and alive) */
    return PH_ACT_NONE;
}
#endif
