/* The native duel adapter (host/oot_coop_pvp.c, from PVP_BUILD to its end, included by tests/test_oot_coop_pvp.py as
   OOT_COOP_PVP_BODY) on a fake guest memory with a made-up Link, equipment, shield, life component and held sword, a
   made-up room, a made-up remote body and the production duel engine and observer. The only things the fixture lets the
   adapter do to the game are its own stand-ins for the placement call; the body has no recomp_store at all, so a native write
   by the adapter would not even link. A peer game is simulated with the game-free CoopPvp, over a lossless message wire. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32   /* (the Windows CRT has no setenv/unsetenv: _putenv_s, and "" removes the variable) */
static int setenv(const char *name, const char *value, int overwrite) {
    return !overwrite && getenv(name) ? 0 : _putenv_s(name, value);
}
static int unsetenv(const char *name) { return _putenv_s(name, ""); }
#endif

#include "coop.h"
#include "coop_pvp.h"
#include "coop_state.h"
#include "../gpu/vk/vk_api.h"
#include "../gpu/vk/compat/longshot_env.h"

static unsigned checks;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

typedef struct { uint64_t x[32]; uint64_t pc; uint64_t vreg[32][2]; } Ctx;
typedef void (*A64Fn)(Ctx *);
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static int TryAcquireSRWLockExclusive(SRWLOCK *l) { (void)l; return 1; }
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; }
/* the copy of oot_coop_warp.h's struct (the runner checks the header still says exactly this) */
typedef struct {
    char map[80];
    float pos[3];
    int event, loading, child, safe, travelling;
} OotCoopWarpLocal;

/* ---- guest memory: 1 MB at BASE */
enum { BASE = 0x20000000, SIZE = 0x100000 };
static uint8_t mem[SIZE];
static unsigned reads;
static void *hos_guest_range(uint64_t a, uint64_t n) {
    reads++;
    return a >= BASE && n <= SIZE && a - BASE <= SIZE - n ? mem + (a - BASE) : NULL;
}
static uint64_t ld(uint64_t a, unsigned n) { uint64_t v = 0; memcpy(&v, hos_guest_range(a, n), n); return v; }
static uint64_t recomp_load8(Ctx *c, uint64_t a) { (void)c; return ld(a, 1); }
static uint64_t recomp_load32(Ctx *c, uint64_t a) { (void)c; return ld(a, 4); }
static uint64_t recomp_load64(Ctx *c, uint64_t a) { (void)c; return ld(a, 8); }
static void w8(uint64_t a, uint8_t v) { memcpy(mem + (a - BASE), &v, 1); }
static void w32(uint64_t a, uint32_t v) { memcpy(mem + (a - BASE), &v, 4); }
static void w64(uint64_t a, uint64_t v) { memcpy(mem + (a - BASE), &v, 8); }
static void wf(uint64_t a, float v) { memcpy(mem + (a - BASE), &v, 4); }
static float rf(uint64_t a) { float v; memcpy(&v, mem + (a - BASE), 4); return v; }

enum {   /* the layout the adapter reads (offsets are the build's; addresses are the fixture's) */
    ACTOR = BASE + 0x10000, COMPS = BASE + 0x20000, LIFE = BASE + 0x30000, EQUIP = BASE + 0x40000,
    SHIELD = BASE + 0x50000, SHIELD_COMPS = BASE + 0x60000, SHIELD_PLAYER = BASE + 0x70000,
    USER = BASE + 0x80000, HOLDER = BASE + 0x90000, SWORD = BASE + 0xa0000, NAMES = BASE + 0xb0000, STACK = BASE + 0xf0000,
};
static int fns_present = 1, usable = 1, shield_held = 1, is_player = 1;

static void fake_usable(Ctx *c) { c->x[0] = c->x[0] == EQUIP + 32 && usable ? 1 : 0; }
static void fake_get(Ctx *c) { c->x[0] = c->x[0] == EQUIP + 32 && c->x[1] == 0 && c->x[2] == 1 && shield_held ? SHIELD : 0; }
static A64Fn a64_lookup(uint64_t fn) {
    if (!fns_present) return NULL;
    return fn == 0x80813ea0ULL ? fake_usable : fn == 0x809575f0ULL ? fake_get : NULL;
}
static char hos_main_build_id[64] = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";

static void build_world(int adult) {
    memset(mem, 0, sizeof mem);
    const char *file = adult ? "Player_Adult" : "Player_Child";
    memcpy(mem + (NAMES - BASE), file, strlen(file) + 1);
    w64(ACTOR + 0x260, NAMES); w32(ACTOR + 0x18, 100); w64(ACTOR + 0x270, COMPS);
    w64(COMPS + 0x2b8, LIFE); w64(COMPS + 472, EQUIP); w64(COMPS + 0x200, USER);
    w64(SHIELD + 0x270, SHIELD_COMPS); w64(SHIELD_COMPS + 856, SHIELD_PLAYER);
    w64(USER + 0x18, ACTOR); w64(USER + 0x20 + 8, HOLDER); w32(USER + 0x20 + 16, 5);
    w32(HOLDER + 0x48, 5); w64(HOLDER + 0x40, SWORD); w32(SWORD + 0x2c, 4); w32(SWORD + 0x18, 200);
    wf(ACTOR + 0x328 + 0, 1); wf(ACTOR + 0x328 + 16, 1); wf(ACTOR + 0x328 + 32, 1);   /* identity rotation: yaw 0 */
}
static void set_link(float x, float y, float z, float yaw) {
    wf(ACTOR + 0x31c, x); wf(ACTOR + 0x31c + 4, y); wf(ACTOR + 0x31c + 8, z);
    const float s = sinf(yaw), co = cosf(yaw), m[9] = {co, 0, s, 0, 1, 0, -s, 0, co};
    for (unsigned i = 0; i < 9; i++) wf(ACTOR + 0x328 + 4 * i, m[i]);
}

/* ---- the stand-ins the adapter's body calls */
static uint64_t now_ms = 1000000;
static uint64_t coop_now_ms(void) { return now_ms; }
static char logs[256][320];
static unsigned log_n;
static void hos_log(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(logs[log_n % 256], sizeof logs[0], fmt, args);
    va_end(args);
    log_n++;
}
static int log_has(const char *text) {
    for (unsigned i = 0; i < log_n && i < 256; i++) if (strstr(logs[(log_n - 1 - i) % 256], text)) return 1;
    return 0;
}
static CoopView view_now;
static CoopOffer offer_now;
static uint32_t members_now;
static int playing = 1, kit_ok = 1, temporary_now = 1, menu_open, chat_open, warp_event, warp_loading, warp_safe = 1, warp_local_ok = 1;
static uint64_t gens[3] = {9, 10, 11};
static CoopDuelTerms terms_now;
static int terms_available;
static unsigned self_now;
static CoopPos peer_pose;
static int peer_shown;
static uint64_t peer_age;
static const char *peer_why_text = "the players lock was busy";
static int presentation_ok = 1, place_moves = 1;   /* the room's accepted players read well; the game moves Link when asked to place him */
static const char *terms_why_text = "Exactly two present accepted players are required. Native duel test switch is on.";
static uint32_t power_units = 1, power_owner = 100;
static int power_known;
static uint64_t power_at;
static unsigned hits_pvp_on, place_calls, notes_n;
static float placed_at[3];
static char last_note[200], map_now[48] = "synthetic-fixture";
static CoopEventFn handler;
static unsigned sent_n;
static struct { int member; uint8_t kind; uint8_t bytes[COOP_DUEL_CONTROL_BYTES]; } sent[64];
static int send_result = COOP_EVENT_QUEUED;
static uint32_t owner_link, owner_sword;

