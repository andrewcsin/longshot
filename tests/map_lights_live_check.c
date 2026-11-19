/* The live module (host/map_lights_live.c) on an invented guest memory image laid out by the notes' offsets: the lookup through the chain and the second search
   table, each refusal (and that it then writes nothing and is off until the next load), every field landing at its offset, the colour and luma conversion, the
   cone's full angles, the queue's merging, nothing written while loading, the spares, a map load noticed by an object that moved. No game, no data of the game. */
#include "map_lights_live.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "map_lights_names.h"

#define CHECK(name, cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

/* the image: guest addresses 0x84e00000 .. +4 MB; the root variable, the objects, the manager and the table are laid out inside it */
#define IMG_BASE 0x84e00000ull
#define IMG_SIZE 0x400000u
static uint8_t *img;
static unsigned writes, host_calls;   /* host_calls: every look at the image: none while the module is quiet */
static char lastlog[320];

static void *peek(uint64_t addr, uint64_t size) {   /* (the test's own looks at the image: not counted) */
    if (addr < IMG_BASE || addr + size > IMG_BASE + IMG_SIZE || addr + size < addr) return NULL;
    return img + (addr - IMG_BASE);
}
static void *host(uint64_t addr, uint64_t size) {
    host_calls++;
    if (addr < IMG_BASE || addr + size > IMG_BASE + IMG_SIZE || addr + size < addr) return NULL;
    return img + (addr - IMG_BASE);
}
static void wrote(void *p, size_t n) { (void)p, (void)n, writes++; }
static void logger(const char *line) { snprintf(lastlog, sizeof lastlog, "%s", line); }

static void w64(uint64_t a, uint64_t v) { memcpy(peek(a, 8), &v, 8); }
static void w32(uint64_t a, uint32_t v) { memcpy(peek(a, 4), &v, 4); }
static void wf(uint64_t a, float v) { memcpy(peek(a, 4), &v, 4); }
static float rf(uint64_t a) { float v; memcpy(&v, peek(a, 4), 4); return v; }

#define ROOT 0x84e5e258ull
#define S_OBJ 0x84e10000ull
#define G_OBJ 0x84e11000ull
#define MGR 0x84e20000ull
#define TABLE 0x84e30000ull
#define CAP 64u
#define SPOT_A 0x84e40000ull
#define POINT_A 0x84e40400ull
#define SPARE_SPOT0 0x84e40800ull
#define SPARE_POINT0 0x84e40c00ull
#define CLASS_POINT 0x84baadb0ull
#define CLASS_SPOT 0x84bab3e8ull

static void enter(uint32_t hash, uint64_t obj) {   /* a slot at hash % CAP, probing on */
    uint32_t i = hash % CAP;
    while (*(uint32_t *)peek(TABLE + 16ull * i, 4)) i = (i + 1) % CAP;
    w32(TABLE + 16ull * i, hash), w64(TABLE + 16ull * i + 8, obj);
}
static void make_object(uint64_t a, int spot, float intensity, float x, float y, float z) {
    memset(peek(a, 392), 0, 392);
    w64(a, spot ? CLASS_SPOT : CLASS_POINT);
    wf(a + 24, 1), wf(a + 28, 1), wf(a + 32, 1), wf(a + 36, 1), wf(a + 40, intensity), wf(a + 44, 0.1f), wf(a + 284, 1);
    const unsigned pos = spot ? 332 : 336;
    wf(a + pos, x), wf(a + pos + 4, y), wf(a + pos + 8, z);
    if (spot) wf(a + 344, 0), wf(a + 348, -1), wf(a + 352, 0);
    wf(a + (spot ? 368 : 348), 3.0f);   /* a derived range */
}
static uint32_t hash_of(const char *scene, const char *id) {
    char name[ML_NAME_MAX];
    uint32_t h;
    ml_name_user(scene, id, name, sizeof name, &h);
    return h;
}
static void build(void) {
    memset(img, 0, IMG_SIZE);
    w64(ROOT, S_OBJ), w64(S_OBJ + 488, G_OBJ), w64(G_OBJ + 2976, MGR);
    w64(MGR + 0xD0F0, TABLE), w32(MGR + 0xD0F0 + 8, 4), w32(MGR + 0xD0F0 + 12, CAP);
    make_object(SPOT_A, 1, 500, 1, 2, 3), make_object(POINT_A, 0, 200, 4, 5, 6);
    make_object(SPARE_SPOT0, 1, 0, 0, -10000, 0), make_object(SPARE_POINT0, 0, 0, 0, -10000, 0);
    char name[ML_NAME_MAX];
    uint32_t h;
    enter(hash_of("Scene", "u1"), SPOT_A), enter(hash_of("Scene", "u2"), POINT_A);
    ml_name_spare("Scene", 1, 0, name, sizeof name, &h), enter(h, SPARE_SPOT0);
    ml_name_spare("Scene", 0, 0, name, sizeof name, &h), enter(h, SPARE_POINT0);
}
static void start(int build_ok) {
    static const MlLiveMem mem = {host, wrote};
    build();
    writes = 0, lastlog[0] = 0;
    ml_live_init(&mem, build_ok, logger);
    ml_live_tick("Scene", 0, 0);
}
static void tick(int n) {
    for (int i = 0; i < n; i++) ml_live_tick("Scene", 0, 0);
}
static int near(float a, float b) { return fabsf(a - b) <= 1e-4f * (1.0f + fabsf(b)); }

