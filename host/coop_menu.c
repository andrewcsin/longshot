/* (longshot) The Insert menu's Co-op tab, the host's side (MkwVkHost.coop_view and coop_command, gpu/vk/vk_api.h): the room
   as the process's co-op session has it (host/coop.h) and as progress sync offers it (host/oot_coop.h: each member's
   identity key, the offer to accept, the maker's remedies), in the tab's terms, and what the tab asks turned into
   coop_configure, coop_command and progress sync's calls. The player's name and the relay are the tab's two fields
   (longshot_options.ini's coop_name= and coop_server=, which the menu saves and coop_init reads at the next start);
   making or joining a room from the tab switches co-op on with them for this run. Make a room makes a room of a new
   random secret, or of HOS_COOP_ROOM's (the environment only, as host/coop.c takes it: test sessions whose second game
   types a secret known before).
   HOS_COOP_DEMO=1: a made-up room instead, for pictures of the tab and for trying it without a relay; the session is never
   started and nothing is sent. It follows what the tab asks: Make a room connects for a second, then the player is the
   room's maker, alone; Saria comes in, unidentified for three seconds, then with her key, and Darunia with his; the room is
   offered for acceptance, and Darunia is away for a while; the maker may remove a player or reset the pools. Join a room
   (any valid secret) puts the player third in Malon's room, offered at once. Accept takes the offer, Leave leaves. All of
   it from the menu's thread. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop.h"
#include "coop_state.h"
#include "coop_profile.h"
#include "coop_duel_menu.h"
int hos_save_profile_ask(int returning);
#include "../gpu/vk/vk_api.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

int64_t hos_now_ns(void);
void hos_log(const char *fmt, ...);
int hos_ini_text(const char *key, char *out, size_t size);   /* host/nn_applet.c: longshot_options.ini's line */
/* host/oot_coop.h's calls for the menu (declared here: that header needs the lifted code's a64.h) */
int hos_oot_coop_offer(CoopOffer *out);
int hos_oot_coop_accept(uint32_t token);
int hos_oot_coop_presence_accept(uint32_t token);
int hos_oot_coop_kit_token(char *out, size_t cap);
int hos_oot_coop_kit_accept(const char *stamp, uint32_t token);
int hos_oot_coop_presentation(CoopRules *rules, uint32_t *members);
int hos_oot_coop_players_mismatch(int member, uint64_t session);
int hos_oot_coop_is_maker(void);
int hos_oot_coop_reset_pools(void);
int hos_oot_coop_remove_key(const char *fingerprint);
int hos_oot_coop_contributors(CoopContributor *out, int max);
int hos_oot_coop_rules_changed(void);
int hos_oot_coop_players_snapshot(int id, CoopPos *out, uint64_t *age_ms);
int hos_oot_coop_downed_member(int id, uint8_t *state, uint32_t *left_s);   /* (host/oot_coop_downed.c: what a member last said of itself; 0 when it is up or the layer is off) */
int hos_oot_destination(int index, const char **child, const char **adult);
int hos_oot_coop_warp_ask(int member, const char *key);
void hos_oot_coop_warp_note(char *out, size_t cap);

static char g_name[64], g_server[64];   /* as the tab's fields have them */
_Static_assert(HOS_COOP_STATE_OFF == (int)COOP_OFF && HOS_COOP_STATE_LEFT == (int)COOP_LEFT &&
                   HOS_COOP_STATE_CONNECTING == (int)COOP_CONNECTING && HOS_COOP_STATE_JOINED == (int)COOP_JOINED &&
                   HOS_COOP_STATE_RECONNECTING == (int)COOP_RECONNECTING && (int)HOS_COOP_MEMBERS == (int)COOP_MAX_MEMBERS,
               "vk_api.h's co-op states and members are host/coop.h's");

static void copy_text(char *out, size_t cap, const char *in) { snprintf(out, cap, "%s", in ? in : ""); }

/* A field left empty: the environment's, else the options file's, as coop_init takes them (the file's relay is not the
   field's when it is longer than the field holds) */
