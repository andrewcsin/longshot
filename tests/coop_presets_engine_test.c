// The Room rules page's presets (the table gpu/vk/coop_presets.h holds, dumped as text by tests/coop_presets_test.cpp) against the real engine:
// the registry (every rule named is labelled, so it has a row, and in range), the rules each layer reads (the shared world, down but not out, the
// duel's terms), the room's own refusals, and a room signed with each preset's rules through the real charter and acceptance. No game, no network.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "coop_state.c"
#include "coop_arena.h"
#include "coop_downed_room.h"
#include "coop_duel.h"
#include "coop_world.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

enum { MAX_PRESETS = 8, MAX_RULES = 24, CLASSIC = 0, SHARED_WORLD = 1, DOWNED = 2, PVP_QUICK = 3, PVP_NATIVE = 4, PRESETS = 5 };
static struct { int n, id[MAX_RULES], value[MAX_RULES]; } P[MAX_PRESETS];
static int presets, category[COOP_CAT_N];

static void read_dump(const char *path) {
    FILE *f = fopen(path, "r");
    char word[16];
    int named = 0;
    CHECK(f);
    while (fscanf(f, "%15s", word) == 1) {
        if (!strcmp(word, "categories")) {
            for (int i = 0; i < COOP_CAT_N; i++) CHECK(fscanf(f, "%d", &category[i]) == 1);
        } else if (!strcmp(word, "preset")) {
            int p, n;
            CHECK(fscanf(f, "%d %d", &p, &n) == 2 && p == presets && p < MAX_PRESETS && n >= 0 && n <= MAX_RULES);
            P[presets++].n = n, named = 0;
        } else if (!strcmp(word, "rule")) {
            int p, id, value;
            CHECK(fscanf(f, "%d %d %d", &p, &id, &value) == 3 && p == presets - 1 && named < P[p].n);
            P[p].id[named] = id, P[p].value[named++] = value;
        } else CHECK(0);
    }
    fclose(f);
    CHECK(presets == PRESETS);
}

// What a preset names, as the documentation prints it (docs/coop.md, "Room presets"): the whole of the spec, so a change to the table is a change to this list
static const struct { int n, rule[16][2]; } golden[PRESETS] = {
    {0, {{0}}},
    {3, {{48, 3}, {51, 1}, {52, 1}}},
    {6, {{56, 1}, {58, 45}, {59, 30}, {61, 1}, {62, 12}, {99, 67}}},
    {14, {{80, 1}, {16, 1}, {18, 200}, {19, 1}, {20, 700}, {21, 0}, {31, 5}, {34, 3}, {35, 0}, {36, 0}, {37, 1}, {38, 0}, {39, 0}, {97, 1}}},
    {14, {{80, 1}, {16, 1}, {18, 100}, {19, 1}, {20, 700}, {21, 0}, {31, 10}, {34, 3}, {35, 0}, {36, 0}, {37, 1}, {38, 0}, {39, 0}, {97, 1}}},
};
// The bits of rule 48 no preset signs: the boss (Queen Gohma) has run in fixtures and in test games only, and a game stopped after her death by the
// room's request in every such run (docs/coop.md). Move this when a pair of games has run her clean, with the table's 3 -> 35.
#define UNPROVEN_WORLD_BITS COOP_WORLD_BOSSES

static int named_value(int p, int id, int *value) {
    for (int i = 0; i < P[p].n; i++)
        if (P[p].id[i] == id) return *value = P[p].value[i], 1;
    return 0;
}

// The page a preset makes, as the engine reads it: the registry's defaults, the categories of the table, the rules it names over them (what the maker's game
// signs: oot_coop.c read_rules reads each labelled row from the options file, and a rule without a row from the file as it is: the default here)
static CoopRules rules_of(int p) {
    CoopRules r;
    coop_rules_default(&r);
    for (int c = 0; c < COOP_CAT_N; c++) r.mode[c] = (uint8_t)category[c];
    for (int i = 0; i < P[p].n; i++) CHECK(coop_feature_set(&r, P[p].id[i], P[p].value[i]));
    r.epoch = 3;
    return r;
}
static int value_of(const CoopRules *r, int id) { int v = 0; CHECK(coop_feature_present(r, id, &v)); return v; }