void coop_view_get(CoopView *v) { *v = view_now; }
int hos_oot_coop_offer(CoopOffer *o) { *o = offer_now; return 1; }
int hos_oot_coop_presentation(CoopRules *r, uint32_t *m) { memset(r, 0, sizeof *r); *m = 0; if (!presentation_ok) return 0; *r = offer_now.rules; *m = members_now; return 1; }
int hos_oot_coop_kit_ready(uint32_t offer, uint32_t epoch) { (void)offer; (void)epoch; return kit_ok; }
static unsigned queue_traces;
void oot_coop_kit_queue_trace(Ctx *c) { (void)c; queue_traces++; }
static unsigned token_calls, accept_calls;
static int token_ok = 1, accept_ok = 1;
static char token_text[64] = "stamp-1";
int hos_oot_coop_kit_token(char *out, size_t cap) { token_calls++; if (!token_ok) return 0; snprintf(out, cap, "%s", token_text); return 1; }
int hos_oot_coop_kit_accept(const char *stamp, uint32_t token) { accept_calls++; CHECK(token == offer_now.token && !strcmp(stamp, token_text)); return accept_ok; }
int hos_oot_coop_duel_generations(uint64_t *s, uint64_t *a, uint64_t *k) { *s = gens[0]; *a = gens[1]; *k = gens[2]; return gens[0] && gens[2]; }
int hos_oot_coop_playing(void) { return playing; }
int hos_oot_coop_players_shown(int id, CoopPos *out, uint64_t *age, const char **why) { (void)id; if (!peer_shown) { if (why) *why = peer_why_text; return 0; } *out = peer_pose; *age = peer_age; return 1; }
int hos_oot_coop_warp_local(Ctx *c, uint64_t actor, uint64_t components, OotCoopWarpLocal *out) {
    (void)c; (void)components;
    memset(out, 0, sizeof *out);
    snprintf(out->map, sizeof out->map, "%s", map_now);
    for (unsigned i = 0; i < 3; i++) out->pos[i] = rf(actor + 0x31c + 4 * i);
    out->event = warp_event, out->loading = warp_loading, out->safe = warp_safe;
    return warp_local_ok;
}
int hos_oot_coop_warp_place(Ctx *c, uint64_t components, const float pos[3]) {
    (void)c; (void)components;
    place_calls++;
    memcpy(placed_at, pos, sizeof placed_at);
    if (place_moves) { wf(ACTOR + 0x31c, pos[0]); wf(ACTOR + 0x31c + 4, pos[1]); wf(ACTOR + 0x31c + 8, pos[2]); }   /* the game moves Link */
    return 1;
}
int hos_coop_duel_native_terms(CoopDuelTerms *out, unsigned *self, const char **why) {
    if (why) *why = NULL;
    if (!terms_available) { if (why) *why = terms_why_text; return 0; }
    *out = terms_now; if (self) *self = self_now; return 1;
}
void hos_oot_hits_pvp(int on) { hits_pvp_on = (unsigned)on; }
void hos_oot_hits_pvp_owner(uint32_t link, uint32_t sword) { owner_link = link, owner_sword = sword; }
int hos_oot_hits_pvp_power(uint32_t *units, uint32_t *owner, uint64_t *at) {
    if (!power_known) return 0;
    *units = power_units, *owner = power_owner, *at = power_at;
    return 1;
}
void hos_coop_chat_note(const char *label, const char *text) { (void)label; notes_n++; snprintf(last_note, sizeof last_note, "%s", text); }
int coop_profile_active(void) { return temporary_now; }
int rx_option(int id, int otherwise) { (void)otherwise; return id == HOS_OPT_CHAT_FOCUS ? chat_open : id == 1 ? menu_open : 0; }
int hos_oot_is_player(Ctx *c, uint64_t comp) { (void)c; return is_player && comp == LIFE; }
int hos_oot_current_map(char *out, size_t cap) { snprintf(out, cap, "%s", map_now); return 1; }
int coop_on_event(uint8_t kind, CoopEventFn fn, void *user) { (void)user; CHECK(kind == COOP_K_COMBAT_CONTROL); handler = fn; return 1; }
int coop_member_present(int member) { return member == 1 || member == 2; }
int coop_send_event(int member, uint8_t kind, const void *bytes, size_t n) {
    if (send_result != COOP_EVENT_QUEUED) return send_result;
    CHECK(n == COOP_DUEL_CONTROL_BYTES && sent_n < 64);
    sent[sent_n].member = member, sent[sent_n].kind = kind;
    memcpy(sent[sent_n].bytes, bytes, n);
    sent_n++;
    return COOP_EVENT_QUEUED;
}

#include OOT_COOP_PVP_BODY

/* ---- the made-up room: two players, adult-free child arena, 2 hearts at 400% (one heart a native quarter-heart hit) */
static CoopArena arena(void) {
    CoopArena a = {.version = 1, .id = 1, .vertices = 4, .environment = COOP_ARENA_CLEAR,
        .spawn = {{0, 0, -2, 0}, {0, 0, 2, 3.141592654f}}, .ymin = -1, .ymax = 1, .margin = .1f,
        .boundary = {{-10, -10}, {10, -10}, {10, 10}, {-10, 10}}};
    memset(a.build, 1, 20); memset(a.variant, 2, 32); memset(a.source, 3, 32); memset(a.survey, 4, 32);
    strcpy(a.map, "synthetic-fixture");
    return a;
}
static CoopRules rules_now(void) {
    CoopRules r; coop_rules_default(&r); r.epoch = 3;
    const int values[][2] = {{80,1},{16,1},{18,400},{19,1},{20,700},{21,0},{31,2},{32,0},{34,3},{35,0},{36,0},{37,1},{38,0},{39,0},{40,3},{83,1},{97,1}};
    for (unsigned i = 0; i < sizeof values / sizeof *values; i++) CHECK(coop_feature_set(&r, values[i][0], values[i][1]));
    return r;
}
static void reset_adapter(void) {
    memset(&D, 0, sizeof D);
    D.lock = SRWLOCK_INIT, D.update = SRWLOCK_INIT;
    memset(logs, 0, sizeof logs); log_n = 0; sent_n = 0; place_calls = 0; notes_n = 0; handler = NULL; hits_pvp_on = 0;
    build_world(0); set_link(0.5f, 0, 7, 0.3f);
    strcpy(hos_main_build_id, "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348");
    fns_present = usable = shield_held = is_player = 1; kit_ok = temporary_now = playing = 1; menu_open = chat_open = warp_event = warp_loading = 0;
    warp_safe = warp_local_ok = 1; power_known = 1; power_units = 1; power_owner = 100; power_at = 5; peer_shown = 1; peer_age = 40; send_result = COOP_EVENT_QUEUED;
    gens[0] = 9, gens[1] = 10, gens[2] = 11; now_ms = 1000000; strcpy(map_now, "synthetic-fixture"); reads = 0;
    memset(&view_now, 0, sizeof view_now);
    view_now.state = COOP_JOINED; view_now.n = 2; view_now.self = 1; view_now.session = 101;
    view_now.member[0].id = 1; view_now.member[0].session = 101; view_now.member[1].id = 2; view_now.member[1].session = 202;
    memset(&offer_now, 0, sizeof offer_now);
    offer_now.token = 55; offer_now.accepted = 0; offer_now.presence_accepted = 1; offer_now.rules = rules_now();
    members_now = 1u << 2; self_now = 0; terms_available = 1; presentation_ok = 1; place_moves = 1;
    const uint8_t members[2] = {1, 2}; const uint64_t sessions[2] = {101, 202}; CoopArena a = arena();
    CHECK(coop_duel_terms(&terms_now, &offer_now.rules, &a, offer_now.rules.epoch, 33, members, sessions));
    memset(&peer_pose, 0, sizeof peer_pose);
    peer_pose.flags = COOP_POS_IN_WORLD | COOP_POS_LOADED; strcpy(peer_pose.area, "synthetic-fixture");
    peer_pose.sword = COOP_SWORD_KOKIRI; peer_pose.hands = 1; peer_pose.nslots = 1; strcpy(peer_pose.slot[0].node, "Wait");
    peer_pose.pos[2] = 5; peer_pose.yaw = 3.14159265f;
    usable = 1;
    D.enabled = 1;
}
static Ctx link_ctx(void) { Ctx c; memset(&c, 0, sizeof c); c.x[31] = STACK; return c; }
static void tick(unsigned ms) {
    now_ms += ms;
    Ctx c = link_ctx();
    hos_oot_coop_pvp_update(&c, ACTOR, COMPS);
}
static void run(unsigned ms) { for (unsigned t = 0; t < ms; t += 30) tick(30); }
static int saw(const char *text) { return log_has(text); }
static unsigned log_count(const char *text) {
    unsigned n = 0;
    for (unsigned i = 0; i < log_n && i < 256; i++) if (strstr(logs[(log_n - 1 - i) % 256], text)) n++;
    return n;
}

