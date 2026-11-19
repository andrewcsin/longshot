/* (longshot) Live editing of the game's lights: see host/map_lights_live.h. Nothing here touches guest memory but through MlLiveMem, and nothing is written
   before the checks below pass.

   THE ADDRESSES AND OFFSETS are those of build e0f3ccfa (the chain and the object, below). Evidence ([run]: a live round of
   the study, each write read back four frames later; [lifted]: read in the game's lifted C):
     root variable 0x84e5e258 [lifted]: S = *(u64*)root, G = *(S + 488), mgr = *(G + 2976); the same four loads in the game's create, edit and placement commands
     the manager's second search table at mgr + 0xD0F0: u64 buffer, u32 count, u32 capacity; a slot is 16 bytes: u32 hash, u32 padding, u64 light; hash 0 an empty
       slot [run]. A placed light's SearchHash name (MurmurHash3 of the text) is entered there, with the object's address [run]
     the light object is 392 bytes; its first word is its class table: 0x84bab3e8 a spot, 0x84baadb0 a point [run]
     +24..+39 colour divided by its luma, then 1.0; +40 intensity; +44 source radius; +284 a scale, 1.0 [run]
     spot: +332 position (3 floats), +344 direction, +356 / +360 FULL inner / outer angle in radians (twice the file's half angles), +364 attenuation distance [run]
     point: +336 position [run]
     DERIVED, read and never written: the range (+368 spot, +348 point), and the two after it: the game recomputes them from the intensity and the radius every
       frame, and a write of the range was gone at the next read [run]
   A rig light is not editable by writes (the game writes its objects again every frame) [run]: only placed lights, which the feed makes under names of
   their own, are looked up here. Nothing written survives a load of the map: the objects are rebuilt at other addresses [run]. */
#include "map_lights_live.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "map_lights_names.h"

#define MLL_ROOT_VAR 0x84e5e258ull
#define MLL_OFF_GRAPHICS 488u
#define MLL_OFF_MANAGER 2976u
#define MLL_OFF_SEARCH2 0xD0F0u
#define MLL_SLOT 16u
#define MLL_TABLE_MAX 65536u
#define MLL_OBJECT 392u
static const uint64_t kClass[2] = {0x84baadb0ull, 0x84bab3e8ull};   /* indexed by MLL_POINT, MLL_SPOT */

#define O_CLASS 0u
#define O_COLOR 24u
#define O_INTENSITY 40u
#define O_RADIUS 44u
#define O_SCALE 284u
typedef struct Layout {
    int pos, dir, inner, outer, atten, range;   /* offsets, -1: the kind has none */
} Layout;
static const Layout kLayout[2] = {
    /* point */ {336, -1, -1, -1, -1, 348},
    /* spot  */ {332, 344, 356, 360, 364, 368},
};

#define MLL_WATCH_MAX 96
#define MLL_PENDING_MAX 96
#define MLL_PENDING_TICKS 600   /* a queued write whose light is not found waits this many ticks (the map was just loaded), then is dropped */
#define MLL_PROBE_EVERY 15u     /* the watched lights are looked at every this many ticks */
#define MLL_QUIET_TICKS 1800u   /* a quiet() request with no map change following ends after this many ticks (about 30 s of updates) */

typedef struct Watch {
    uint32_t hash;
    char name[ML_NAME_MAX];
    MlLiveLight seen;
    int looked;
} Watch;
typedef struct Pending {
    uint32_t hash;
    int kind;
    uint32_t age;
    MlLiveValues v;
} Pending;

static struct {
    int on, build_ok;
    MlLiveMem mem;
    void (*log)(const char *);
    int off;
    char reason[160];
    uint32_t generation;
    char map[96];
    int last_loading;
    int quiet_req, quiet_shown, trace;   /* quiet_req: asked for by a map change of ours until the next generation; quiet_shown: what was last logged */
    uint32_t quiet_gen, quiet_ticks;
    char quiet_why[96];
    uint64_t table_ptr;
    char scene[96];   /* the scene whose spares are watched */
    Watch watch[MLL_WATCH_MAX];
    int nwatch;
    Pending pend[MLL_PENDING_MAX];
    int npend;
    uint32_t ticks;
    unsigned char taken[2][ML_SPARES];
    volatile char lock;
} G;

static void lock(void) {
    while (__atomic_test_and_set(&G.lock, __ATOMIC_ACQUIRE)) {}
}
static void unlock(void) { __atomic_clear(&G.lock, __ATOMIC_RELEASE); }