static void table_cases(void) {
    CoopRules defaults;
    coop_rules_default(&defaults);
    for (int c = 0; c < COOP_CAT_N; c++) CHECK(category[c] == defaults.mode[c]);   // a preset leaves the categories as the engine's defaults have them
    for (int p = 0; p < PRESETS; p++) {
        CHECK(P[p].n == golden[p].n);
        for (int i = 0; i < golden[p].n; i++) {
            int v = -999;
            CHECK(named_value(p, golden[p].rule[i][0], &v) && v == golden[p].rule[i][1]);
        }
        for (int i = 0; i < P[p].n; i++) {
            const CoopFeatureRule *d = coop_feature_definition(P[p].id[i]);
            for (int k = 0; k < i; k++) CHECK(P[p].id[k] != P[p].id[i]);
            CHECK(d && d->name && d->name[0]);   // labelled: the Room rules page has a row for it, which is what a preset sets
            CHECK(P[p].value[i] >= d->lo && P[p].value[i] <= d->hi);
        }
    }
    // the page as a vector of the labelled rules (what the menu's rows hold): pairwise different, and Classic's is the registry's defaults
    for (int p = 0; p < PRESETS; p++)
        for (int q = p + 1; q < PRESETS; q++) {
            int same = 1;
            for (int i = 0; coop_feature_at(i); i++) {
                const CoopFeatureRule *d = coop_feature_at(i);
                int a = d->def, b = d->def;
                if (!d->name || !d->name[0]) continue;
                named_value(p, d->id, &a), named_value(q, d->id, &b);
                same &= a == b;
            }
            CHECK(!same);
        }
    CHECK(P[CLASSIC].n == 0);
}

static void reading_cases(void) {
    // the shared world: bits the build acts on and has run; difficulty and damage with a bit they need
    for (int p = 0; p < PRESETS; p++) {
        CoopRules r = rules_of(p);
        const int world = value_of(&r, COOP_RULE_WORLD);
        CHECK((world & ~COOP_WORLD_SUPPORTED) == 0 && (world & UNPROVEN_WORLD_BITS) == 0);
        CHECK(coop_world_rule_bits(&r) == (unsigned)world);   // what the layer acts on is what the preset signed
        if (value_of(&r, COOP_RULE_DIFFICULTY) == 1) CHECK(world & COOP_WORLD_ENEMIES);   // (rule 51: "needs bit 2")
        if (value_of(&r, COOP_RULE_DAMAGE) == 1) CHECK(world & (COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES));   // (rule 52: "needs bit 2 or 32")
        CHECK(world == (p == SHARED_WORLD ? COOP_WORLD_BREAKABLES | COOP_WORLD_ENEMIES : 0));
        CHECK(value_of(&r, COOP_RULE_DIFFICULTY) == (p == SHARED_WORLD) && value_of(&r, COOP_RULE_DAMAGE) == (p == SHARED_WORLD));
        // presence: only bits the build has, and a revive needs exact positions (bodies) and the place
        const int presence = value_of(&r, COOP_RULE_PRESENCE);
        CHECK((presence & ~COOP_PRESENCE_SUPPORTED) == 0);
        const int downed = value_of(&r, COOP_RULE_DOWNED) == 1 || value_of(&r, COOP_RULE_DOWNED_SPECTATE) == 1;
        if (downed) CHECK((presence & COOP_PRESENCE_BODIES) == COOP_PRESENCE_BODIES && (presence & COOP_PRESENCE_PLACE) &&
                          (coop_presence_permissions(&r) & COOP_PRESENCE_BODIES) == COOP_PRESENCE_BODIES);
        else CHECK(presence == 0);
        // down but not out, as the layer's own reader takes it
        const CoopDownedRules d = coop_downed_room_rules(&r);
        CHECK(!!d.on == (p == DOWNED) && !!d.spectate == (p == DOWNED));
        if (p == DOWNED) CHECK(d.bleed_s == 45 && d.revive_tenths == 30 && d.revive_life == 12);
        // the room's mode and the combat rule that must agree with it (host/coop_state.c refusal_text)
        const int mode = value_of(&r, COOP_RULE_ROOM_MODE), pvp = p == PVP_QUICK || p == PVP_NATIVE;
        CHECK(mode == (pvp ? COOP_ROOM_PVP_SETUP : COOP_ROOM_COOP));
        CHECK(value_of(&r, 16) == (pvp ? 1 : 0));
        CHECK(value_of(&r, 30) == 0 && value_of(&r, COOP_RULE_WARP) == 0 && value_of(&r, COOP_RULE_SOCIAL) == 0 && value_of(&r, COOP_RULE_CLOCK) == 0 &&
              value_of(&r, COOP_RULE_SCENES) == 0 && value_of(&r, COOP_RULE_NAMES) == 1);   // nothing a preset has no word for is turned on or off
        CoopRules again = r;
        CHECK(coop_rules_normalize(&again) == 0 && !memcmp(&again, &r, sizeof r));   // a page the engine can run as it is
    }
}