static const char *fallback(const char *field, const char *env, const char *key, char *buf, size_t cap) {
    if (field[0]) return field;
    if (getenv(env)) return getenv(env);
    return hos_ini_text(key, buf, cap) ? buf : "";
}
static const char *name_now(void) {
    static char buf[160];
    return fallback(g_name, "HOS_COOP_NAME", "coop_name", buf, sizeof buf);
}
static const char *server_now(void) {
    static char buf[160];
    return fallback(g_server, "HOS_COOP_SERVER", "coop_server", buf, sizeof buf);
}

static int demo_on(void) {
    static int on = -1;
    if (on < 0) on = env_on("HOS_COOP_DEMO");
    return on;
}

/* ---- the made-up room ---- */
static struct {
    int state, made, accepted, asks;   /* asks: the commands taken, for the view's version */
    unsigned removed;                  /* the made-up members the maker removed, a bit by id */
    int64_t since_ms;                  /* the last Make or Join */
    char code[24], status[96];
} g_demo = {HOS_COOP_STATE_OFF, 0, 0, 0, 0, 0, "", "a made-up room (HOS_COOP_DEMO=1): nothing is sent"};
enum { DEMO_CONNECT_MS = 1200, DEMO_SARIA_MS = 3000, DEMO_KEYS_MS = 6000, DEMO_AWAY_MS = 9000, DEMO_BACK_MS = 13000 };
static const uint32_t kDemoOffer = 0x5eed0c0bu;

static int64_t now_ms(void) { return hos_now_ns() / 1000000; }

static void demo_member(MkwVkCoopView *v, int id, const char *name, const char *key, int self, int maker, int away) {
    if (g_demo.removed >> id & 1) return;
    MkwVkCoopMember *m = &v->member[v->n++];
    m->id = id, m->self = (uint8_t)self, m->maker = (uint8_t)maker, m->away = (uint8_t)away;
    m->accepted = (uint8_t)(!self && key[0] && g_demo.accepted);
    copy_text(m->name, sizeof m->name, name), copy_text(m->key, sizeof m->key, key);
}

static void demo_view(MkwVkCoopView *v) {
    const int64_t t = now_ms() - g_demo.since_ms;
    const int connecting = g_demo.state == HOS_COOP_STATE_CONNECTING;
    if (connecting && t >= DEMO_CONNECT_MS)
        g_demo.state = HOS_COOP_STATE_JOINED, copy_text(g_demo.status, sizeof g_demo.status, "a made-up room (HOS_COOP_DEMO=1): nothing is sent");
    v->state = g_demo.state;
    copy_text(v->status, sizeof v->status, g_demo.status);
    copy_text(v->name, sizeof v->name, name_now()[0] ? name_now() : "Player-3c1e");
    if (g_demo.state == HOS_COOP_STATE_CONNECTING || g_demo.state == HOS_COOP_STATE_JOINED) copy_text(v->code, sizeof v->code, g_demo.code);
    int phase = 0;
    if (g_demo.state == HOS_COOP_STATE_JOINED) {
        v->ping_ms = 23;
        if (g_demo.made) {
            demo_member(v, 1, v->name, "4be1-07d2-9a3f-c615", 1, 1, 0);
            if (t >= DEMO_SARIA_MS) demo_member(v, 2, "Saria", t >= DEMO_KEYS_MS ? "7c1d-e842-3b90-a5f6" : "", 0, 0, 0);
            if (t >= DEMO_KEYS_MS) demo_member(v, 3, "Darunia", "d03a-5f17-c2e9-8b44", 0, 0, t >= DEMO_AWAY_MS && t < DEMO_BACK_MS);
            phase = t < DEMO_SARIA_MS ? 1 : t < DEMO_KEYS_MS ? 2 : t < DEMO_AWAY_MS ? 3 : t < DEMO_BACK_MS ? 4 : 5;
            v->unidentified = t >= DEMO_SARIA_MS && t < DEMO_KEYS_MS;
            v->offer = t >= DEMO_KEYS_MS ? kDemoOffer : 0;
        } else {
            demo_member(v, 1, "Malon", "a9e0-31c7-6d58-f2b4", 0, 1, 0);
            demo_member(v, 2, "Saria", "7c1d-e842-3b90-a5f6", 0, 0, 0);
            demo_member(v, 3, v->name, "4be1-07d2-9a3f-c615", 1, 0, 0);
            v->offer = kDemoOffer;
            phase = 6;
        }
        v->accepted = g_demo.accepted;
        v->terms = g_demo.accepted ? kDemoOffer : 0;   /* (a made-up room's terms are the whole offer's) */
        v->remedies = g_demo.made;
    }
    v->version = (uint32_t)(g_demo.asks << 8 | g_demo.state << 4 | phase);
}