static void say(const char *fmt, const char *a, const char *b) {
    char line[320];
    snprintf(line, sizeof line, fmt, a, b);
    if (G.log) G.log(line);
}

/* ---- the chain and the checks ---- */

typedef struct Table {
    const uint8_t *slots;
    uint32_t capacity;
    uint64_t ptr;
} Table;
enum { R_OK, R_ABSENT, R_FAIL };

static int fail(const char *why) {
    if (!G.off) {
        G.off = 1;
        snprintf(G.reason, sizeof G.reason, "%s", why);
        say("map lights live: off until the next map load: %s%s", why, "");
    }
    G.npend = 0;
    return R_FAIL;
}

static int plausible(float f, float limit) { return isfinite(f) && fabsf(f) < limit; }

static uint64_t rd64(const void *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}
static uint32_t rd32(const void *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
static float rdf(const uint8_t *o, unsigned off) {
    float v;
    memcpy(&v, o + off, 4);
    return v;
}

/* The chain to the manager's second search table, every check on the way. R_OK with *t, or R_FAIL (the module is off) */
static int open_table(Table *t) {
    if (!G.on) return R_FAIL;
    if (!G.build_ok) return R_FAIL;
    void *p = G.mem.host(MLL_ROOT_VAR, 8);
    if (!p) return fail("the root variable is not in the game's memory");
    const uint64_t s = rd64(p);
    if (!s || (s & 7)) return fail("the root object's address is not plausible");
    if (!(p = G.mem.host(s + MLL_OFF_GRAPHICS, 8))) return fail("the graphics object is not in the game's memory");
    const uint64_t g = rd64(p);
    if (!g || (g & 7)) return fail("the graphics object's address is not plausible");
    if (!(p = G.mem.host(g + MLL_OFF_MANAGER, 8))) return fail("the light manager's pointer is not in the game's memory");
    const uint64_t mgr = rd64(p);
    if (!mgr || (mgr & 7)) return fail("the light manager's address is not plausible");
    if (!(p = G.mem.host(mgr + MLL_OFF_SEARCH2, 16))) return fail("the manager's search table is not in the game's memory");
    const uint64_t buffer = rd64(p);
    const uint32_t count = rd32((const uint8_t *)p + 8), capacity = rd32((const uint8_t *)p + 12);
    if (!buffer || (buffer & 7) || !capacity || capacity > MLL_TABLE_MAX || count > capacity) return fail("the manager's search table is not plausible");
    const void *slots = G.mem.host(buffer, (uint64_t)capacity * MLL_SLOT);
    if (!slots) return fail("the manager's search table's buffer is not in the game's memory");
    t->slots = slots, t->capacity = capacity, t->ptr = buffer;
    return R_OK;
}

/* The object of a name's hash in the table (a full scan: the table is small and the game's probing is not relied on). want: the kind it must be (MLL_*), or
   -1 for either (the class table says which: *kind_found). R_ABSENT when it is not there; R_FAIL when what is there is not a light of the classes known, or not the
   kind wanted (and the module is off) */
static int find_object(const Table *t, uint32_t hash, int want, int *kind_found, uint8_t **object, uint64_t *address) {
    for (uint32_t i = 0; i < t->capacity; i++) {
        const uint8_t *slot = t->slots + (size_t)i * MLL_SLOT;
        if (rd32(slot) != hash) continue;
        const uint64_t a = rd64(slot + 8);
        if (!a || (a & 7)) return fail("a light's address in the search table is not plausible");
        uint8_t *o = G.mem.host(a, MLL_OBJECT);
        if (!o) return fail("a light's object is not in the game's memory");
        const uint64_t cls = rd64(o + O_CLASS);
        const int kind = cls == kClass[MLL_POINT] ? MLL_POINT : cls == kClass[MLL_SPOT] ? MLL_SPOT : -1;
        if (kind < 0 || (want >= 0 && kind != want)) return fail("a light's object is not of the expected class");
        const Layout *L = &kLayout[kind];
        const float scale = rdf(o, O_SCALE);
        if (!plausible(rdf(o, O_INTENSITY), 1e9f) || rdf(o, O_INTENSITY) < 0 || !plausible(rdf(o, O_RADIUS), 1e6f) || !isfinite(scale) || scale <= 0 || scale > 1e6f ||
            !plausible(rdf(o, (unsigned)L->pos), 1e5f) || !plausible(rdf(o, (unsigned)L->pos + 4), 1e5f) || !plausible(rdf(o, (unsigned)L->pos + 8), 1e5f) ||
            !plausible(rdf(o, O_COLOR), 1e9f) || !plausible(rdf(o, O_COLOR + 4), 1e9f) || !plausible(rdf(o, O_COLOR + 8), 1e9f))
            return fail("a light's present values are not plausible");
        if (L->dir >= 0 && (!plausible(rdf(o, (unsigned)L->dir), 100.0f) || !plausible(rdf(o, (unsigned)L->dir + 4), 100.0f) || !plausible(rdf(o, (unsigned)L->dir + 8), 100.0f)))
            return fail("a spot's present direction is not plausible");
        *object = o, *address = a, *kind_found = kind;
        return R_OK;
    }
    return R_ABSENT;
}

static void read_light(const uint8_t *o, uint64_t address, int kind, MlLiveLight *out) {
    const Layout *L = &kLayout[kind];
    memset(out, 0, sizeof *out);
    out->found = 1, out->object = address, out->kind = kind;
    out->intensity = rdf(o, O_INTENSITY), out->radius = rdf(o, O_RADIUS);
    for (int i = 0; i < 3; i++) out->color[i] = rdf(o, O_COLOR + 4u * (unsigned)i), out->position[i] = rdf(o, (unsigned)L->pos + 4u * (unsigned)i);
    if (L->dir >= 0)
        for (int i = 0; i < 3; i++) out->direction[i] = rdf(o, (unsigned)L->dir + 4u * (unsigned)i);
    if (L->inner >= 0) out->inner_rad = rdf(o, (unsigned)L->inner), out->outer_rad = rdf(o, (unsigned)L->outer), out->attenuation = rdf(o, (unsigned)L->atten);
    out->range = rdf(o, (unsigned)L->range);
    out->exposure = out->intensity > 1e-6f && isfinite(out->range) ? out->range * out->range * 0.3f / out->intensity : 0.0f;
}

/* ---- the units: the editor's values as the object's (the feed's proven forms, host/map_lights_units.h) ---- */

static float luma(const float c[3]) { return 0.29891f * c[0] + 0.58661f * c[1] + 0.11448f * c[2]; }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Which fields of `v` can be written (finite, in range); a value that cannot is left out, never written. The floats of one write: */
typedef struct Plan {
    uint32_t set;
    float intensity, color[4], radius, position[3], direction[3], inner, outer, atten;
} Plan;

static Plan plan_of(const MlLiveValues *v, int kind) {
    Plan p;
    memset(&p, 0, sizeof p);
    if ((v->set & MLL_SET_INTENSITY) && isfinite(v->intensity)) p.set |= MLL_SET_INTENSITY, p.intensity = clampf(v->intensity, 0.0f, 1e7f);
    if ((v->set & MLL_SET_COLOR) && isfinite(v->color[0]) && isfinite(v->color[1]) && isfinite(v->color[2])) {
        float c[3];
        for (int i = 0; i < 3; i++) c[i] = clampf(v->color[i], 0.0f, 1e6f);
        const float l = luma(c);
        p.set |= MLL_SET_COLOR;
        for (int i = 0; i < 3; i++) p.color[i] = l > 1e-6f ? c[i] / l : 0.0f;   /* (stored divided by its luma) */
        p.color[3] = 1.0f;
    }
    if ((v->set & MLL_SET_RADIUS) && isfinite(v->radius)) p.set |= MLL_SET_RADIUS, p.radius = clampf(v->radius, 0.01f, 100.0f);   /* (a point's colour is divided by radius^2) */
    if ((v->set & MLL_SET_POSITION) && plausible(v->position[0], 1e5f) && plausible(v->position[1], 1e5f) && plausible(v->position[2], 1e5f)) {
        p.set |= MLL_SET_POSITION;
        for (int i = 0; i < 3; i++) p.position[i] = v->position[i];
    }
    if (kind == MLL_SPOT) {
        const float len = sqrtf(v->direction[0] * v->direction[0] + v->direction[1] * v->direction[1] + v->direction[2] * v->direction[2]);
        if ((v->set & MLL_SET_DIRECTION) && isfinite(len) && len > 1e-6f) {
            p.set |= MLL_SET_DIRECTION;
            for (int i = 0; i < 3; i++) p.direction[i] = v->direction[i] / len;
        }
        if ((v->set & MLL_SET_CONE) && isfinite(v->inner) && isfinite(v->outer)) {
            float b = clampf(v->outer, 0.0f, 89.0f), a = clampf(v->inner, 0.0f, 89.0f);
            if (a > b) a = b;
            p.set |= MLL_SET_CONE, p.inner = 2.0f * a * 0.017453292519943f, p.outer = 2.0f * b * 0.017453292519943f;   /* (full angles, radians) */
        }
        if ((v->set & MLL_SET_ATTENUATION) && isfinite(v->attenuation)) p.set |= MLL_SET_ATTENUATION, p.atten = clampf(v->attenuation, 0.0f, 1e5f);
    }
    return p;
}

static void put(uint8_t *o, unsigned off, const void *src, size_t n) {
    memcpy(o + off, src, n);
    if (G.mem.wrote) G.mem.wrote(o + off, n);
}

static void write_plan(uint8_t *o, int kind, const Plan *p) {
    if (G.trace) {
        char line[200];
        snprintf(line, sizeof line, "map lights live: tick %u: write kind %d set 0x%x object %p intensity %.3f", G.ticks, kind, p->set, (void *)o, (double)p->intensity);
        if (G.log) G.log(line);
    }
    const Layout *L = &kLayout[kind];
    if (p->set & MLL_SET_INTENSITY) put(o, O_INTENSITY, &p->intensity, 4);
    if (p->set & MLL_SET_COLOR) put(o, O_COLOR, p->color, 16);
    if (p->set & MLL_SET_RADIUS) put(o, O_RADIUS, &p->radius, 4);
    if (p->set & MLL_SET_POSITION) put(o, (unsigned)L->pos, p->position, 12);
    if (p->set & MLL_SET_DIRECTION) put(o, (unsigned)L->dir, p->direction, 12);
    if (p->set & MLL_SET_CONE) put(o, (unsigned)L->inner, &p->inner, 4), put(o, (unsigned)L->outer, &p->outer, 4);
    if (p->set & MLL_SET_ATTENUATION) put(o, (unsigned)L->atten, &p->atten, 4);
}

/* ---- the state ---- */

static void bump(const char *why) {
    G.generation++;
    for (int i = 0; i < G.nwatch; i++) G.watch[i].looked = 0, memset(&G.watch[i].seen, 0, sizeof G.watch[i].seen);
    memset(G.taken, 0, sizeof G.taken);
    G.npend = 0;
    G.table_ptr = 0;
    if (G.off) say("map lights live: on again (%s)%s", why, ""), G.off = 0, G.reason[0] = 0;
}

static Watch *watch_for(const char *name) {
    const uint32_t hash = ml_name_hash(name);
    for (int i = 0; i < G.nwatch; i++)
        if (G.watch[i].hash == hash) return &G.watch[i];
    if (G.nwatch >= MLL_WATCH_MAX) return NULL;
    Watch *w = &G.watch[G.nwatch++];
    memset(w, 0, sizeof *w);
    w->hash = hash;
    snprintf(w->name, sizeof w->name, "%s", name);
    return w;
}

/* The spares of a scene watched (the other scene's watches dropped when the scene changes) */
static void use_scene(const char *scene) {
    if (!strcmp(G.scene, scene)) return;
    snprintf(G.scene, sizeof G.scene, "%s", scene);
    G.nwatch = 0;
    memset(G.taken, 0, sizeof G.taken);
    char name[ML_NAME_MAX];
    for (int k = 0; k < 2; k++)
        for (int n = 0; n < ML_SPARES; n++)
            if (ml_name_spare(scene, k, n, name, sizeof name, NULL)) watch_for(name);
}

void ml_live_init(const MlLiveMem *mem, int build_ok, void (*log)(const char *line)) {
    memset(&G, 0, sizeof G);
    G.mem = *mem, G.log = log, G.build_ok = build_ok, G.on = 1;
    if (!build_ok) snprintf(G.reason, sizeof G.reason, "the game is not the build these addresses are for (e0f3ccfa): lights are not changed live");
    if (log && !build_ok) log("map lights live: off: the game is not the build these addresses are for");
}

static int spare_kind_of(const char *scene, const char *name, int *spot, int *n) {
    char probe[ML_NAME_MAX];
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < ML_SPARES; i++)
            if (ml_name_spare(scene, k, i, probe, sizeof probe, NULL) && !strcmp(probe, name)) return *spot = k, *n = i, 1;
    return 0;
}

