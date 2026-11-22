/* longshot/actors' attach, detach, attached and answer (modapi/schema/actors.toml), over the game's model bind
   (host/game/attach.h: made at the child's own update) and the query answer tables (host/game/queries.h: read where a
   behaviour tree's query stores its answer). What the game gives and how sure it is: docs/dev/reference/actors.md,
   "Attaching" and "Answers".

   An attachment is checked at the call (the bone, the offset, the angles; the child neither Link nor bound by the game
   or another mod; the mod's limits), handed to host/game/attach.c as a slot, and kept here as the mod's. At each frame,
   after the writes to actors (modrt_attach_frame), the slots that ended are freed. The actor service's poll tells this
   file when an actor goes or dies (modrt_attach_actor_gone): a child that went has nothing left to undo; a child or a
   parent that died, or a parent that went, has its bind undone. A mod that stops or reloads has every bind of its undone
   (modrt_attach_mod_gone). In a co-op room attaching is NotAvailableError for now, as spawning is (modrt_coop_room): an
   attachment changes the world every member plays in.

   A hook (answer) is called at the same point of the frame, once for each listed actor its filter matches (the first
   ANSWER_ACTORS), with the actor's snapshot, under a budget of its own (ANSWER_CALL_NS a call): its true or false goes
   into the query's table, which host/game/queries.c publishes for the game's threads; a throw, an overrun or another
   value gives no answer and is the mod's fault. The first mod in load order that answers for an actor wins. With no hook
   and nothing attached, each frame is a few loads (parity gate 5); the game's sites are one load each. */
#include "modrt.h"
#include "modrt_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/actors.h"
#include "game/attach.h"
#include "game/queries.h"

#define ATTACH_PER_MOD 16       /* a mod's actors attached at once */
#define OFFSET_LIMIT 1000.0     /* metres from the bone, on each axis */
#define ANGLE_LIMIT 3600.0      /* degrees */
#define HOOKS_PER_MOD 8         /* a mod's answer hooks at once */
#define HOOKS_MAX 64            /* every mod's together */
#define ANSWER_ACTORS 32        /* actors a hook is asked about a frame */
#define ANSWER_CALL_NS 1000000LL   /* a hook's call: 1 ms */
#define TEXT_CAP 64
#define BONE_FRAMES 10          /* frames after a bind is made that its bone's resolution is logged */
#define SITE_LOG_FRAMES 120     /* frames between the answer sites' counts in the log, while a table is up */

static int holds(const ModRt *m, lsapi_permission p) { return m && !m->stopped && (m->granted >> p & 1u); }

/* ---- attachments ---- */

typedef struct {
    ModRt *mod;                  /* NULL once the mod is gone (its binds being undone) */
    int slot;                    /* host/game/attach.c's */
    uint32_t child_id, child_gen, parent_id, parent_gen;
    int ending;                  /* undone or asked to be: not this mod's any longer */
    int made;                    /* frames since the game made it (the log's: made, then its bone) */
    char what[GAME_ATTACH_BONE + 2 * GAME_ACTOR_TYPE + 8];   /* "<child> to <parent>'s <bone>", for the log */
} Attachment;

static Attachment att[GAME_ATTACH_SLOTS];
static int natt;

static int in_play(lsapi_ctx *ctx) {
    lsapi_game_state gs;
    memset(&gs, 0, sizeof gs);
    return lsapi_impl_game_state(ctx, &gs) == LSAPI_OK && gs.mode == LSAPI_GAME_MODE_PLAY;
}

static Attachment *mine(const ModRt *m, lsapi_handle child) {
    for (int i = 0; i < natt; i++)
        if (att[i].mod == m && !att[i].ending && att[i].child_id == child.id && att[i].child_gen == child.generation)
            return &att[i];
    return NULL;
}

static void undo(Attachment *a) {
    if (a->ending) return;
    game_attach_unbind(a->slot);
    a->ending = 1;
}