static int demo_command(int cmd, const char *text, uint32_t number) {
    char secret[COOP_SECRET_LEN + 1];
    const int in_room = g_demo.state == HOS_COOP_STATE_CONNECTING || g_demo.state == HOS_COOP_STATE_JOINED;
    switch (cmd) {
    case HOS_COOP_CMD_MAKE:
    case HOS_COOP_CMD_JOIN:
        if (in_room) return 0;
        if (cmd == HOS_COOP_CMD_JOIN && !coop_secret_normalize(text ? text : "", secret)) return 0;
        if (cmd == HOS_COOP_CMD_MAKE) memcpy(secret, "K7XG2MRTB9DHW4PZ5N", sizeof secret);
        coop_secret_format(secret, g_demo.code);
        g_demo.state = HOS_COOP_STATE_CONNECTING, g_demo.made = cmd == HOS_COOP_CMD_MAKE, g_demo.accepted = 0, g_demo.removed = 0;
        g_demo.since_ms = now_ms();
        copy_text(g_demo.status, sizeof g_demo.status, cmd == HOS_COOP_CMD_MAKE ? "made up: making a room" : "made up: joining the room");
        break;
    case HOS_COOP_CMD_LEAVE:
        if (!in_room) return 0;
        g_demo.state = HOS_COOP_STATE_LEFT, g_demo.code[0] = 0;
        copy_text(g_demo.status, sizeof g_demo.status, "made up: left the room");
        break;
    case HOS_COOP_CMD_ACCEPT: {
        MkwVkCoopView v;
        memset(&v, 0, sizeof v);
        demo_view(&v);
        if (!v.offer || number != v.offer || v.accepted) return 0;
        g_demo.accepted = 1;
        copy_text(g_demo.status, sizeof g_demo.status, "accepted: your save was copied first (made up: nothing copied)");
        break;
    }
    case HOS_COOP_CMD_REMOVE: {   /* (the member of that key, from the maker's room) */
        MkwVkCoopView v;
        memset(&v, 0, sizeof v);
        demo_view(&v);
        int id = 0;
        for (int i = 0; i < v.n; i++)
            if (!v.member[i].self && v.member[i].key[0] && text && !strcmp(text, v.member[i].key)) id = v.member[i].id;
        if (!v.remedies || !id) return 0;
        g_demo.removed |= 1u << id;
        copy_text(g_demo.status, sizeof g_demo.status, "made up: the player was removed");
        break;
    }
    case HOS_COOP_CMD_RESET_POOLS:
        if (!g_demo.made || g_demo.state != HOS_COOP_STATE_JOINED) return 0;
        copy_text(g_demo.status, sizeof g_demo.status, "made up: the pools were reset");
        break;
    default:
        return 1;   /* (the name and the relay: kept above, nothing to do in a made-up room) */
    }
    g_demo.asks++;
    return 1;
}

/* ---- the interface ---- */
int hos_coop_menu_feature(int index, MkwVkCoopFeature *out) {
    _Static_assert((int)COOP_FEATURE_MAX == (int)HOS_COOP_FEATURES, "the menu can hold every registered feature");
    const CoopFeatureRule *d = coop_feature_at(index);
    if (!d || !out) return 0;
    *out = (MkwVkCoopFeature){d->id, d->lo, d->hi, d->def, d->key, d->name, d->help};
    return 1;
}

/* Reuse the reviewed destination vocabulary, not packet text or a new extracted map-name table.
   An age variant with a different base name has no safe label in that vocabulary. */