/* ---- the peer game, simulated with the game-free engine; its Link stands at its own spawn */
static CoopPvp peer;
static CoopDuelContext peer_ctx;
static float peer_link[3], peer_yaw;
static unsigned peer_taken;
static void wire_to_peer(void) {
    for (; peer_taken < sent_n; peer_taken++) CHECK(coop_pvp_push(&peer, 1, 101, sent[peer_taken].bytes, COOP_DUEL_CONTROL_BYTES));
}
static void peer_frame(void) {
    peer_ctx = (CoopDuelContext){.enabled=1,.diagnostic=1,.joined=1,.accepted=1,.temporary=1,.playing=1,.self=1,
        .capabilities=COOP_DUEL_CAP_REQUIRED,.offer=55,.epoch=3,.save_generation=9,.area_generation=10,.kit_generation=11,.sampled_ms=now_ms};
    CoopPvpFrame f; memset(&f, 0, sizeof f);
    f.now_ms = now_ms; f.peer_valid = 1; f.local.tune = peer.tune;
    memset(&f.local.peer, 0, sizeof f.local.peer);
    f.local.peer.flags = COOP_POS_IN_WORLD; f.local.peer.sword = COOP_SWORD_KOKIRI; f.local.peer.hands = 1; f.local.peer.nslots = 1;
    strcpy(f.local.peer.slot[0].node, "Wait");
    memcpy(f.local.peer.pos, (float[3]){rf(ACTOR + 0x31c), rf(ACTOR + 0x31c + 4), rf(ACTOR + 0x31c + 8)}, sizeof f.local.peer.pos);
    memcpy(f.local.self_pos, peer_link, sizeof peer_link); f.local.self_yaw = peer_yaw;
    f.local.native_units = 1; f.local.kit_sword = COOP_SWORD_KOKIRI;
    coop_pvp_frame(&peer, &peer_ctx, &f);
    CoopPvpMsg m[COOP_PVP_OUT]; unsigned n = coop_pvp_take_out(&peer, m, COOP_PVP_OUT);
    for (unsigned i = 0; i < n; i++) { CHECK(handler); handler(2, 202, 1, m[i].bytes, COOP_DUEL_CONTROL_BYTES, NULL); }
    char tmp[COOP_PVP_NOTES][COOP_PVP_NOTE]; coop_pvp_take_notes(&peer, tmp, COOP_PVP_NOTES);
}
static void both(unsigned ms) { for (unsigned t = 0; t < ms; t += 30) { tick(30); wire_to_peer(); peer_frame(); } }
static void start_peer(void) {
    coop_pvp_init(&peer, &D.tune); coop_pvp_prepare(&peer, &terms_now); peer_taken = 0;
    memcpy(peer_link, (float[3]){0, 0, 2}, sizeof peer_link); peer_yaw = 3.14159265f;
}