int main(void) {
    img = calloc(1, IMG_SIZE);
    char name[ML_NAME_MAX];
    ml_name_user("Scene", "u1", name, sizeof name, NULL);
    MlLiveInfo info;
    MlLiveLight l;

    // ---- another build: off, says so, writes nothing ----
    start(0);
    MlLiveValues v;
    memset(&v, 0, sizeof v);
    v.set = MLL_SET_INTENSITY, v.intensity = 7;
    CHECK("another build: no queue", !ml_live_queue("Scene", name, MLL_SPOT, &v));
    ml_live_info("Scene", &info);
    CHECK("another build: not available", !info.available && strstr(info.reason, "build") && strstr(lastlog, "not the build"));
    tick(50);
    CHECK("another build: nothing written", writes == 0 && near(rf(SPOT_A + 40), 500));

    // ---- the supported build: every field at its offset ----
    start(1);
    memset(&v, 0, sizeof v);
    v.set = MLL_SET_INTENSITY | MLL_SET_COLOR | MLL_SET_POSITION | MLL_SET_DIRECTION | MLL_SET_CONE | MLL_SET_ATTENUATION | MLL_SET_RADIUS;
    v.intensity = 750, v.color[0] = 1, v.color[1] = 0.25f, v.color[2] = 0, v.position[0] = 10, v.position[1] = 11, v.position[2] = 12;
    v.direction[0] = 0, v.direction[1] = -2, v.direction[2] = 0, v.inner = 20, v.outer = 40, v.attenuation = 0.5f, v.radius = 0.3f;
    CHECK("queued", ml_live_queue("Scene", name, MLL_SPOT, &v));
    CHECK("nothing yet: queued only", writes == 0 && near(rf(SPOT_A + 40), 500));
    tick(1);
    const float luma = 0.29891f * 1 + 0.58661f * 0.25f;
    CHECK("intensity at +40", near(rf(SPOT_A + 40), 750));
    CHECK("colour divided by its luma at +24, 1.0 after", near(rf(SPOT_A + 24), 1 / luma) && near(rf(SPOT_A + 28), 0.25f / luma) && near(rf(SPOT_A + 32), 0) && near(rf(SPOT_A + 36), 1));
    CHECK("radius at +44", near(rf(SPOT_A + 44), 0.3f));
    CHECK("position at +332", near(rf(SPOT_A + 332), 10) && near(rf(SPOT_A + 336), 11) && near(rf(SPOT_A + 340), 12));
    CHECK("direction normalised at +344", near(rf(SPOT_A + 344), 0) && near(rf(SPOT_A + 348), -1) && near(rf(SPOT_A + 352), 0));
    CHECK("full angles in radians at +356, +360", near(rf(SPOT_A + 356), 40 * 0.017453292f) && near(rf(SPOT_A + 360), 80 * 0.017453292f));
    CHECK("attenuation at +364", near(rf(SPOT_A + 364), 0.5f));
    CHECK("the range is never written", near(rf(SPOT_A + 368), 3.0f));
    CHECK("the scale is never written", near(rf(SPOT_A + 284), 1));
    CHECK("not written outside the fields", near(rf(SPOT_A + 372), 0) && near(rf(SPOT_A + 376), 0));
    // (a point: its position is at +336, and no spot field is touched)
    ml_name_user("Scene", "u2", name, sizeof name, NULL);
    v.set = MLL_SET_INTENSITY | MLL_SET_POSITION | MLL_SET_DIRECTION | MLL_SET_CONE | MLL_SET_ATTENUATION;
    v.intensity = 55;
    CHECK("queued a point", ml_live_queue("Scene", name, MLL_POINT, &v));
    tick(1);
    CHECK("a point: intensity and position at +336", near(rf(POINT_A + 40), 55) && near(rf(POINT_A + 336), 10) && near(rf(POINT_A + 340), 11) && near(rf(POINT_A + 344), 12) &&
                                                      near(rf(POINT_A + 348), 3.0f) && near(rf(POINT_A + 356), 0));
    // ---- the read side ----
    tick(20);
    CHECK("read", ml_live_read("Scene", name, &l) && l.found && l.object == POINT_A && near(l.intensity, 55) && near(l.range, 3.0f) && near(l.exposure, 9.0f * 0.3f / 55));
    CHECK("the class table says the kind", l.kind == MLL_POINT);
    CHECK("another scene: not read", !ml_live_read("Other", name, &l));
    CHECK("the scene must be the map's", !ml_live_queue("Other", name, MLL_POINT, &v));

    // ---- the queue merges: the latest value of a field wins, the others stay ----
    ml_name_user("Scene", "u1", name, sizeof name, NULL);
    memset(&v, 0, sizeof v);
    v.set = MLL_SET_INTENSITY, v.intensity = 1;
    ml_live_queue("Scene", name, MLL_SPOT, &v);
    v.intensity = 2;
    ml_live_queue("Scene", name, MLL_SPOT, &v);
    v.set = MLL_SET_RADIUS, v.radius = 0.2f;
    ml_live_queue("Scene", name, MLL_SPOT, &v);
    writes = 0;
    tick(1);
    CHECK("merged into one write", near(rf(SPOT_A + 40), 2) && near(rf(SPOT_A + 44), 0.2f) && writes == 2);
    // ---- black and bad numbers ----
    memset(&v, 0, sizeof v);
    v.set = MLL_SET_COLOR | MLL_SET_INTENSITY | MLL_SET_POSITION;
    v.intensity = NAN, v.position[0] = 1e9f;
    ml_live_queue("Scene", name, MLL_SPOT, &v);
    tick(1);
    CHECK("black is stored as zeros, a NaN intensity and a far position are not written", near(rf(SPOT_A + 24), 0) && near(rf(SPOT_A + 40), 2) && near(rf(SPOT_A + 332), 10));
    // ---- an intensity of 0 is the off form ----
    memset(&v, 0, sizeof v);
    v.set = MLL_SET_INTENSITY;
    ml_live_queue("Scene", name, MLL_SPOT, &v);
    tick(1);
    CHECK("intensity 0", near(rf(SPOT_A + 40), 0));

    // ---- nothing while loading ----
    memset(&v, 0, sizeof v);
    v.set = MLL_SET_INTENSITY, v.intensity = 9;
    ml_live_queue("Scene", name, MLL_SPOT, &v);
    writes = 0;
    ml_live_tick("Scene", 1, 0);
    ml_live_tick("Scene", 1, 0);
    CHECK("nothing written while loading", writes == 0 && near(rf(SPOT_A + 40), 0));
    ml_live_tick("Scene", 0, 0);   /* (the load ended: a new map: the queue is dropped, the editor writes again) */
    ml_live_info("Scene", &info);
    CHECK("a load changes the generation", info.generation >= 1 && writes == 0);

    // ---- the spares ----
    start(1);
    ml_live_info("Scene", &info);   /* (the scene's spares are watched from the first ask) */
    tick(20);
    ml_live_info("Scene", &info);
    CHECK("one free spare of each kind", info.available && info.spares_free[MLL_SPOT] == 1 && info.spares_free[MLL_POINT] == 1);
    char spare[ML_NAME_MAX];
    CHECK("take a spot", ml_live_spare_take("Scene", MLL_SPOT, spare, sizeof spare) && strstr(spare, "SpareSpot00"));
    CHECK("none left", !ml_live_spare_take("Scene", MLL_SPOT, spare, sizeof spare));
    ml_live_info("Scene", &info);
    CHECK("counted", info.spares_free[MLL_SPOT] == 0 && info.spares_free[MLL_POINT] == 1);
    ml_name_spare("Scene", 1, 0, name, sizeof name, NULL);
    ml_live_spare_release("Scene", name);
    ml_live_info("Scene", &info);
    CHECK("released", info.spares_free[MLL_SPOT] == 1);
    memset(&v, 0, sizeof v);
    v.set = MLL_SET_INTENSITY | MLL_SET_POSITION, v.intensity = 300, v.position[0] = 5, v.position[1] = 6, v.position[2] = 7;
    CHECK("a spare is written like any light", ml_live_queue("Scene", name, MLL_SPOT, &v));
    tick(1);
    CHECK("the spare's object", near(rf(SPARE_SPOT0 + 40), 300) && near(rf(SPARE_SPOT0 + 332), 5));

    // ---- a map load noticed by an object that moved ----
    ml_live_info("Scene", &info);
    const uint32_t before = info.generation;
    uint8_t *tmp = malloc(392);
    memcpy(tmp, host(SPOT_A, 392), 392);
    memcpy(host(0x84e41000ull, 392), tmp, 392);   /* (the object rebuilt at another address) */
    free(tmp);
    char n1[ML_NAME_MAX];
    uint32_t h1;
    ml_name_user("Scene", "u1", n1, sizeof n1, &h1);
    ml_live_read("Scene", n1, &l);   /* (watched) */
    tick(20);
    CHECK("looked at", ml_live_read("Scene", n1, &l) && l.found && l.object == SPOT_A);
    ml_live_info("Scene", &info);
    CHECK("no load yet", info.generation == before);
    for (uint32_t i = 0; i < CAP; i++)
        if (*(uint32_t *)peek(TABLE + 16ull * i, 4) == h1) w64(TABLE + 16ull * i + 8, 0x84e41000ull);
    tick(16);
    ml_live_info("Scene", &info);
    CHECK("the moved object is a load", info.generation > before);

    // ---- every refusal: nothing written, off until the next load, one line ----
    int refused = 0;
    for (int k = 0; k < 9; k++) {
        start(1);
        tick(20);
        memset(&v, 0, sizeof v);
        v.set = MLL_SET_INTENSITY, v.intensity = 123;
        ml_name_user("Scene", "u1", name, sizeof name, NULL);
        switch (k) {
        case 0: w64(ROOT, 0); break;                                   /* the root object's pointer is null */
        case 1: w64(ROOT, 0x10); break;                                /* outside the game's memory */
        case 2: w64(S_OBJ + 488, 0x1000); break;                       /* the graphics object outside */
        case 3: w64(G_OBJ + 2976, 0xFFFFFFFF00000000ull); break;       /* the manager outside */
        case 4: w32(MGR + 0xD0F0 + 12, 0); break;                      /* the table's capacity 0 */
        case 5: w32(MGR + 0xD0F0 + 12, 1u << 20); break;               /* the table's capacity beyond the limit */
        case 6: w64(SPOT_A, 0x84baadb0ull); break;                     /* the object's class is not a spot's */
        case 7: wf(SPOT_A + 332, NAN); break;                          /* a present position is not finite */
        default: wf(SPOT_A + 40, -5.0f); break;                        /* a present intensity is not plausible */
        }
        ml_live_queue("Scene", name, MLL_SPOT, &v);
        const float before_intensity = rf(SPOT_A + 40);
        writes = 0;
        tick(3);
        ml_live_info("Scene", &info);
        CHECK("refused: nothing written", writes == 0 && near(rf(SPOT_A + 40), before_intensity));
        CHECK("refused: off with a reason", info.off && !info.available && info.reason[0] && strstr(lastlog, "off until the next map load"));
        CHECK("refused: the queue is closed", !ml_live_queue("Scene", name, MLL_SPOT, &v));
        // (the next map load switches it on again)
        build();
        ml_live_tick("Scene", 1, 0);
        ml_live_tick("Scene", 0, 0);
        ml_live_info("Scene", &info);
        CHECK("on again after a load", info.available && !info.off);
        refused++;
    }
    CHECK("all refusals run", refused == 9);
    // ---- a write of the wrong kind is refused like any failed check ----
    start(1);
    tick(20);
    ml_name_user("Scene", "u2", name, sizeof name, NULL);
    memset(&v, 0, sizeof v);
    v.set = MLL_SET_INTENSITY, v.intensity = 5;
    ml_live_queue("Scene", name, MLL_SPOT, &v);   /* (u2 is a point) */
    writes = 0;
    tick(3);
    ml_live_info("Scene", &info);
    CHECK("the wrong kind: off, nothing written", info.off && writes == 0 && near(rf(POINT_A + 40), 200));
    // ---- a light that is not there is not a refusal ----
    start(1);
    tick(20);
    memset(&v, 0, sizeof v);
    v.set = MLL_SET_INTENSITY, v.intensity = 1;
    CHECK("an unknown light queues", ml_live_queue("Scene", "ML_Scene_u99", MLL_SPOT, &v));
    tick(30);
    ml_live_info("Scene", &info);
    CHECK("not found is not a refusal", info.available && !info.off && ml_live_read("Scene", "ML_Scene_u99", &l) && !l.found);
    // ---- QUIET: a map change of ours (quiet first, then ask the game), the game's own early sign, and how long it lasts ----
    ml_name_user("Scene", "u1", name, sizeof name, NULL);   /* (the spot) */
    start(1);
    tick(20);
    memset(&v, 0, sizeof v);
    v.set = MLL_SET_INTENSITY, v.intensity = 33;
    CHECK("quiet: queued before the request", ml_live_queue("Scene", name, MLL_SPOT, &v));
    ml_live_quiet("a reload was asked for");   /* (the reload and the pending write in the SAME tick: quiet drops the queue first) */
    CHECK("quiet: says so, always", strstr(lastlog, "quiet on"));
    unsigned calls = host_calls;
    writes = 0;
    tick(1);
    CHECK("quiet: the pending write is not written", writes == 0 && near(rf(SPOT_A + 40), 500));
    CHECK("quiet: the game's memory is not looked at", host_calls == calls);
    CHECK("quiet: no queue while it lasts", !ml_live_queue("Scene", name, MLL_SPOT, &v));
    ml_live_info("Scene", &info);
    CHECK("quiet: the editor is told a map is changing", info.loading);
    tick(300);
    CHECK("quiet lasts without a new generation", writes == 0 && host_calls == calls && !ml_live_queue("Scene", name, MLL_SPOT, &v));
    ml_live_tick("Scene", 1, 0);   /* (the map goes: loading) */
    ml_live_tick("Scene", 1, 0);
    CHECK("quiet through the load", writes == 0 && host_calls == calls);
    ml_live_tick("Scene", 0, 0);   /* (the next map is loaded: a new generation) */
    CHECK("quiet off at the new generation, said", strstr(lastlog, "quiet off") && ml_live_queue("Scene", name, MLL_SPOT, &v));
    tick(3);
    CHECK("after quiet: the write is found in its own tick and written", writes > 0 && near(rf(SPOT_A + 40), 33));

    start(1);   // the early sign (the game starts a map change itself): nothing after it, the queue dropped
    tick(20);
    memset(&v, 0, sizeof v);
    v.set = MLL_SET_INTENSITY, v.intensity = 44;
    ml_live_queue("Scene", name, MLL_SPOT, &v);
    calls = host_calls, writes = 0;
    ml_live_tick("Scene", 0, 1);
    ml_live_tick("Scene", 0, 1);
    CHECK("early sign: nothing written, nothing looked at", writes == 0 && host_calls == calls && strstr(lastlog, "quiet on"));
    CHECK("early sign: no queue", !ml_live_queue("Scene", name, MLL_SPOT, &v));
    ml_live_tick("Scene", 0, 0);   /* (the sign went without a map change, e.g. a cutscene ended) */
    CHECK("early sign over: quiet off", strstr(lastlog, "quiet off"));
    tick(3);
    CHECK("the dropped write is gone: the saved file has it", writes == 0 && near(rf(SPOT_A + 40), 500));
    v.intensity = 55;
    CHECK("queued again after it", ml_live_queue("Scene", name, MLL_SPOT, &v));
    tick(1);
    CHECK("written again", near(rf(SPOT_A + 40), 55));

    start(1);   // a request that no map change follows ends by itself
    tick(5);
    ml_live_quiet("a teleport was asked for");
    tick(1801);
    ml_live_tick("Scene", 0, 0);
    CHECK("a request with no map change ends", strstr(lastlog, "quiet off") && ml_live_queue("Scene", name, MLL_SPOT, &v));
    puts("ok");
    free(img);
    return 0;
}