static void probe_all(Table *t, int have_table) {
    for (int i = 0; i < G.nwatch; i++) {
        Watch *w = &G.watch[i];
        uint8_t *o;
        uint64_t a;
        if (!have_table) break;
        int kf = -1;
        const int r = find_object(t, w->hash, -1, &kf, &o, &a);
        if (r == R_FAIL) return;
        if (G.trace && G.log) {
            char line[160];
            snprintf(line, sizeof line, "map lights live: tick %u: read %s %s", G.ticks, w->name, r == R_OK ? "found" : "absent");
            G.log(line);
        }
        if (r == R_OK) {
            if (w->looked && w->seen.found && w->seen.object != a) {   /* another address: the map was loaded again */
                bump("a light's object moved: a map load");
                return;
            }
            read_light(o, a, kf, &w->seen);
        } else {
            if (w->looked && w->seen.found) {
                bump("a light's object is gone: a map load");
                return;
            }
            memset(&w->seen, 0, sizeof w->seen);
        }
        w->looked = 1;
    }
}

/* The module's quiet: the queue dropped, nothing of the game's memory read or written (callers hold the lock) */
static void quiet_set(int on, const char *why) {
    if (on == G.quiet_shown) return;
    G.quiet_shown = on;
    char line[200];
    snprintf(line, sizeof line, "map lights live: quiet %s (%s)", on ? "on" : "off", why);
    if (G.log) G.log(line);
    if (on) G.npend = 0;
}