/* ---- the scenarios */
static void off_and_unsupported(void) {
    unsetenv("HOS_COOP_PVP_NATIVE");
    reset_adapter(); D.enabled = 0;
    CHECK(!hos_oot_coop_pvp_enabled() && !hos_oot_coop_pvp_request());
    hos_oot_coop_pvp_cancel(); tick(30); tick(30);
    CHECK(!reads && !handler && !hits_pvp_on && !log_n && !D.started);   /* off: one cached read, no guest read, no registration, no log */
    char hud[64]; CHECK(!hos_oot_coop_pvp_hud(hud, sizeof hud));
    puts("PASS: switch off reads nothing, registers nothing, logs nothing, takes no request");
}
static void switched_on(void) {
    reset_adapter(); D.enabled = 1;
    CHECK(hos_oot_coop_pvp_enabled());
    strcpy(hos_main_build_id, "not-the-supported-build"); tick(30);
    CHECK(D.started && !D.known && !handler && !hits_pvp_on && saw("not the supported one"));
    unsigned r = reads; tick(30); CHECK(reads == r);              /* an unsupported game does no guest work at all */
    hos_oot_coop_pvp_request(); log_n = 0; tick(30); CHECK(saw("Ready refused: this game build cannot run the native duel"));   /* a Ready there is answered, not ignored */
    puts("PASS: an unsupported build registers nothing and reads nothing");
    reset_adapter(); tick(30);
    CHECK(D.started && D.known && D.fns && handler && hits_pvp_on == 1 && saw("native duel switch on; reach 1.50/1.90 m"));
    r = reads; tick(30); tick(30); CHECK(reads == r);              /* idle: nothing to do and no guest read beyond the quarter-second refresh */
    reset_adapter(); fns_present = 0; tick(30); CHECK(D.started && !D.fns && saw("shield query routines are missing"));
    setenv("HOS_COOP_PVP_TUNE", "reach_child=1.25,cone=50", 1); reset_adapter(); tick(30);
    CHECK(D.tune.reach[0] == 1.25f && D.tune.cone_deg == 50 && saw("tuning from HOS_COOP_PVP_TUNE"));
    setenv("HOS_COOP_PVP_TUNE", "cone=500", 1); reset_adapter(); tick(30);
    CHECK(D.tune.cone_deg == 60 && saw("HOS_COOP_PVP_TUNE refused"));
    unsetenv("HOS_COOP_PVP_TUNE");
    puts("PASS: the switch registers the handler, enables the power reader, reports its numbers; the tuning string is all-or-nothing");
}
static void native_reads(void) {
    reset_adapter(); D.fns = 1; Ctx c = link_ctx(); Native n;
    set_link(1.5f, 2.5f, -3.5f, 1.0f);
    CHECK(native_read(&c, ACTOR, &n) && n.link_id == 100 && n.sword_id == 200 && !n.adult);
    CHECK(fabsf(n.pos[0] - 1.5f) < 1e-5f && fabsf(n.pos[1] - 2.5f) < 1e-5f && fabsf(n.pos[2] + 3.5f) < 1e-5f && fabsf(n.yaw - 1.0f) < 1e-4f);
    CHECK(n.guard == 0 && n.invulnerable == 0);
    w8(SHIELD_PLAYER + 50, 0x10); CHECK(native_read(&c, ACTOR, &n) && n.guard == 1);       /* bit 4 of the byte at +50 */
    w8(SHIELD_PLAYER + 50, 0xef); CHECK(native_read(&c, ACTOR, &n) && n.guard == 0);       /* every other bit set: not guarding */
    w8(SHIELD_PLAYER + 50, 0x10);
    shield_held = 0; CHECK(native_read(&c, ACTOR, &n) && n.guard == 0); shield_held = 1;   /* no shield in the slot: known not guarding */
    usable = 0; CHECK(native_read(&c, ACTOR, &n) && n.guard == 0); usable = 1;
    /* the game's own query (f_82a0c530) says "not guarding" for a null parts or player pointer; only an unreadable one is unknown */
    w64(SHIELD + 0x270, 0); CHECK(native_read(&c, ACTOR, &n) && n.guard == 0 && saw("guard trace: stage 5")); w64(SHIELD + 0x270, SHIELD_COMPS);
    w64(SHIELD + 0x270, 0x7000000000ull); CHECK(native_read(&c, ACTOR, &n) && n.guard == -1 && saw("guard trace: stage 6")); w64(SHIELD + 0x270, SHIELD_COMPS);
    w64(SHIELD_COMPS + 856, 0); CHECK(native_read(&c, ACTOR, &n) && n.guard == 0 && saw("guard trace: stage 7")); w64(SHIELD_COMPS + 856, SHIELD_PLAYER);
    w64(SHIELD_COMPS + 856, 0x7000000000ull); CHECK(native_read(&c, ACTOR, &n) && n.guard == -1 && saw("guard trace: stage 8"));
    D.noshield = 1; CHECK(native_read(&c, ACTOR, &n) && n.guard == 0); D.noshield = 0;   /* the test run's opt-in: unreadable counts as not guarding */
    CHECK(native_read(&c, ACTOR, &n) && n.guard == -1); w64(SHIELD_COMPS + 856, SHIELD_PLAYER);
    D.guard_traces = 8; log_n = 0; w64(SHIELD + 0x270, 0x7000000000ull); CHECK(native_read(&c, ACTOR, &n) && n.guard == -1 && !log_n); w64(SHIELD + 0x270, SHIELD_COMPS);   /* the trace is bounded */
    fns_present = 0; D.fns = 0; CHECK(native_read(&c, ACTOR, &n) && n.guard == -1); fns_present = 1; D.fns = 1;
    w32(LIFE + 7280, 1); CHECK(native_read(&c, ACTOR, &n) && n.invulnerable == 1);
    w32(LIFE + 7280, 0); w32(LIFE + 7224, 3); CHECK(native_read(&c, ACTOR, &n) && n.invulnerable == 1);
    w32(LIFE + 7224, 0xffffffffu); w32(LIFE + 7280, 0xffffffffu); CHECK(native_read(&c, ACTOR, &n) && n.invulnerable == 0);   /* a negative count is not a registration */
    w32(LIFE + 7280, 0);
    w32(LIFE + 7224, 0); is_player = 0; CHECK(native_read(&c, ACTOR, &n) && n.invulnerable == -1); is_player = 1;
    w64(COMPS + 0x2b8, 0); CHECK(native_read(&c, ACTOR, &n) && n.invulnerable == -1); w64(COMPS + 0x2b8, LIFE);
    w64(HOLDER + 0x40, 0); CHECK(native_read(&c, ACTOR, &n) && n.sword_id == 0); w64(HOLDER + 0x40, SWORD);
    w32(HOLDER + 0x48, 6); CHECK(native_read(&c, ACTOR, &n) && n.sword_id == 0); w32(HOLDER + 0x48, 5);   /* a stale generation */
    build_world(1); CHECK(native_read(&c, ACTOR, &n) && n.adult);
    memcpy(mem + (NAMES - BASE), "Player_Other", 13); CHECK(!native_read(&c, ACTOR, &n));        /* not Link: nothing is read from it */
    build_world(0); wf(ACTOR + 0x31c, NAN); CHECK(!native_read(&c, ACTOR, &n));
    CHECK(!native_read(&c, 0x1000, &n) && !native_read(&c, BASE + SIZE, &n));
    puts("PASS: Link's place and facing, the guard-front bit, both invulnerability counts, the held sword; every broken link is unknown or refused");
}
static void refusals(void) {
    reset_adapter(); tick(30);
    tick(300); CHECK(!D.pvp.has);                                    /* no request: nothing begins on its own */
    hos_oot_coop_pvp_request(); terms_available = 0; D.terms_ok = 0; D.slow_at = 0; tick(30); CHECK(saw("duel terms are not available") && !place_calls);
    terms_available = 1; power_known = 0; D.slow_at = 0; hos_oot_coop_pvp_request(); tick(300); CHECK(saw("swing your sword once") && !place_calls);
    power_known = 1; power_owner = 777; power_at = 6; hos_oot_coop_pvp_request(); tick(30);   /* a new sample, read from another actor */
    CHECK(saw("swing your sword once") && !place_calls && saw("read from actor 777, which is neither this Link ("));   /* another actor's swing is not this Link's */
    power_owner = 100; shield_held = 1; w64(SHIELD + 0x270, 0x7000000000ull); hos_oot_coop_pvp_request(); tick(30);   /* an unreadable pointer: unknown */
    CHECK(saw("shield or invulnerability reading is not available") && !place_calls); w64(SHIELD + 0x270, SHIELD_COMPS);
    log_n = 0; warp_event = 1; hos_oot_coop_pvp_request(); tick(30); CHECK(saw("Link cannot be placed now: an event is playing") && !place_calls); warp_event = 0;
    log_n = 0; warp_loading = 1; hos_oot_coop_pvp_request(); tick(30); CHECK(saw("Link cannot be placed now: a map is loading") && !place_calls); warp_loading = 0;
    log_n = 0; warp_safe = 0; hos_oot_coop_pvp_request(); tick(30); CHECK(saw("Link cannot be placed now: Link's controller is not reachable, or flight is on") && !place_calls); warp_safe = 1;
    log_n = 0; warp_local_ok = 0; hos_oot_coop_pvp_request(); tick(30); CHECK(saw("Link cannot be placed now: the game's map, loading or age flag could not be read") && !place_calls); warp_local_ok = 1;
    OotCoopWarpLocal l = {0}; l.safe = 1;                          /* the reasons themselves, in the order they are told */
    CHECK(!unplaceable(1, 1, &l) && !strcmp(unplaceable(0, 1, &l), "Link's place or equipment could not be read"));
    CHECK(!strcmp(unplaceable(1, 0, &l), "the game's map, loading or age flag could not be read"));
    l.event = 1; l.loading = 1; l.safe = 0; CHECK(!strcmp(unplaceable(1, 1, &l), "an event is playing"));
    l.event = 0; CHECK(!strcmp(unplaceable(1, 1, &l), "a map is loading"));
    l.loading = 0; CHECK(!strcmp(unplaceable(1, 1, &l), "Link's controller is not reachable, or flight is on"));
    CHECK(!D.pvp.has && !sent_n);
    puts("PASS: a Ready without terms, a read sword power, the native shield/invulnerability readings or a safe Link refuses before anything moves");
}
static void owners_before_ready(void) {
    /* the swing before Ready only counts for actors named to the hits reader: named from the first update in a room with terms */
    reset_adapter(); owner_link = owner_sword = 0; tick(30);
    CHECK(D.terms_ok && !D.pvp.has && !D.want_ready && owner_link == 100 && owner_sword == 200);
    reset_adapter(); owner_link = owner_sword = 0; terms_available = 0; run(600);
    CHECK(!D.terms_ok && !owner_link && !owner_sword);              /* no room terms: nothing is read for the reader */
    reset_adapter(); owner_link = owner_sword = 0; w64(HOLDER + 0x40, 0); run(600);
    CHECK(owner_link == 100 && owner_sword == 0);                    /* no held sword yet */
    w64(HOLDER + 0x40, SWORD); run(300); CHECK(owner_sword == 200);  /* named again within a quarter second of drawing it */
    reset_adapter(); owner_link = owner_sword = 0; memcpy(mem + (NAMES - BASE), "Player_Other", 13); run(600);
    CHECK(!owner_link && !owner_sword);                              /* not Link: nothing is named */
    reset_adapter(); tick(30); const unsigned r = reads; tick(30); tick(30); CHECK(reads == r);   /* a quarter-second job, not every update */
    reset_adapter(); owner_link = owner_sword = 0; tick(30); owner_link = owner_sword = 0; run(300); CHECK(owner_link == 100 && owner_sword == 200);
    puts("PASS: Link and his sword are named to the power reader before any Ready, every quarter second, only in a room with terms");
}
static void arm_losses(void) {
    /* a Ready that was placing Link and lost what it needed says so */
    reset_adapter(); place_moves = 0; tick(30); start_peer(); D.slow_at = 0; tick(30);   /* (a placement that never settles, so the Ready waits for the terms) */
    CHECK(hos_oot_coop_pvp_request()); tick(30); CHECK(D.arm == 2);
    log_n = 0; terms_available = 0; run(900);
    CHECK(D.arm == 2 && D.terms_ok && !saw("went away"));             /* a read that failed is held: Link is still being placed */
    CHECK(log_count("the room's duel terms could not be read") == 1);   /* and said once while only the placement waits (no duel, no pending Ready yet) */
    run(1200);
    CHECK(D.arm == 0 && !D.terms_ok && saw("Ready refused: the room's duel terms went away while Link was being placed"));   /* a loss that lasts is a loss */
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    CHECK(hos_oot_coop_pvp_request()); tick(30); CHECK(D.arm == 2);
    log_n = 0; warp_local_ok = 0; tick(30);
    CHECK(D.arm == 0 && saw("Ready refused: the game's map, loading or age flag could not be read while Link was being placed"));
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    CHECK(hos_oot_coop_pvp_request()); tick(30); CHECK(D.arm == 2);
    log_n = 0; strcpy(map_now, "another-map"); tick(30);
    CHECK(D.arm == 0 && saw("Ready refused: the map changed while Link was being placed"));
    puts("PASS: a Ready that lost its terms, its game state or its map while Link was being placed says so");
}
static void dropped_messages(void) {
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    uint8_t junk[COOP_DUEL_CONTROL_BYTES] = {0};
    CHECK(handler); log_n = 0; handler(2, 202, 1, junk, sizeof junk - 1, NULL);    /* the wrong size is never queued */
    CHECK(saw("a control message from member 2 was dropped before it was read (103 bytes"));
    log_n = 0; handler(2, 202, 1, junk, sizeof junk - 1, NULL); CHECK(!log_n);   /* at most a line a second on the session thread */
    now_ms += 1100; handler(2, 202, 1, junk, sizeof junk - 1, NULL); CHECK(saw("was dropped before it was read"));
    log_n = 0; handler(2, 202, 1, junk, sizeof junk, NULL); tick(30);               /* full size, not a control message: read, then said */
    CHECK(saw("a message from member 2 is not a duel control message"));
    puts("PASS: a control message that cannot be queued or read is said to be dropped, at most a line a second");
}
static void engine_refusal(void) {
    /* the engine's own refusal is one sentence for several facts; the line carries the facts it judged (here: this save has no generation) */
    reset_adapter(); tick(30); start_peer(); gens[0] = 0; D.slow_at = 0; tick(30);
    CHECK(hos_oot_coop_pvp_request()); log_n = 0; run(600);
    CHECK(saw("Ready refused: Play safely in the agreed temporary arena; close menus and chat (joined 1 accepted 1 offer 55 epoch 3 temporary 1 playing 1 menu_or_chat 0 self 0 generations 0/10/0 capabilities 0x"));
    CHECK(!D.pvp.has && !sent_n && D.arm == 0);
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    CHECK(hos_oot_coop_pvp_request()); log_n = 0; run(600); CHECK(D.pvp.has && sent_n == 1 && !saw("Ready refused"));   /* and a Ready that passes says nothing of the kind */
    puts("PASS: an engine refusal of Ready says which facts it judged");
}
static void peer_readies_first(void) {
    /* pvp2-c-01: the other game's Ready arrived while this game was still placing Link (no spawn capability yet). The engine demands every
       capability from the first ready flag on, so adopting it interrupted both games and cancelled the other. It waits for the placement. */
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    peer_frame(); CHECK(coop_pvp_ready(&peer, &peer_ctx, now_ms) == COOP_DUEL_OK);
    { CoopPvpMsg o[COOP_PVP_OUT]; unsigned n = coop_pvp_take_out(&peer, o, COOP_PVP_OUT); CHECK(n == 1); handler(2, 202, 1, o[0].bytes, sizeof o[0].bytes, NULL); }
    log_n = 0; run(150);                                             /* this player has not pressed Ready: Link is not placed */
    CHECK(!D.pvp.has && D.pvp.in_n == 1 && !place_calls && !sent_n && saw("is held for up to 10 s") && !saw("state Interrupted"));
    CHECK(hos_oot_coop_pvp_request());
    both(900);                                                       /* placed, settled, Ready; the held Ready is taken at once */
    CHECK(place_calls == 1 && D.pvp.has && D.pvp.in_n == 0 && D.pvp.duel.ready[0] && D.pvp.duel.ready[1]);
    CHECK(D.pvp.duel.state == COOP_DUEL_COUNTDOWN && peer.duel.state == COOP_DUEL_COUNTDOWN && saw("coop: duel: state Countdown"));
    both(3100); CHECK(D.pvp.duel.state == COOP_DUEL_ACTIVE && peer.duel.state == COOP_DUEL_ACTIVE && !saw("state Interrupted"));
    /* a Ready that is never answered by this player is dropped after 10 s, with a line, and nothing begins */
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    peer_frame(); CHECK(coop_pvp_ready(&peer, &peer_ctx, now_ms) == COOP_DUEL_OK);
    { CoopPvpMsg o[COOP_PVP_OUT]; unsigned n = coop_pvp_take_out(&peer, o, COOP_PVP_OUT); CHECK(n == 1); handler(2, 202, 1, o[0].bytes, sizeof o[0].bytes, NULL); }
    log_n = 0; run(11000); CHECK(!D.pvp.has && !D.pvp.in_n && saw("was dropped after 10 s") && !place_calls);
    puts("PASS: the other game's Ready waits for this player's own Ready and placement, then both count down; an unanswered one is dropped with a line");
}
static void a_duel(void) {
    reset_adapter(); tick(30); start_peer();
    D.slow_at = 0; tick(30);
    CHECK(D.terms_ok);
    /* Ready: Link is placed at spawn 0, settles, and only then does the engine's Ready go out */
    CHECK(hos_oot_coop_pvp_request()); tick(30);
    CHECK(place_calls == 1 && placed_at[0] == 0 && placed_at[2] == -2 && D.arm == 2 && !sent_n);
    tick(120); CHECK(!sent_n);                                       /* still settling: no Ready yet */
    tick(300); wire_to_peer();
    CHECK(sent_n == 1 && sent[0].member == 2 && sent[0].kind == COOP_K_COMBAT_CONTROL && saw("Ready sent") && D.pvp.duel.state == COOP_DUEL_PREVIEW);
    CoopDuelControl m; CHECK(coop_duel_control_parse(sent[0].bytes, sizeof sent[0].bytes, &m) && m.kind == COOP_DUEL_READY && m.session == 101);
    CHECK(m.capabilities == COOP_DUEL_CAP_REQUIRED && m.save_generation == 9 && m.area_generation == 10 && m.kit_generation == 11);
    /* the other game readies; the 3 s countdown runs in both; the fight begins */
    peer_frame(); both(60); CHECK(coop_pvp_ready(&peer, &peer_ctx, now_ms) == COOP_DUEL_OK);
    { CoopPvpMsg o[COOP_PVP_OUT]; unsigned n = coop_pvp_take_out(&peer, o, COOP_PVP_OUT); for (unsigned i = 0; i < n; i++) handler(2, 202, 1, o[i].bytes, sizeof o[i].bytes, NULL); }
    both(90); CHECK(D.pvp.duel.state == COOP_DUEL_COUNTDOWN && peer.duel.state == COOP_DUEL_COUNTDOWN);
    both(3100); CHECK(D.pvp.duel.state == COOP_DUEL_ACTIVE && peer.duel.state == COOP_DUEL_ACTIVE);
    CHECK(saw("coop: duel: state Duel") && notes_n >= 2 && strstr(last_note, "hearts"));
    /* a Ready during the fight is refused before Link moves */
    place_calls = 0; hos_oot_coop_pvp_request(); both(60); CHECK(!place_calls && saw("already running"));
    /* the other game's Link walks to this Link and slashes; this game's own readings decide */
    peer_link[2] = -0.7f; peer_yaw = 3.14159265f;
    float hearts_before = (float)D.pvp.duel.hp[0];
    wf(ACTOR + 0x31c, 0); wf(ACTOR + 0x31c + 8, -2);                 /* Link stands at his spawn */
    peer_shown = 1; peer_pose.pos[2] = -0.7f; peer_pose.yaw = 3.14159265f; strcpy(peer_pose.slot[0].node, "CutS1");
    for (unsigned fr = 0; fr < 24; fr++) { peer_pose.slot[0].frame = (float)fr; both(30); }
    strcpy(peer_pose.slot[0].node, "Wait"); both(200);
    CHECK((float)D.pvp.duel.hp[0] == hearts_before - 4 && D.pvp.duel.hp[0] == peer.duel.hp[0]);   /* 1 native quarter heart at 400%: one heart, both games agree */
    CHECK(saw("result hit native 1 amount 4"));
    /* the shield: the native bit decides, from this game's own memory */
    w8(SHIELD_PLAYER + 50, 0x10); both(800);
    strcpy(peer_pose.slot[0].node, "CutS1");
    for (unsigned fr = 0; fr < 24; fr++) { peer_pose.slot[0].frame = (float)fr; both(30); }
    strcpy(peer_pose.slot[0].node, "Wait"); both(200);
    CHECK(D.pvp.duel.hp[0] == 4 && saw("result shielded"));          /* Link faces +z toward the remote body at z = -0.7? (yaw 0 faces +z): in front */
    /* losing the remote pose for good interrupts both games, with no point: not for a frame (body_unreadable), but once the contact proof ran out */
    peer_shown = 0; both(2000);
    CHECK(D.pvp.duel.state == COOP_DUEL_INTERRUPTED && !D.pvp.duel.score[0] && !D.pvp.duel.score[1] && saw("state Interrupted"));
    peer_shown = 1; both(90);
    CHECK(peer.duel.state == COOP_DUEL_INTERRUPTED);
    puts("PASS: Ready places Link at his spawn and waits for him, the engine's Ready goes out once, countdown, a hit from the other game's swing, a native shield block, an interruption");
}
static void reach_active(void) {
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    CHECK(hos_oot_coop_pvp_request()); run(500); wire_to_peer(); peer_frame();
    CHECK(coop_pvp_ready(&peer, &peer_ctx, now_ms) == COOP_DUEL_OK);
    { CoopPvpMsg o[COOP_PVP_OUT]; unsigned n = coop_pvp_take_out(&peer, o, COOP_PVP_OUT); for (unsigned i = 0; i < n; i++) handler(2, 202, 1, o[i].bytes, sizeof o[i].bytes, NULL); }
    both(3300); CHECK(D.pvp.duel.state == COOP_DUEL_ACTIVE && peer.duel.state == COOP_DUEL_ACTIVE);
}
static void body_unreadable(void) {
    /* pvp2-d-01: the second real run counted down on both games and then ended 2.4 s later on "contact ... not proven": one update in
       which this game could not read the other body (a lock, a grant read twice) was a lost capability. It is held for a while, said, and
       the reason is the log's. */
    reach_active();
    log_n = 0; peer_shown = 0; both(600);                            /* a read that fails for a while (a busy lock, a grant that changed) */
    CHECK(D.pvp.duel.state == COOP_DUEL_ACTIVE && peer.duel.state == COOP_DUEL_ACTIVE && !saw("state Interrupted"));
    CHECK(saw("the other player's body is not readable: the players lock was busy (") && saw("the contact proof is kept for 1500 ms"));
    CHECK(log_count("the other player's body is not readable") == 1);   /* said once, not every update */
    both(500); CHECK(log_count("the other player's body is not readable") == 2 && D.pvp.duel.state == COOP_DUEL_ACTIVE);   /* and again a second on, still inside the 1.5 s the proof is kept */
    peer_shown = 1; log_n = 0; both(90);
    CHECK(saw("the other player's body is readable again after") && D.pvp.duel.state == COOP_DUEL_ACTIVE);
    log_n = 0; both(300); CHECK(!saw("is not readable") && !saw("readable again"));   /* then quiet */
    /* a pose older than the limit is unreadable too, and the line says how old */
    log_n = 0; peer_age = 2000; both(300);
    CHECK(saw("the newest pose is 2000 ms old (the limit is 1500 ms)") && D.pvp.duel.state == COOP_DUEL_ACTIVE);
    peer_age = 40; both(90);
    /* gone for good: once the proof has run out both games end, and the line carries the facts and the reason */
    log_n = 0; peer_shown = 0; peer_why_text = "no pose heard from the member"; both(2000);
    CHECK(D.pvp.duel.state == COOP_DUEL_INTERRUPTED && saw("state Interrupted") && log_count("interrupted with:") == 1);
    CHECK(saw("interrupted with: joined 1 accepted 1 offer 55 epoch 3 temporary 1 playing 1 menu_or_chat 0 self 0") && saw("the other player's body: no pose heard from the member"));
    CHECK(saw("Native sword contact, range and cover are not proven"));
    both(90); CHECK(peer.duel.state == COOP_DUEL_INTERRUPTED);
    peer_why_text = "the players lock was busy";
    /* the same loss with no duel running says nothing: no line before a Ready, none after the match is over */
    log_n = 0; run(3000); CHECK(!saw("is not readable"));
    puts("PASS: a failed read of the other body is held for 1.5 s and said (once a second, with its reason), a stale pose too; a body gone for good ends both games with the facts in the log");
}
static void slow_reads_held(void) {
    /* pvp2-e-01: the room's terms were unreadable for ONE refresh (250 ms: a lock the session thread held, or the engine's copy of the room
       a tick behind) and a Ready that was placing Link was refused; the other game's Ready was left waiting. A read that failed is no
       revocation: the last good value is kept for 1.5 s and said; a loss that lasts is a real one. */
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    CHECK(hos_oot_coop_pvp_request()); tick(30); CHECK(D.arm == 2);
    log_n = 0; terms_available = 0; run(600);                         /* the terms vanish while Link is being placed */
    CHECK(D.pvp.has && sent_n == 1 && !saw("Ready refused") && D.terms_ok);   /* the Ready goes out on the held terms */
    CHECK(saw("the room's duel terms could not be read: Exactly two present accepted players are required. Native duel test switch is on. (") &&
          saw("the last good value is kept for 1500 ms"));
    CHECK(log_count("the room's duel terms could not be read") == 1);   /* said once, not at every refresh */
    terms_available = 1; log_n = 0; run(300);
    CHECK(saw("the room's duel terms can be read again after") && D.terms_ok && !saw("Ready refused"));
    log_n = 0; run(600); CHECK(!saw("the room's duel terms could not be read") && !saw("can be read again"));   /* then quiet */
    /* the same for the accepted players while the duel runs: a refresh that gave nothing does not end it */
    reach_active();
    log_n = 0; presentation_ok = 0; both(600);
    CHECK(D.pvp.duel.state == COOP_DUEL_ACTIVE && peer.duel.state == COOP_DUEL_ACTIVE && !saw("state Interrupted") && D.members);
    CHECK(saw("the room's accepted players could not be read: the accepted-players read gave nothing (") && saw("the last good value is kept for 1500 ms"));
    CHECK(log_count("the room's accepted players could not be read") == 1);
    presentation_ok = 1; log_n = 0; both(300);
    CHECK(saw("the room's accepted players can be read again after") && D.pvp.duel.state == COOP_DUEL_ACTIVE);
    /* gone for good: both games end, and the line carries every fact */
    log_n = 0; presentation_ok = 0; both(2200);
    CHECK(D.pvp.duel.state == COOP_DUEL_INTERRUPTED && !D.members && saw("interrupted with: joined 1 accepted 0 offer 55 epoch 3 temporary 1 playing 1 menu_or_chat 0 self 0"));
    CHECK(saw("interrupted, the parts of playing: the game's flag 1, Link read 1, map and event read 1 (event 0, loading 0)"));
    both(90); CHECK(peer.duel.state == COOP_DUEL_INTERRUPTED);
    log_n = 0; terms_available = 0; run(2500);                        /* nothing runs any more: no line, whatever the reads do */
    CHECK(!saw("the room's duel terms could not be read") && !saw("the room's accepted players could not be read") && !D.terms_ok);
    /* a changed rules epoch drops the held accepted players at once (they were read for the old epoch); idle, nothing is said */
    reset_adapter(); tick(30); CHECK(D.members && D.terms_ok);
    presentation_ok = 0; offer_now.rules.epoch++; log_n = 0; run(300);
    CHECK(!D.members && !saw("could not be read"));
    puts("PASS: a room read that failed is held for 1.5 s and said (once a second, with its reason); a Ready and a running duel carry on; a loss that lasts ends them with every fact in the log");
}
static void playing_held(void) {
    /* pvp2-f-02: one update in which hos_oot_coop_playing() was 0 ended a round. The host's play flag (host/oot_coop.c gate()) goes off when the
       game's play clock has not ticked for 2.5 s and on again at the next tick, so a stalled game closes it for a moment. Like the other reads it is
       held for 1.5 s after it was last on, and said; an event or a load is read directly and is never held; a flag that stays off is a real pause. */
    reach_active();
    log_n = 0; playing = 0; both(30); playing = 1; both(90);       /* ONE update with the flag off */
    CHECK(D.pvp.duel.state == COOP_DUEL_ACTIVE && peer.duel.state == COOP_DUEL_ACTIVE && !saw("state Interrupted"));
    CHECK(saw("the game's play flag is off") && saw("the game's play flag is on again after"));
    log_n = 0; playing = 0; both(600);                             /* a stall that lasts a while */
    CHECK(D.pvp.duel.state == COOP_DUEL_ACTIVE && peer.duel.state == COOP_DUEL_ACTIVE && !saw("state Interrupted"));
    CHECK(saw("the game's play flag is off: its play clock has not ticked lately (") && saw("the flag is kept for 1500 ms"));
    CHECK(log_count("the game's play flag is off") == 1);          /* said once, not at every update */
    both(500); CHECK(log_count("the game's play flag is off") == 2 && D.pvp.duel.state == COOP_DUEL_ACTIVE);   /* and again a second on, still inside the 1.5 s */
    playing = 1; log_n = 0; both(90);
    CHECK(saw("the game's play flag is on again after") && D.pvp.duel.state == COOP_DUEL_ACTIVE);
    log_n = 0; both(300); CHECK(!saw("play flag"));                 /* then quiet */
    /* the flag held does not hide an event or a load: those are read directly */
    log_n = 0; playing = 0; both(300); warp_event = 1; both(90);
    CHECK(D.pvp.duel.state == COOP_DUEL_INTERRUPTED && saw("state Interrupted")); warp_event = 0; playing = 1;
    reach_active(); warp_event = 1; both(90); CHECK(D.pvp.duel.state == COOP_DUEL_INTERRUPTED);   /* an event, with the flag on */
    warp_event = 0; reach_active(); warp_loading = 1; both(90); CHECK(D.pvp.duel.state == COOP_DUEL_INTERRUPTED); warp_loading = 0;
    /* off for good: once the 1.5 s ran out both games end, and the line carries the facts */
    reach_active(); log_n = 0; playing = 0; both(2000);
    CHECK(D.pvp.duel.state == COOP_DUEL_INTERRUPTED && saw("state Interrupted") && log_count("interrupted with:") == 1);
    CHECK(saw("interrupted with: joined 1 accepted 1 offer 55 epoch 3 temporary 1 playing 0 menu_or_chat 0 self 0"));
    CHECK(saw("interrupted, the parts of playing: the game's flag 0, Link read 1, map and event read 1 (event 0, loading 0)"));
    both(90); CHECK(peer.duel.state == COOP_DUEL_INTERRUPTED);
    log_n = 0; run(3000); CHECK(!saw("play flag"));                 /* nothing runs any more: no line, whatever the flag does */
    /* a Ready that is placing Link when the flag drops goes out on the held flag */
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    CHECK(hos_oot_coop_pvp_request()); tick(30); CHECK(D.arm == 2);
    log_n = 0; playing = 0; run(600);
    CHECK(D.pvp.has && sent_n == 1 && !saw("Ready refused") && saw("the game's play flag is off"));
    puts("PASS: the game's play flag is held for 1.5 s and said (once a second); an event or a load ends the duel at once; a flag off for good ends both games with the facts in the log");
}
static void arena_and_cancel(void) {
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    hos_oot_coop_pvp_request(); run(500); wire_to_peer(); peer_frame();
    CHECK(coop_pvp_ready(&peer, &peer_ctx, now_ms) == COOP_DUEL_OK);
    { CoopPvpMsg o[COOP_PVP_OUT]; unsigned n = coop_pvp_take_out(&peer, o, COOP_PVP_OUT); for (unsigned i = 0; i < n; i++) handler(2, 202, 1, o[i].bytes, sizeof o[i].bytes, NULL); }
    both(3300); CHECK(D.pvp.duel.state == COOP_DUEL_ACTIVE);
    /* walking out of the arena boundary is a lost spawn capability */
    wf(ACTOR + 0x31c, 30); both(90);
    CHECK(D.pvp.duel.state == COOP_DUEL_INTERRUPTED);
    /* cancel and the menu */
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    hos_oot_coop_pvp_request(); run(500); wire_to_peer(); peer_frame();
    CHECK(coop_pvp_ready(&peer, &peer_ctx, now_ms) == COOP_DUEL_OK);
    { CoopPvpMsg o[COOP_PVP_OUT]; unsigned n = coop_pvp_take_out(&peer, o, COOP_PVP_OUT); for (unsigned i = 0; i < n; i++) handler(2, 202, 1, o[i].bytes, sizeof o[i].bytes, NULL); }
    both(3300); CHECK(D.pvp.duel.state == COOP_DUEL_ACTIVE);
    unsigned before = sent_n; hos_oot_coop_pvp_cancel(); both(90);
    CHECK(D.pvp.duel.state == COOP_DUEL_INTERRUPTED && D.pvp.duel.reason == COOP_DUEL_PEER && sent_n > before && peer.duel.state == COOP_DUEL_INTERRUPTED);
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    hos_oot_coop_pvp_request(); run(500); wire_to_peer(); peer_frame();
    CHECK(coop_pvp_ready(&peer, &peer_ctx, now_ms) == COOP_DUEL_OK);
    { CoopPvpMsg o[COOP_PVP_OUT]; unsigned n = coop_pvp_take_out(&peer, o, COOP_PVP_OUT); for (unsigned i = 0; i < n; i++) handler(2, 202, 1, o[i].bytes, sizeof o[i].bytes, NULL); }
    both(3300); CHECK(D.pvp.duel.state == COOP_DUEL_ACTIVE);
    menu_open = 1; both(90); CHECK(D.pvp.duel.state == COOP_DUEL_INTERRUPTED); menu_open = 0;
    /* a send that cannot be queued is retried, then given up on */
    reset_adapter(); tick(30); start_peer(); D.slow_at = 0; tick(30);
    send_result = COOP_EVENT_FULL; hos_oot_coop_pvp_request(); run(500);
    CHECK(D.retry_n >= 1 && !sent_n);
    send_result = COOP_EVENT_QUEUED; run(90); CHECK(!D.retry_n && sent_n >= 1);
    puts("PASS: leaving the arena, a cancel and an open menu interrupt; a message that could not be queued is retried");
}
/* PvpNight: the descriptor is for ONE map (coop_arena_matches binds its map, build and variant; nothing in the runtime called it). A Ready in another map
   would have placed Link at the spawn's coordinates inside that other map (the placement is position only), and a map change in the middle of a duel
   must end it even when Link's coordinates still fall inside the arena's polygon. */