static int friend_place(const char *area) {
    const char *child, *adult;
    for (int i = 0; i < 128 && hos_oot_destination(i, &child, &adult); i++) {
        if (child && !strcmp(area, child)) return i + 1;
        if (adult && !strcmp(area, adult)) {
            if (!child || (strcspn(child, "_") == strcspn(adult, "_") &&
                           !memcmp(child, adult, strcspn(child, "_")))) return i + 1;
            return -1;
        }
    }
    return -1;
}

static void friend_information(MkwVkCoopMember *m, const CoopRules *rules) {
    int permissions = 0;
    CoopPos pose;
    uint64_t age = 0;
    if (!m->accepted || m->self || m->away || !coop_feature_present(rules, COOP_RULE_PRESENCE, &permissions) ||
        !hos_oot_coop_players_snapshot(m->id, &pose, &age) || age >= 3000 || !(pose.flags & COOP_POS_IN_WORLD)) return;
    if ((permissions & COOP_PRESENCE_PLACE) && pose.area[0]) m->place = friend_place(pose.area);
    if (permissions & COOP_PRESENCE_HEALTH) m->health_q = pose.health_q, m->max_health_q = pose.max_health_q;
}

/* The word the tab shows beside an accepted member (gpu/vk/vk_api.h's HOS_COOP_PATH_*; docs/coop.md, "The Co-op tab"): direct when a
   direct path was found and proven; checking while one is looked for (addresses gathered, then tried) or one that went quiet is
   looked at again (suspect: the messages then go both ways); relay in every other state: none yet, none made (the member's relay is
   on its PC), or one that failed and waits to try again (the relay carries the messages meanwhile, for 10 to 120 s: not checking) */
static uint8_t path_tag(int state) {
    switch (state) {
    case COOP_PATH_RELAY:
    case COOP_PATH_WAIT: return HOS_COOP_PATH_RELAY;
    case COOP_PATH_GATHER:
    case COOP_PATH_CHECK:
    case COOP_PATH_SUSPECT: return HOS_COOP_PATH_CHECKING;
    case COOP_PATH_DIRECT: return HOS_COOP_PATH_DIRECT;
    default: return HOS_COOP_PATH_NONE;
    }
}