void ml_live_quiet(const char *why) {
    if (!G.on) return;
    lock();
    G.quiet_req = 1, G.quiet_gen = G.generation, G.quiet_ticks = 0, G.npend = 0;
    snprintf(G.quiet_why, sizeof G.quiet_why, "%s", why ? why : "a map change was asked for");
    quiet_set(1, G.quiet_why);
    unlock();
}

void ml_live_trace(int on) { G.trace = on != 0; }

void ml_live_tick(const char *map, int loading, int leaving) {
    if (!G.on) return;
    lock();
    if (map && strcmp(G.map, map)) snprintf(G.map, sizeof G.map, "%s", map), bump("another map");
    if (G.last_loading && !loading) bump("a map was loaded");
    G.last_loading = loading;
    if (G.quiet_req) {   /* (asked for by a map change of ours: over once a new generation was confirmed, or when none followed) */
        if (G.generation != G.quiet_gen) G.quiet_req = 0;
        else if (++G.quiet_ticks > MLL_QUIET_TICKS) G.quiet_req = 0, snprintf(G.quiet_why, sizeof G.quiet_why, "no map change followed");
    }
    const int quiet = loading || leaving || G.quiet_req;
    if (quiet != G.quiet_shown) {
        if (quiet) quiet_set(1, loading ? "a map is loading" : leaving ? "the scene is going away" : G.quiet_why);
        else quiet_set(0, G.generation != G.quiet_gen ? "the next map is loaded" : "nothing followed");
    }
    if (quiet || !G.build_ok || G.off) {
        unlock();
        return;
    }
    G.ticks++;
    Table t;
    const int have = (G.npend || G.nwatch) ? open_table(&t) == R_OK : 0;
    if (have && G.table_ptr && G.table_ptr != t.ptr) {
        bump("the search table moved: a map load");
    } else if (have) {
        G.table_ptr = t.ptr;
        int keep = 0;
        for (int i = 0; i < G.npend && !G.off; i++) {   /* (the queued writes: the object is found in THIS tick through the table and checked in it; nothing cached is written to) */
            Pending *p = &G.pend[i];
            uint8_t *o;
            uint64_t a;
            int kf = -1;
            const int r = find_object(&t, p->hash, p->kind, &kf, &o, &a);
            if (r == R_FAIL) break;
            if (r == R_OK) {
                const Plan plan = plan_of(&p->v, p->kind);
                write_plan(o, p->kind, &plan);
                continue;
            }
            if (++p->age < MLL_PENDING_TICKS) G.pend[keep++] = *p;   /* (not found yet: the map was just loaded) */
        }
        if (!G.off) G.npend = keep;
        if (!G.off && (G.ticks % MLL_PROBE_EVERY == 0 || keep == 0)) probe_all(&t, 1);
    }
    unlock();
}