static void arena_map(void) {
    reset_adapter(); tick(30); D.slow_at = 0; tick(30);
    strcpy(map_now, "another-map");   /* Link stands at (0.5, 0, 7) in the fixture: inside the arena's polygon, in the wrong map */
    log_n = 0; CHECK(hos_oot_coop_pvp_request()); tick(30);
    CHECK(saw("Ready refused:") && saw("another-map") && saw("synthetic-fixture"));   /* the refusal names both maps */
    CHECK(!place_calls && !D.arm && !D.pvp.has && !sent_n);                         /* and nothing moved */
    strcpy(map_now, "synthetic-fixture"); log_n = 0; CHECK(hos_oot_coop_pvp_request()); tick(30);
    CHECK(!saw("Ready refused:") && place_calls == 1);                              /* the arena's own map places Link as before */
    reach_active();
    strcpy(map_now, "another-map"); log_n = 0; both(90);
    CHECK(D.pvp.duel.state == COOP_DUEL_INTERRUPTED && saw("state Interrupted") && !D.pvp.duel.score[0] && !D.pvp.duel.score[1]);
    both(90); CHECK(peer.duel.state == COOP_DUEL_INTERRUPTED);                      /* the other game is told, no point for anyone */
    log_n = 0; place_calls = 0; CHECK(hos_oot_coop_pvp_request()); both(90);        /* and a new Ready in the other map is refused too */
    CHECK(saw("Ready refused:") && !place_calls);
    puts("PASS: the arena's map is the only map a Ready places Link in; a map change ends a duel with no point");
}
static void kit_consent(void) {
    token_ok = accept_ok = 1; strcpy(token_text, "stamp-1");
    reset_adapter(); token_calls = accept_calls = 0; run(1000);
    CHECK(accept_calls == 1 && saw("consent was taken for the copy"));                  /* once, not every quarter second */
    strcpy(token_text, "stamp-2"); run(1000); CHECK(accept_calls == 2);                  /* a new stamp (another save load) is a new consent */
    reset_adapter(); token_calls = accept_calls = 0; temporary_now = 0; run(1000); CHECK(!accept_calls && !token_calls);   /* a normal save: never */
    reset_adapter(); token_calls = accept_calls = 0; offer_now.presence_accepted = 0; run(1000); CHECK(!accept_calls && !token_calls);   /* see-and-talk not accepted */
    reset_adapter(); token_calls = accept_calls = 0; token_ok = 0; run(1000); CHECK(token_calls >= 3 && !accept_calls);   /* no stamp yet: asked again */
    token_ok = 1; run(500); CHECK(accept_calls == 1);
    reset_adapter(); token_calls = accept_calls = 0; accept_ok = 0; run(1000); CHECK(accept_calls >= 3 && !saw("consent was taken"));   /* refused: tried again */
    accept_ok = 1; run(500); CHECK(saw("consent was taken for the copy"));
    puts("PASS: the native switch takes the readback-only kit's consent once per stamp, only on an accepted temporary copy, and retries a refusal");
}
static void queue_trace(void) {
    unsetenv("HOS_COOP_PVP_TRACE");
    reset_adapter(); queue_traces = 0; run(5000); CHECK(!queue_traces);                    /* tracing off: the flag queue is never read */
    setenv("HOS_COOP_PVP_TRACE", "1", 1);
    reset_adapter(); queue_traces = 0; run(3500); CHECK(queue_traces >= 3 && queue_traces <= 4);   /* about once a second in a joined room */
    run(150000); CHECK(queue_traces == QUEUE_TRACE_SAMPLES);                               /* and bounded */
    reset_adapter(); queue_traces = 0; view_now.state = COOP_LEFT; run(5000); CHECK(!queue_traces);   /* no room, no sample */
    unsetenv("HOS_COOP_PVP_TRACE");
    puts("PASS: the kit queue trace is off without HOS_COOP_PVP_TRACE, about once a second in a room, and bounded");
}
int main(int argc, char **argv) {
    CHECK(argc == 2);
    if (!strcmp(argv[1], "off")) { off_and_unsupported(); }
    else {
        setenv("HOS_COOP_PVP_NATIVE", "1", 1);
        switched_on(); native_reads(); refusals(); owners_before_ready(); arm_losses(); dropped_messages(); engine_refusal(); peer_readies_first(); a_duel(); body_unreadable(); slow_reads_held(); playing_held(); arena_and_cancel(); arena_map(); queue_trace(); kit_consent();
    }
    printf("PASS: %u adapter fixture assertions (%s)\n", checks, argv[1]);
    return 0;
}