#define TOLD_MAX 32   /* attach lines the log is given in a session (a mod asking each frame: not a line a frame) */
static int told;
/* Why an attach is false, in the log (a false says nothing more to the mod): the first TOLD_MAX */
static void refused(const ModRt *m, const char *type, const char *why) {
    if (told >= TOLD_MAX) return;
    hos_log_at(MODRT_LOG_INFO, "mods: %s: actors.attach of %s: false (%s)%s", m->id, type && type[0] ? type : "an actor",
               why, ++told == TOLD_MAX ? "; later attach lines not logged" : "");
}

static int finite_within(double v, double limit) { return isfinite(v) && fabs(v) <= limit; }

/* (the game's bind type for a mode: attach.h's GAME_BIND_*; MultiBone is not offered) */
static uint32_t bind_type(lsapi_attach_mode m) {
    switch (m) {
    case LSAPI_ATTACH_MODE_ROT_YONLY_TRANS: return GAME_BIND_ROT_Y_ONLY_TRANS;
    case LSAPI_ATTACH_MODE_SCALE_ROT_TRANS: return GAME_BIND_SCALE_ROT_TRANS;
    case LSAPI_ATTACH_MODE_TRANS: return GAME_BIND_TRANS;
    case LSAPI_ATTACH_MODE_TRANS_MODEL_ROT: return GAME_BIND_TRANS_MODEL_ROT;
    case LSAPI_ATTACH_MODE_SCALE_TRANS: return GAME_BIND_SCALE_TRANS;
    default: return GAME_BIND_ROT_TRANS;
    }
}

static int is_link(const GameActor *a) { return !strcmp(a->type, "Player"); }