/* ---- the editor's side ---- */

int ml_live_queue(const char *scene, const char *name, int kind, const MlLiveValues *v) {
    if (!G.on || !G.build_ok || kind < 0 || kind > 1) return 0;
    lock();
    int ok = 0;
    if (!G.off && !G.quiet_shown && !strcmp(G.map, scene)) {   /* (quiet: the queue is dropped and refuses: the editor sends again when it is over) */
        use_scene(scene);
        const uint32_t hash = ml_name_hash(name);
        watch_for(name);
        Pending *p = NULL;
        for (int i = 0; i < G.npend; i++)
            if (G.pend[i].hash == hash && G.pend[i].kind == kind) p = &G.pend[i];
        if (!p && G.npend < MLL_PENDING_MAX) p = &G.pend[G.npend++], memset(p, 0, sizeof *p), p->hash = hash, p->kind = kind;
        if (p) {
            const MlLiveValues *n = v;
            p->age = 0;
            if (n->set & MLL_SET_INTENSITY) p->v.intensity = n->intensity;
            if (n->set & MLL_SET_COLOR) memcpy(p->v.color, n->color, sizeof n->color);
            if (n->set & MLL_SET_POSITION) memcpy(p->v.position, n->position, sizeof n->position);
            if (n->set & MLL_SET_DIRECTION) memcpy(p->v.direction, n->direction, sizeof n->direction);
            if (n->set & MLL_SET_CONE) p->v.inner = n->inner, p->v.outer = n->outer;
            if (n->set & MLL_SET_ATTENUATION) p->v.attenuation = n->attenuation;
            if (n->set & MLL_SET_RADIUS) p->v.radius = n->radius;
            p->v.set |= n->set;
            ok = 1;
        }
    }
    unlock();
    return ok;
}