void hos_coop_menu_view(MkwVkCoopView *out) {
    memset(out, 0, sizeof *out);
    if (demo_on()) {
        demo_view(out);
        return;
    }
    CoopView v;
    coop_view_get(&v);
    out->version = v.version;
    out->state = (int32_t)v.state;
    copy_text(out->code, sizeof out->code, v.code);
    copy_text(out->name, sizeof out->name, v.name);
    copy_text(out->status, sizeof out->status, v.status);
    out->ping_ms = v.ping_ms;
    out->temporary_save = coop_profile_active();
    copy_text(out->save_note, sizeof out->save_note, coop_profile_note());
    hos_oot_coop_warp_note(out->travel_note, sizeof out->travel_note);
    for (int i = 0; i < v.n && i < COOP_MAX_MEMBERS && out->n < HOS_COOP_MEMBERS; i++) {
        MkwVkCoopMember *m = &out->member[out->n++];
        m->id = v.member[i].id;
        m->self = v.member[i].id == v.self;
        m->pos_incompatible = (uint8_t)hos_oot_coop_players_mismatch(m->id, v.member[i].session);
        m->maker = v.member[i].maker || (v.maker && v.member[i].id == v.maker);
        m->away = v.member[i].away != 0;
        uint8_t downed = 0;
        uint32_t left_s = 0;
        if (hos_oot_coop_downed_member(m->id, &downed, &left_s)) m->downed = downed, m->downed_left_s = (uint16_t)(left_s > UINT16_MAX ? UINT16_MAX : left_s);
        copy_text(m->name, sizeof m->name, v.member[i].name);
    }
    if (v.state != COOP_JOINED && v.state != COOP_RECONNECTING) return;
    /* (progress sync: the others' keys from the offer, which it makes while the room is not accepted and keeps, accepted,
       with its acceptance; this player's own key from the pools' list, which marks it) */
    CoopOffer offer;
    const int has = hos_oot_coop_offer(&offer);
    if (offer.refusal[0]) copy_text(out->status, sizeof out->status, offer.refusal);
    if (offer.rules.epoch) {
        out->rules_epoch = offer.rules.epoch;
        out->membership_revision = offer.membership_revision;
        out->pool_epoch = offer.pool_epoch;
        _Static_assert((int)COOP_CAT_N == (int)HOS_COOP_RULE_CATEGORIES, "all signed categories are previewed");
        memcpy(out->category, offer.rules.mode, sizeof out->category);
        copy_text(out->maker_key, sizeof out->maker_key, offer.maker_key);
        out->feature_count = offer.rules.features.count <= HOS_COOP_FEATURES ? offer.rules.features.count : 0;
        for (unsigned i = 0; i < out->feature_count; i++) {
            const uint8_t *p = offer.rules.features.bytes + 3 * i;
            const unsigned v = (unsigned)p[1] | (unsigned)p[2] << 8;
            out->feature_id[i] = p[0], out->feature_value[i] = (int16_t)(v >= 32768 ? (int)v - 65536 : (int)v);
            if (p[0] == COOP_RULE_ROOM_MODE) {
                copy_text(out->room_title, sizeof out->room_title, out->feature_value[i] == COOP_ROOM_COOP ? "CO-OP" :
                          out->feature_value[i] == COOP_ROOM_PVP_SETUP ? "PvP room setup" : "Unsupported room mode");
                if (!offer.refusal[0] && out->feature_value[i] == COOP_ROOM_PVP_SETUP)
                    copy_text(out->status, sizeof out->status, "This build cannot start a fight. Ready is unavailable; no progress is shared.");
            }
        }
    }
    out->terms = offer.terms;   /* (the terms alone, whoever else waits: also while the offer is not accepted as a whole, or not made yet) */
    if (has) {
        out->offer = offer.token, out->accepted = out->temporary_save ? offer.presence_accepted : offer.accepted;
        out->unidentified = offer.unidentified;
    }
    /* (each member by itself, also while the offer as a whole is not accepted, or not there for a few seconds: a friend this player accepted stays accepted
       while a newcomer waits, and the newcomer shows as not accepted) */
    for (int j = 0; j < offer.n && j < COOP_MAX_MEMBERS; j++)
        for (int k = 0; k < out->n; k++)
            if (out->member[k].id == offer.member[j].id && !out->member[k].self) {
                copy_text(out->member[k].key, sizeof out->member[k].key, offer.member[j].key);
                if (out->temporary_save && offer.member[j].heard && offer.member[j].name[0])
                    copy_text(out->member[k].name, sizeof out->member[k].name, offer.member[j].name);
                out->member[k].accepted = (uint8_t)((out->accepted || offer.member[j].accepted) && offer.member[j].key[0] &&
                                                   !offer.member[j].removed && !offer.member[j].accepted_as[0]);
            }
    /* (the path layer's word for each friend this player accepted: none while coop_direct is off, there is no layer then) */
    for (int k = 0; k < out->n; k++) {
        CoopPathInfo path;
        if (out->member[k].accepted && coop_path_info(out->member[k].id, &path))
            out->member[k].path = path_tag(path.state);
    }
    CoopRules presented_rules;
    uint32_t presented_members = 0;
    if (hos_oot_coop_presentation(&presented_rules, &presented_members))
        for (int k = 0; k < out->n; k++)
            if (presented_members & (1u << out->member[k].id)) friend_information(&out->member[k], &presented_rules);
    hos_oot_coop_kit_token(out->kit_token, sizeof out->kit_token);
    /* (a member refused for its co-op version, host/coop.c's gate: the tab says who and what to do, in two lines, whatever else it had to say;
       the second is the save's own note when there is one: the status line holds who and which way the version differs) */
    for (int k = 0; k < v.n; k++) {
        CoopVersionWords words;
        if (!coop_peer_words(&v.member[k], &words)) continue;
        copy_text(out->status, sizeof out->status, words.line1);
        if (!out->save_note[0]) copy_text(out->save_note, sizeof out->save_note, words.line2);
        break;
    }
    CoopContributor who[COOP_MAX_MEMBERS * 2];
    const int n = hos_oot_coop_contributors(who, COOP_MAX_MEMBERS * 2);
    for (int j = 0; j < n; j++)
        for (int k = 0; k < out->n; k++)
            if (who[j].self && out->member[k].self) copy_text(out->member[k].key, sizeof out->member[k].key, who[j].key);
    out->remedies = hos_oot_coop_is_maker();
    hos_coop_duel_menu_view(out, &v, &offer);
}