static CoopArena arena(void) {
    CoopArena a = {.version = 1, .id = 1, .vertices = 4, .environment = COOP_ARENA_CLEAR,
        .spawn = {{0, 0, -2, 0}, {0, 0, 2, 3.141592654f}}, .ymin = -1, .ymax = 1, .margin = .1f,
        .boundary = {{-10, -10}, {10, -10}, {10, 10}, {-10, 10}}};
    memset(a.build, 1, 20), memset(a.variant, 2, 32), memset(a.source, 3, 32), memset(a.survey, 4, 32);
    strcpy(a.map, "synthetic-fixture");
    return a;
}

static void duel_cases(void) {
    // The duel's own judge of the signed terms: the PvP presets give everything it requires of a room but the sword-practice kit, which has no row (a hidden
    // draft key: the maker writes it by hand); with the kit's three rules (age 0, catalog 1, mask 3) it accepts them, and its numbers are the preset's.
    for (int p = 0; p < PRESETS; p++) {
        CoopRules r = rules_of(p);
        const CoopArena a = arena();
        const uint8_t members[2] = {1, 2};
        const uint64_t sessions[2] = {101, 202};
        CoopDuelTerms t;
        CHECK(!coop_duel_terms(&t, &r, &a, 1, 33, members, sessions));   // no kit rule signed: the duel refuses (and a Co-op room refuses anyway)
        CHECK(coop_feature_set(&r, 32, 0) && coop_feature_set(&r, 83, 1) && coop_feature_set(&r, 40, 3));
        if (p != PVP_QUICK && p != PVP_NATIVE) {
            CHECK(!coop_duel_terms(&t, &r, &a, 1, 33, members, sessions));
            continue;
        }
        CHECK(coop_duel_terms(&t, &r, &a, 1, 33, members, sessions));
        CHECK(t.hearts == (p == PVP_QUICK ? 5 : 10) && t.damage_percent == (p == PVP_QUICK ? 200 : 100) && t.grace_ms == 700 && t.rounds == 3);
    }
}

// a room signed with the page, through the real charter, and read by another game
static uint8_t packet[COOP_MAX_MESSAGE];
static size_t packet_size;
static int capture(int to, uint8_t kind, const uint8_t *b, size_t n, void *user) {
    (void)to, (void)user;
    if (kind == COOP_K_DIGEST) {
        CHECK(n <= sizeof packet);
        memcpy(packet, b, n), packet_size = n;
    }
    return 1;
}
static CoopSync *make(int id) {
    CoopSync *s = coop_sync_new((uint64_t)id, 123);
    uint8_t seed[32] = {0};
    seed[0] = (uint8_t)id;
    coop_sync_seed(s, seed);
    coop_sync_name(s, id == 1 ? "Maker" : "Joiner");
    const int ids[] = {1, 2};
    const uint64_t sessions[] = {101, 202};
    coop_sync_room(s, "K7XG2MRTB9DHW4PZ5N", id, ids, sessions, 2, 1, 1000);
    coop_sync_rebind(s);
    return s;
}
static void deliver(CoopSync *a, CoopSync *b) {
    packet_size = 0;
    send_digest(a, b->self, capture, NULL);
    CHECK(packet_size);
    packet[0] = 5;
    coop_sync_receive(b, a->self, COOP_K_DIGEST, packet, packet_size, 2000);
}
static void room_cases(void) {
    for (int p = 0; p < PRESETS; p++) {
        CoopSync *a = make(1), *b = make(2);
        CoopRules mine = rules_of(p), want = rules_of(p);
        CoopOffer offer;
        mine.epoch = 0;
        coop_sync_settings(a, &mine, 1);
        originate(a);
        deliver(a, b), deliver(b, a);
        CHECK(coop_sync_offer(b, &offer, 8000) && !offer.refusal[0]);   // the room's own refusals have nothing to say of any preset
        for (int c = 0; c < COOP_CAT_N; c++) CHECK(offer.rules.mode[c] == want.mode[c]);
        for (int i = 0; coop_feature_at(i); i++) CHECK(coop_feature_rule(&offer.rules, coop_feature_at(i)->id) == coop_feature_rule(&want, coop_feature_at(i)->id));
        CHECK(offer.rules.features.count == want.features.count);   // the preset signs exactly the page, no more, no fewer
        CHECK(coop_sync_accept(b, offer.token));
        coop_sync_copied(b, 1);
        CHECK(!!coop_sync_open(b) == (p != PVP_QUICK && p != PVP_NATIVE));   // a Co-op room opens the progress gate; a PvP setup room never does
        coop_sync_free(a), coop_sync_free(b);
    }
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    read_dump(argv[1]);
    table_cases();
    reading_cases();
    duel_cases();
    room_cases();
    puts("PASS: every rule a preset names is labelled and in range; the shared world, down but not out, the duel's terms and the room's refusals read each preset as designed; a room signed with each is offered and accepted as such");
    return 0;
}