int ml_live_spare_take(const char *scene, int kind, char *name, size_t cap) {
    if (!G.on || !G.build_ok || kind < 0 || kind > 1) return 0;
    lock();
    int got = 0;
    if (!G.off && !strcmp(G.map, scene)) {
        use_scene(scene);
        for (int n = 0; n < ML_SPARES && !got; n++) {
            char probe[ML_NAME_MAX];
            if (G.taken[kind][n] || !ml_name_spare(scene, kind == MLL_SPOT, n, probe, sizeof probe, NULL)) continue;
            Watch *w = watch_for(probe);
            if (!w || !w->looked || !w->seen.found || w->seen.kind != kind) continue;   /* (a spare whose object is not found is not free) */
            if ((size_t)snprintf(name, cap, "%s", probe) >= cap) continue;
            G.taken[kind][n] = 1, got = 1;
        }
    }
    unlock();
    return got;
}

void ml_live_spare_release(const char *scene, const char *name) {
    if (!G.on) return;
    lock();
    int spot, n;
    if (spare_kind_of(scene, name, &spot, &n)) G.taken[spot ? MLL_SPOT : MLL_POINT][n] = 0;
    unlock();
}

int ml_live_read(const char *scene, const char *name, MlLiveLight *out) {
    memset(out, 0, sizeof *out);
    if (!G.on || !G.build_ok) return 0;
    lock();
    int looked = 0;
    if (!strcmp(G.map, scene)) {
        use_scene(scene);
        Watch *w = watch_for(name);
        if (w && w->looked) *out = w->seen, looked = 1;
    }
    unlock();
    return looked;
}

void ml_live_info(const char *scene, MlLiveInfo *out) {
    memset(out, 0, sizeof *out);
    if (!G.on) { snprintf(out->reason, sizeof out->reason, "off: the map editor is not on"); return; }
    lock();
    out->available = G.build_ok && !G.off, out->off = G.off, out->generation = G.generation, out->loading = G.last_loading || G.quiet_shown;
    snprintf(out->reason, sizeof out->reason, "%s", G.reason);
    if (G.build_ok && !strcmp(G.map, scene)) {
        use_scene(scene);
        for (int k = 0; k < 2; k++)
            for (int n = 0; n < ML_SPARES; n++) {
                char probe[ML_NAME_MAX];
                if (G.taken[k][n] || !ml_name_spare(scene, k == 1, n, probe, sizeof probe, NULL)) continue;
                const Watch *w = watch_for(probe);
                if (w && w->looked && w->seen.found && w->seen.kind == k) out->spares_free[k]++;
            }
    }
    unlock();
}