/* The same read-only status copied into the tab above, without its room secret or progress offer. */
void hos_coop_menu_status(char *out, size_t cap) {
    CoopView v;
    coop_view_get(&v);
    copy_text(out, cap, v.status);
}

int hos_coop_menu_command(int cmd, const char *text, uint32_t number) {
    if (cmd == HOS_COOP_CMD_DIRECT)   /* (a number that is no mode never reaches the session; the made-up room has none) */
        return number <= COOP_DIRECT_ON && (demo_on() || coop_set_direct_mode((int)number));
    if (cmd == HOS_COOP_CMD_NAME || cmd == HOS_COOP_CMD_SERVER) {
        char host[160];
        uint16_t port = 0;
        if (cmd == HOS_COOP_CMD_SERVER && text && *text && !coop_server_parse(text, host, sizeof host, &port)) return 0;
        copy_text(cmd == HOS_COOP_CMD_NAME ? g_name : g_server, sizeof g_name, text);
        if (demo_on()) return 1;
        CoopView v;
        coop_view_get(&v);
        /* (number 1: the field's Enter, applied now to a session that runs: a new name rejoins under it, a new relay leaves the
           room. 0: the saved value at the start, for the next Make or Join) */
        return !number || v.state == COOP_OFF || coop_configure(1, name_now(), server_now());
    }
    if (demo_on()) return demo_command(cmd, text, number);
    char secret[COOP_SECRET_LEN + 1];
    switch (cmd) {
    case HOS_COOP_CMD_MAKE:
    case HOS_COOP_CMD_JOIN: {
        /* (Make: a new random secret, or HOS_COOP_ROOM's, from the environment only: a test session's known room) */
        const char *room = cmd == HOS_COOP_CMD_MAKE ? getenv("HOS_COOP_ROOM") : text;
        const int have = room && *room && coop_secret_normalize(room, secret);
        if (cmd == HOS_COOP_CMD_JOIN && !have) return 0;
        if (!coop_configure(1, name_now(), server_now())) {
            hos_log("coop: the Co-op tab could not switch co-op on");
            return 0;
        }
        return coop_command(cmd == HOS_COOP_CMD_MAKE ? COOP_CMD_CREATE : COOP_CMD_JOIN, have ? secret : NULL);
    }
    case HOS_COOP_CMD_LEAVE:
        return coop_command(COOP_CMD_LEAVE, NULL);
    case HOS_COOP_CMD_ACCEPT:   /* (progress sync copies the save first, then takes the room's values) */
        return hos_oot_coop_accept(number);
    case HOS_COOP_CMD_PRESENCE_ACCEPT:
        return hos_oot_coop_presence_accept(number);
    case HOS_COOP_CMD_KIT_ACCEPT:
        return hos_oot_coop_kit_accept(text, number);
    case HOS_COOP_CMD_REMOVE:
        return text && *text && hos_oot_coop_remove_key(text);
    case HOS_COOP_CMD_RESET_POOLS:
        return hos_oot_coop_reset_pools();
    case HOS_COOP_CMD_RULES_CHANGED:
        return hos_oot_coop_rules_changed();
    case HOS_COOP_CMD_GO_FRIEND:
        return number >= 1 && number <= COOP_MAX_MEMBERS && hos_oot_coop_warp_ask((int)number, text);
    case HOS_COOP_CMD_DUEL_READY:
        return hos_coop_duel_menu_ready(text, number);
    case HOS_COOP_CMD_TEMP_SAVE: {
        CoopView v;
        coop_view_get(&v);
        const int returning = coop_profile_active();
        if (!returning && v.state != COOP_OFF && v.state != COOP_LEFT) return 0;
        if (returning) coop_shutdown();
        return hos_save_profile_ask(returning);
    }
    default:
        return 0;
    }
}