lsapi_status lsapi_impl_actors_attach(lsapi_ctx *ctx, lsapi_handle child, lsapi_handle parent,
                                      const lsapi_attach_options *o, bool *out) {
    ModRt *m = ctx->mod;
    *out = false;
    /* (the arguments, whatever the game is doing) */
    if (!o->has_bone || !o->bone.len || o->bone.len >= GAME_ATTACH_BONE) {
        modrt_message(ctx, "options.bone is the bone's name, 1 to %d bytes: it must be given", GAME_ATTACH_BONE - 1);
        return LSAPI_E_ARGUMENT;
    }
    for (size_t i = 0; i < o->bone.len; i++)
        if (o->bone.ptr[i] < 0x21 || o->bone.ptr[i] > 0x7e) {
            modrt_message(ctx, "options.bone is printable ASCII with no space, as the game's models name their bones");
            return LSAPI_E_ARGUMENT;
        }
    const lsapi_actor_point *p = &o->offset;
    if (o->has_offset && (!p->has_x || !p->has_y || !p->has_z || !finite_within(p->x, OFFSET_LIMIT) ||
                          !finite_within(p->y, OFFSET_LIMIT) || !finite_within(p->z, OFFSET_LIMIT))) {
        modrt_message(ctx, "options.offset is { x, y, z }, each finite and within %.0f m", OFFSET_LIMIT);
        return LSAPI_E_ARGUMENT;
    }
    const lsapi_actor_angles *r = &o->rotation;
    const double yaw = o->has_rotation && r->has_yaw ? r->yaw : 0, pitch = o->has_rotation && r->has_pitch ? r->pitch : 0,
                 roll = o->has_rotation && r->has_roll ? r->roll : 0;
    if (!finite_within(yaw, ANGLE_LIMIT) || !finite_within(pitch, ANGLE_LIMIT) || !finite_within(roll, ANGLE_LIMIT)) {
        modrt_message(ctx, "options.rotation's angles are finite and within %.0f degrees", ANGLE_LIMIT);
        return LSAPI_E_ARGUMENT;
    }
    if (child.id == parent.id && child.generation == parent.generation) {
        modrt_message(ctx, "an actor is not attached to itself");
        return LSAPI_E_ARGUMENT;
    }
    const GameActor *c = game_actors_find(child.id, child.generation), *pa = game_actors_find(parent.id, parent.generation);
    if (c && is_link(c)) {
        modrt_message(ctx, "Link is never attached: his place is the game's and player.setPosition's (he can be a parent)");
        return LSAPI_E_ARGUMENT;
    }
    for (int i = 0; i < natt; i++)
        if (att[i].mod && att[i].mod != m && !att[i].ending && att[i].child_id == child.id &&
            att[i].child_gen == child.generation) {
            modrt_message(ctx, "the actor is attached by another mod (%s): it stays as that mod attached it", att[i].mod->id);
            return LSAPI_E_ARGUMENT;
        }
    if (modrt_coop_room()) {
        modrt_message(ctx, "in a co-op room, an attachment becomes a shared-world event when co-op lands (#68): not "
                      "available yet");
        modrt_error_fields(ctx, "actors.attach", NULL);
        return LSAPI_E_NOT_AVAILABLE;
    }
    /* (now: in play, both listed and live, the child free of the game's own binds) */
    if (!c || !pa || !in_play(ctx)) {
        refused(m, c ? c->type : NULL, !c ? "the child is not listed now" : !pa ? "the parent is not listed now" : "not in play");
        return LSAPI_OK;
    }
    Attachment *again = mine(m, child);   /* (attached by this mod already: its old bind cleared first, the same update) */
    char why[120];
    if (!again && (c->have & GAME_ACTOR_LIFT) && GAME_LIFT_BOUND(c->lift)) {
        refused(m, c->type, "its lifter holds it");
        return LSAPI_OK;
    }
    if (!again && game_attach_why_not(c->address, why, sizeof why)) {
        refused(m, c->type, why);
        return LSAPI_OK;
    }
    if (!game_attach_parent_ok(pa->address)) {
        refused(m, c->type, "the parent is not a live GameActor now");
        return LSAPI_OK;
    }
    int count = 0;
    for (int i = 0; i < natt; i++) count += att[i].mod == m && !att[i].ending;
    if (!again && count >= ATTACH_PER_MOD) {
        modrt_message(ctx, "a mod has at most %d actors attached at once (detach one first)", ATTACH_PER_MOD);
        return LSAPI_E_LIMIT;
    }
    if (natt >= GAME_ATTACH_SLOTS) {
        modrt_message(ctx, "the mods together have %d actors attached, the most there may be", GAME_ATTACH_SLOTS);
        return LSAPI_E_LIMIT;
    }
    GameAttachAsk ask;
    memset(&ask, 0, sizeof ask);
    ask.child = c->address, ask.parent = pa->address;
    memcpy(ask.bone, o->bone.ptr, o->bone.len);
    ask.type = bind_type(o->has_mode ? o->mode : LSAPI_ATTACH_MODE_ROT_TRANS);
    float rot[9];
    game_rotation_from_angles(yaw, pitch, roll, rot);
    const float t[3] = {o->has_offset ? (float)p->x : 0, o->has_offset ? (float)p->y : 0, o->has_offset ? (float)p->z : 0};
    for (int row = 0; row < 3; row++) memcpy(ask.offset + 4 * row, rot + 3 * row, 12), ask.offset[4 * row + 3] = t[row];
    if (again) undo(again);
    const int slot = game_attach_bind(&ask);
    if (!slot) {   /* (no model bind on it now, or the request's cells could not be had) */
        refused(m, c->type, "the game's side took no slot (no model bind now, or no memory for the request)");
        return LSAPI_OK;
    }
    Attachment *a = &att[natt++];
    *a = (Attachment){m, slot, child.id, child.generation, parent.id, parent.generation, 0, 0, {0}};
    snprintf(a->what, sizeof a->what, "%s to %s's %s", c->type[0] ? c->type : "an actor", pa->type[0] ? pa->type : "actor",
             ask.bone);
    *out = true;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_actors_detach(lsapi_ctx *ctx, lsapi_handle child, bool *out) {
    Attachment *a = mine(ctx->mod, child);
    *out = a != NULL;
    if (a) undo(a);
    return LSAPI_OK;
}

lsapi_status lsapi_impl_actors_attached(lsapi_ctx *ctx, lsapi_handle child, bool *out) {
    const Attachment *a = mine(ctx->mod, child);
    const GameAttachState st = a ? game_attach_poll(a->slot, NULL) : GAME_ATTACH_NONE;
    *out = st == GAME_ATTACH_ASKED || st == GAME_ATTACH_MADE;
    return LSAPI_OK;
}

int modrt_attach_listing(void) { return natt > 0; }

/* An attachment the actors' poll ended, in the log ("an attachment ended", as the frame's for the others): the child
   that died is the one a mod is most likely to meet, since a breakable actor bound into its parent's body is broken there
   (the first game run that made a bind, 2026-11-20: a pot bound to Link's Weapon_R died at once, assets/modding/docs/actors.md) */
static void ended_by_poll(const Attachment *a, const char *why) {
    if (!a->mod || a->ending || told >= TOLD_MAX) return;
    told++;
    hos_log_at(MODRT_LOG_INFO, "mods: %s: an attachment ended (%s): %s", a->mod->id, why, a->what);
}

void modrt_attach_actor_gone(uint32_t id, uint32_t generation, int died) {
    for (int i = 0; i < natt; i++) {
        Attachment *a = &att[i];
        if (a->child_id == id && a->child_gen == generation) {
            if (died) {
                ended_by_poll(a, "the child died: a breakable actor bound into its parent's body may break there; bind it "
                                 "with an offset that keeps it clear, or bind one that does not break");
                undo(a);
            } else {
                ended_by_poll(a, "the child went");
                game_attach_forget(a->slot), a->ending = 1;   /* (gone: nothing of it to clear) */
            }
        } else if (a->parent_id == id && a->parent_gen == generation) {
            ended_by_poll(a, died ? "the parent died" : "the parent went");
            undo(a);
        }
    }
}

void modrt_attach_mod_gone(ModRt *m) {
    for (int i = 0; i < natt; i++)
        if (att[i].mod == m) undo(&att[i]), att[i].mod = NULL;
}

/* ---- answers ---- */

typedef struct {
    ModRt *mod;
    uint32_t cb;
    int query;                   /* GAME_QUERY_* */
    lsapi_behaviour_query api;   /* (its name, for the fault's where) */
    int has_type, has_prefix, has_file, has_key;
    char type[TEXT_CAP], prefix[TEXT_CAP], file[TEXT_CAP], key[TEXT_CAP];
} Hook;

static Hook hooks[HOOKS_MAX];
static int nhooks, answering;
static const char *const game_query_names[GAME_QUERY_COUNT] = {"isDead", "isThrown", "isPutAway"};   /* (answering: a table is published, or was last frame) */

static int query_of(lsapi_behaviour_query q) {
    return q == LSAPI_BEHAVIOUR_QUERY_IS_THROWN ? GAME_QUERY_THROWN : q == LSAPI_BEHAVIOUR_QUERY_IS_PUT_AWAY ? GAME_QUERY_PUT
                                                                                                         : GAME_QUERY_DEAD;
}

static int copy_text(char *dst, lsapi_str s) {
    if (!s.len || s.len >= TEXT_CAP || memchr(s.ptr, 0, s.len)) return 0;
    memcpy(dst, s.ptr, s.len), dst[s.len] = 0;
    return 1;
}

lsapi_status lsapi_impl_actors_answer(lsapi_ctx *ctx, lsapi_behaviour_query query, const lsapi_answer_filter *f,
                                      lsapi_callback fn) {
    ModRt *m = ctx->mod;
    Hook h;
    memset(&h, 0, sizeof h);
    h.mod = m, h.cb = fn, h.query = query_of(query), h.api = query;
    if (!f->has_type && !f->has_type_prefix && !f->has_file && !f->has_key) {
        modrt_message(ctx, "the filter names a type, a typePrefix, a file or a key: a hook is called only for the actors it "
                      "is about");
        return LSAPI_E_ARGUMENT;
    }
    if (f->has_type) {
        h.has_type = 1;
        /* (a mod's own actor by its id, ":id": its game name, host/modapi/content.c) */
        if (memchr(f->type.ptr, ':', f->type.len) ? !modrt_content_resolve(m->id, f->type.ptr, f->type.len, h.type, TEXT_CAP)
                                                  : !copy_text(h.type, f->type)) {
            modrt_message(ctx, "filter.type is an actor's type of 1 to %d bytes, or :id for one of the mod's own", TEXT_CAP - 1);
            return LSAPI_E_ARGUMENT;
        }
    }
    if (f->has_file) {
        h.has_file = 1;
        if (memchr(f->file.ptr, ':', f->file.len) ? !modrt_content_resolve(m->id, f->file.ptr, f->file.len, h.file, TEXT_CAP)
                                                  : !copy_text(h.file, f->file)) {
            modrt_message(ctx, "filter.file is an actor file's name of 1 to %d bytes, or :id for one of the mod's own",
                          TEXT_CAP - 1);
            return LSAPI_E_ARGUMENT;
        }
    }
    if (f->has_type_prefix && !(h.has_prefix = copy_text(h.prefix, f->type_prefix))) {
        modrt_message(ctx, "filter.typePrefix is 1 to %d bytes", TEXT_CAP - 1);
        return LSAPI_E_ARGUMENT;
    }
    if (f->has_key && !(h.has_key = copy_text(h.key, f->key))) {
        modrt_message(ctx, "filter.key is an actor's key (ActorInfo.key)");
        return LSAPI_E_ARGUMENT;
    }
    if (!(game_queries_features() >> h.query & 1u)) {
        modrt_message(ctx, "this game build has no query %s to answer", lsapi_behaviour_query_names[query]);
        modrt_error_fields(ctx, "actors.answer", NULL);
        return LSAPI_E_NOT_AVAILABLE;
    }
    int count = 0;
    for (int i = 0; i < nhooks; i++) count += hooks[i].mod == m && modrt_callback_live(m, hooks[i].cb);
    if (count >= HOOKS_PER_MOD || nhooks >= HOOKS_MAX) {
        modrt_message(ctx, "a mod has at most %d answer hooks at once, the mods together %d (stop one first)", HOOKS_PER_MOD,
                      HOOKS_MAX);
        return LSAPI_E_LIMIT;
    }
    hooks[nhooks++] = h;
    return LSAPI_OK;
}

static int matches(const Hook *h, const GameActor *a) {
    char key[24];
    if (h->has_type && strcmp(a->type, h->type)) return 0;
    if (h->has_prefix && strncmp(a->type, h->prefix, strlen(h->prefix))) return 0;
    if (h->has_file && strcmp(a->file, h->file)) return 0;
    if (h->has_key) {
        snprintf(key, sizeof key, "%u.%u", a->id, a->generation);
        if (strcmp(key, h->key)) return 0;
    }
    return 1;
}

/* One hook asked about one actor: 1 (*v the answer) or 0 (the game's own) */
static int ask(Hook *h, const GameActor *a, uint32_t *v) {
    ModRt *m = h->mod;
    JSValue fn = modrt_callback_fn(m, h->cb);
    if (JS_IsUndefined(fn)) return 0;
    lsapi_actor_info info;
    bool present = false;
    lsapi_impl_actors_info(NULL, (lsapi_handle){a->id, a->generation, LSAPI_HANDLE_ACTOR}, &present, &info);
    if (!present) {
        JS_FreeValue(m->cx, fn);
        return 0;
    }
    const lsapi_value rec = {.kind = LSAPI_V_RECORD, .as.record = {&lsapi_actor_info_desc, &info}};
    JSValue arg = modrt_value_to_js(m, &rec);
    char where[96];
    snprintf(where, sizeof where, "longshot/actors answer() hook (%s)", lsapi_behaviour_query_names[h->api]);
    int answered = 0;
    if (JS_IsException(arg)) {
        JS_FreeValue(m->cx, JS_GetException(m->cx));
    } else {
        JSValue result = JS_UNDEFINED, thrown = JS_UNDEFINED;
        const int ok = modrt_call_ex(m, fn, JS_UNDEFINED, 1, (JSValueConst *)&arg, where, ANSWER_CALL_NS, &result, &thrown);
        if (!JS_IsUndefined(thrown)) {
            char what[200];
            modrt_describe(m, thrown, what, sizeof what);
            modrt_fault(m, where, what);
        } else if (ok && JS_IsBool(result)) {
            *v = JS_ToBool(m->cx, result) > 0;
            answered = 1;
        } else if (ok && !JS_IsNull(result) && !JS_IsUndefined(result)) {
            modrt_fault(m, where, "its answer is true or false, or null or undefined for the game's own: nothing answered");
        }
        JS_FreeValue(m->cx, result);
        JS_FreeValue(m->cx, thrown);
    }
    JS_FreeValue(m->cx, arg);
    JS_FreeValue(m->cx, fn);
    return answered;
}

/* The log's view of the answers, so that a game run that saw no effect says where it stopped: each change of what the
   hooks answered (hooks, actors asked about, answers, true ones, published), and, every SITE_LOG_FRAMES frames while a
   table is up, what the query's site met (host/game/queries.c game_queries_counts: whether a tree asked it at all, and
   of an answered actor) */
static void answers_told(int q, int hooked, int asked, const GameQueryAnswer *got, int n, int published) {
    static int last[GAME_QUERY_COUNT][5], lines, frames[GAME_QUERY_COUNT];
    static GameQueryCounts sites[GAME_QUERY_COUNT];
    int trues = 0;
    for (int i = 0; i < n; i++) trues += got[i].value != 0;
    const int now[5] = {hooked, asked, n, trues, published};
    if (memcmp(now, last[q], sizeof now) && lines < TOLD_MAX) {
        memcpy(last[q], now, sizeof now);
        lines++;
        hos_log_at(MODRT_LOG_INFO, "mods: answers: %s: %d hook(s) asked about %d actor(s): %d answered (%d true), %d "
                   "published for the game's threads", game_query_names[q], hooked, asked, n, trues, published);
    }
    if (!n) return;
    if (++frames[q] % SITE_LOG_FRAMES) return;
    GameQueryCounts k;
    game_queries_counts(q, &k);
    if (!memcmp(&k, &sites[q], sizeof k) || lines >= TOLD_MAX) return;
    sites[q] = k;
    lines++;
    hos_log_at(MODRT_LOG_INFO, "mods: answers: %s's site with a table up, since the start: reached %u times, its node's "
               "actor unreadable %u, an answered actor %u (the mod's answer not the game's %u)%s", game_query_names[q],
               k.reached, k.no_actor, k.found, k.changed,
               !k.reached ? ": no tree asked this query" : !k.found ? ": no tree asked it of an answered actor" : "");
    /* (and to each mod that answers this query, in its own log, where its tests and longshot/mods logs() read it: what
       an answer does is only this, the query's output in the trees that ask it; what a tree does then is its own) */
    char line[240];
    snprintf(line, sizeof line, "answers: %s: the game's trees asked it %u times of an answered actor and took an answer "
             "not the game's %u times (since the start; what a tree does with it is its own)", game_query_names[q],
             k.found, k.changed);
    for (int i = 0; i < nhooks; i++) {
        int first = hooks[i].query == q && hooks[i].mod && !hooks[i].mod->stopped;
        for (int j = 0; j < i && first; j++) first = !(hooks[j].query == q && hooks[j].mod == hooks[i].mod);
        if (!first) continue;
        modinspect_log(hooks[i].mod->id, MODRT_LOG_INFO, line);
        hos_log_at(MODRT_LOG_INFO, "mod runtime: %s: %s", hooks[i].mod->id, line);
    }
}

static void answers_frame(void) {
    if (!nhooks && !answering) return;   /* (no hook: one load) */
    /* (hooks whose subscription ended, or whose mod stopped or lost actors.write: gone) */
    int k = 0;
    for (int i = 0; i < nhooks; i++)
        if (hooks[i].mod && holds(hooks[i].mod, LSAPI_PERM_ACTORS_WRITE) && modrt_callback_live(hooks[i].mod, hooks[i].cb))
            hooks[k++] = hooks[i];
    nhooks = k;
    static GameQueryAnswer got[GAME_QUERY_ANSWERS_MAX];
    int any = 0;
    for (int q = 0; q < GAME_QUERY_COUNT; q++) {
        int n = 0, hooked = 0, asked_all = 0;
        /* (the mods in load order, each one's hooks in the order it made them: the first answer for an actor stands) */
        for (int r = 0; r < modrt_nrunning; r++)
            for (int i = 0; i < nhooks; i++) {
                Hook *h = &hooks[i];
                if (h->mod != modrt_running[r] || h->query != q || h->mod->stopped) continue;
                hooked++;
                int asked = 0;
                for (int j = 0, na = game_actors_count(); j < na && asked < ANSWER_ACTORS && n < GAME_QUERY_ANSWERS_MAX; j++) {
                    const GameActor *a = game_actors_at(j);
                    if (!a || !matches(h, a)) continue;
                    int dup = 0;
                    for (int x = 0; x < n && !dup; x++) dup = got[x].actor == a->address;
                    if (dup) continue;
                    asked++;
                    uint32_t v = 0;
                    if (ask(h, a, &v)) got[n++] = (GameQueryAnswer){a->address, v};
                    if (h->mod->stopped) break;
                }
                asked_all += asked;
            }
        const int published = game_queries_set(q, got, n);
        any |= n > 0;
        answers_told(q, hooked, asked_all, got, n, published);
    }
    answering = any;
}

int modrt_answer_listing(void) { return nhooks > 0; }

void modrt_answers_mod_gone(ModRt *m) {
    int k = 0;
    for (int i = 0; i < nhooks; i++)
        if (hooks[i].mod != m) hooks[k++] = hooks[i];
    nhooks = k;
}

/* ---- the frame ---- */

void modrt_attach_frame(void) {
    answers_frame();
    for (int i = 0; i < natt; i++) {   /* (nothing attached: one load) */
        Attachment *a = &att[i];
        if (a->mod && (a->mod->stopped || !holds(a->mod, LSAPI_PERM_ACTORS_WRITE))) undo(a), a->mod = NULL;
        GameAttachWhy why = GAME_ATTACH_WHY_NONE;
        const GameAttachState st = game_attach_poll(a->slot, &why);
        if (st == GAME_ATTACH_MADE && a->mod && !a->ending) {
            /* (made; then, BONE_FRAMES later, whether the parent's model found the bone: a name not one of its bones
               leaves the child where it was, and only this line says so) */
            if (!a->made++ && told < TOLD_MAX)
                told++, hos_log_at(MODRT_LOG_INFO, "mods: %s: attached %s: the game's bind made", a->mod->id, a->what);
            if (a->made == BONE_FRAMES && told < TOLD_MAX) {
                const int bone = game_attach_bone_index(a->slot);
                told++;
                if (bone >= 0)
                    hos_log_at(MODRT_LOG_INFO, "mods: %s: attached %s: the bone was found (index %d)", a->mod->id, a->what,
                               bone);
                else
                    hos_log_at(MODRT_LOG_INFO, "mods: %s: attached %s: %s after %d frames", a->mod->id, a->what,
                               bone == -1 ? "the bone is not resolved (0xffff: not a bone of the parent's model, or its calc "
                                            "does not run)" : "the bind could not be read", BONE_FRAMES);
            }
        }
        if (st != GAME_ATTACH_ENDED && st != GAME_ATTACH_NONE) continue;
        if (a->mod && !a->ending && why != GAME_ATTACH_WHY_GONE)
            hos_log_at(MODRT_LOG_INFO, "mods: %s: an attachment ended (%s)", a->mod->id,
                       why == GAME_ATTACH_WHY_BUSY ? "the game bound the actor itself first" :
                       why == GAME_ATTACH_WHY_PARENT ? "the parent was gone" :
                       why == GAME_ATTACH_WHY_REPLACED ? "the game bound the actor to something else" :
                       why == GAME_ATTACH_WHY_TIMEOUT ? "the actor was not updated in time" : "the game did not take it");
        game_attach_release(a->slot);
        att[i--] = att[--natt];
    }
    game_attach_frame();   /* (the asks and clears to the children's updates; one load when no slot is in use) */
}
