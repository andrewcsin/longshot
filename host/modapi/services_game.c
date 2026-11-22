/* The services of API 0.1 that read the game: game.state, game.flags.* and player.state (host/modapi/longshot_api.h's
   lsapi_impl_*), each through a game service of milestone M3 (the Modding API Plan): reading the game's memory belongs to
   host/game/, where no other host file is to hold a guest address for game state, not to the script runtime. All of them
   are called on the game's main thread at the acquire phase (the runtime's frame and update), where the services are
   made to be read (host/game/state.h and player.h say what may be mid-update there).

   game.flags reads M3's flags service (host/game/flags.h, the one reader of GameDataMgr): a flag is named by the game's
   own name ("PlayerStatus.Life"), hashed as the game hashes it, and is a flag when a Bool (0 or 1), Int, Enum or UInt
   container holds it. (Longshot's own name list, which the API's docs promise, does not exist yet: any name the game
   has is a flag here, and Float and String64 flags are not ones game.flags reads.) Every read is bounded, so the acquire
   phase may read it; the values are as the game left them.

   game.state reads host/game/state.h (game_state_read), player.state host/game/player.h (game_player_read). A schema
   field's feature (modapi/schema/types.toml, named by its record's path) is on when the service says this build provides
   the service's field (game_state_features, game_player_features); a field whose feature is off reads null (the
   runtime's field_to_js). Both records carry the frame they were read in (modrt_frame_no), and the runtime keeps each
   for the rest of that frame:

     schema (types.toml)            service                            feature
     GameState.mode                 GameState.mode (GAME_STATE_MODE)   game.state (title until the game's flags exist)
     GameState.map                  .map (GAME_STATE_MAP)              (game.state) the game's own name of the map
                                                                       (Sequence_CurrentBanc): Longshot's name list,
                                                                       which the schema's doc names, does not exist yet
     GameState.age                  .child (GAME_STATE_AGE)            (game.state)
     GameState.timeOfDay            .hours (GAME_STATE_TIME_OF_DAY)    game.state.timeOfDay: the world's clock, as the
                                                                       game's QueryWorldGetCurrentTime reads it (null on
                                                                       the title, or when it cannot be read)
     player.state() is null         .present (GAME_PLAYER_PRESENT)     player.state
     PlayerState.position           .pos (GAME_PLAYER_POS)             player.state.position
     PlayerState.velocity           .vel (GAME_PLAYER_VEL)             player.state.velocity: his character controller's
                                                                       body's (0 in a frame it cannot be read)
     PlayerState.life, maxLife      .life, .max_life                   player.state.life, player.state.maxLife
     PlayerState.rupees             .rupees                            player.state.rupees
     PlayerState.maxRupees          .wallet (GAME_PLAYER_WALLET)       player.state.maxRupees: the Int flag the pouch's
                                                                       caps name for rupees (0 before the game sets it)
     PlayerState.skulltulas         .tokens (GAME_PLAYER_TOKENS)       player.state.skulltulas: the pouch's count of
                                                                       Item_Token_Gold, made on the game's thread every 2 s
                                                                       (host/hos_main.c; null before the first)
     PlayerState.heartPieces        .pieces (GAME_PLAYER_PIECES)       player.state.heartPieces: host/oot_heart_containers.c's
                                                                       total, the same; null until the boss containers' ids
                                                                       are read (hos_oot_heart_containers_want, at the
                                                                       first player.state(), on a thread of its own)

   While Link is not present (the title screen, loading) player.state() is null: the service reads life and rupees from
   the flags in menus too, which are left out here for that. A feature that is absent makes has() say false and a
   manifest that requires it stays off with the reason "feature". The tests (tests/modrt_test.c) put a scripted game in
   this file's place.

   Writes (game.flags.set, player.set) are host/modapi/writes.c's: it holds the rules, queues what passes and makes the
   writes after update, calling the game's half here (modrt_game_flag_*), which finds a flag as game.flags.get does and
   writes it through the flags service: a switch through the game's own Bool setter (game_flag_set_bool_queued,
   host/game/flag_set.c), a counter in place (game_flag_set_int). Their features:

     game.flags.set             the game's Bool setter in this build (game_has): without it a switch could only be
                                written in place, which the save does not keep (host/hos_main.c oot_teleport)
     player.set                 Link's life, heart containers and rupees read (the fields it writes, and life's bound)
     player.setPosition         Link's actor (the player service) and the controller's ChangePosition in this build
                                (game_actors_features' GAME_ACTORS_WRITE_POS): made by actors.c's writes */
#include "modrt_internal.h"
#include "mod_content.h"

#include <string.h>

#include "game/flags.h"
#include "game/game.h"
#include "game/actors.h"
#include "game/items.h"
#include "game/player.h"
#include "../oot_heart_containers.h"   /* (hos_oot_heart_containers_want: heartPieces' ids) */
#include "game/spawn.h"
#include "game/attach.h"
#include "game/queries.h"
#include "game/rewards.h"
#include "game/rules.h"
#include "game/state.h"

bool modrt_game_has(lsapi_feature f) {
    const unsigned state = game_state_features(), player = game_player_features(), items = game_items_features();
    switch (f) {
    case LSAPI_FEATURE_GAME_FLAGS:
    case LSAPI_FEATURE_GAME_FLAGS_GET:
    case LSAPI_FEATURE_GAME_FLAGS_HAS:
        return true;
    case LSAPI_FEATURE_GAME_STATE: return (state & GAME_STATE_MODE) != 0;
    case LSAPI_FEATURE_GAME_AFTER: return (state & GAME_STATE_MODE) != 0;   /* (game time passes in play: the mode says when) */
    case LSAPI_FEATURE_GAME_STATE_TIME_OF_DAY: return (state & GAME_STATE_TIME_OF_DAY) != 0;
    case LSAPI_FEATURE_PLAYER:
    case LSAPI_FEATURE_PLAYER_STATE: return (player & GAME_PLAYER_PRESENT) != 0;
    case LSAPI_FEATURE_PLAYER_STATE_POSITION: return (player & GAME_PLAYER_POS) != 0;
    case LSAPI_FEATURE_PLAYER_STATE_VELOCITY: return (player & GAME_PLAYER_VEL) != 0;
    case LSAPI_FEATURE_PLAYER_STATE_LIFE: return (player & GAME_PLAYER_LIFE) != 0;
    case LSAPI_FEATURE_PLAYER_STATE_MAX_LIFE: return (player & GAME_PLAYER_MAX_LIFE) != 0;
    case LSAPI_FEATURE_PLAYER_STATE_RUPEES: return (player & GAME_PLAYER_RUPEES) != 0;
    case LSAPI_FEATURE_PLAYER_STATE_MAX_RUPEES: return (player & GAME_PLAYER_WALLET) != 0;
    case LSAPI_FEATURE_PLAYER_STATE_SKULLTULAS: return (player & GAME_PLAYER_TOKENS) != 0;
    case LSAPI_FEATURE_PLAYER_STATE_HEART_PIECES: return (player & GAME_PLAYER_PIECES) != 0;
    case LSAPI_FEATURE_GAME_FLAGS_SET: return game_has(GAME_FLAG_SETTER_BOOL) != 0;
    /* the game's moments (host/modapi/game_events.c over host/game/watch.h): the map loads need the load flag and the map
       state.c reads, the save requests the site save.request (an engine site of OoT's table: on from the start), a
       watched flag the flags service. textShown (a filter) is not: its place in the game is not found
       (docs/dev/reference/game-events.md), so it is absent (the default below) */
    case LSAPI_FEATURE_GAME_MAP_LOADING:
    case LSAPI_FEATURE_GAME_MAP_LOADED:
        return (state & (GAME_STATE_LOADING | GAME_STATE_MAP)) == (GAME_STATE_LOADING | GAME_STATE_MAP);
    case LSAPI_FEATURE_GAME_SAVE_WRITING: return (state & GAME_STATE_MODE) != 0;
    case LSAPI_FEATURE_GAME_FLAG_CHANGED: return true;
    /* (paused: the mods' pauses on every build, the game's own where its pause manager is known: host/game/pause.h) */
    case LSAPI_FEATURE_GAME_PAUSED: return true;
    case LSAPI_FEATURE_PLAYER_SET:
        return (player & (GAME_PLAYER_LIFE | GAME_PLAYER_MAX_LIFE | GAME_PLAYER_RUPEES)) ==
               (GAME_PLAYER_LIFE | GAME_PLAYER_MAX_LIFE | GAME_PLAYER_RUPEES);
    /* (Link moved by his controller's method, made by the site actors.write as actors.setPosition: host/modapi/actors.c) */
    case LSAPI_FEATURE_PLAYER_SET_POSITION:
        return (player & GAME_PLAYER_PRESENT) && (game_actors_features() & GAME_ACTORS_WRITE_POS);
    /* items (host/modapi/items.c over host/game/items.h): checks need the game's flags, granted the pouch's add (its sites),
       grant and pending the event action that gives, held the pouch's count */
    case LSAPI_FEATURE_ITEMS: return items != 0;
    case LSAPI_FEATURE_ITEMS_CHECKED: return (items & GAME_ITEMS_CHECKED) != 0;
    case LSAPI_FEATURE_ITEMS_GRANTED: return (items & GAME_ITEMS_GRANTED) != 0;
    case LSAPI_FEATURE_ITEMS_GRANT:
    case LSAPI_FEATURE_ITEMS_PENDING: return (items & GAME_ITEMS_GIVE) != 0;
    case LSAPI_FEATURE_ITEMS_HELD: return (items & GAME_ITEMS_HELD) != 0;
    case LSAPI_FEATURE_ITEMS_REMOVE: return (items & GAME_ITEMS_GIVE) != 0;   /* (the give's action, a negative count) */
    /* data rules (host/modapi/rules.c over host/game/rules.h): the damage path their sites are at */
    case LSAPI_FEATURE_RULES:
    case LSAPI_FEATURE_RULES_REMOVE: return game_rules_features() != 0;
    case LSAPI_FEATURE_RULES_DAMAGE_TAKEN:
    case LSAPI_FEATURE_RULES_DAMAGE_TAKEN_ADD:
    case LSAPI_FEATURE_RULES_DAMAGE_DEALT:
    case LSAPI_FEATURE_RULES_DAMAGE_DEALT_ADD: return (game_rules_features() & GAME_RULES_DAMAGE) != 0;
    /* (actor-life rules: the life component's set-up their sites are in) */
    case LSAPI_FEATURE_RULES_ACTOR_LIFE:
    case LSAPI_FEATURE_RULES_ACTOR_LIFE_ADD: return (game_rules_features() & GAME_RULES_SPAWN) != 0;
    /* rewards (host/game/rewards.h): the drop reader whose callers their sites are after */
    /* (skipped events: the opening sites, host/game/skips.h; every Ocarina of Time build has them) */
    case LSAPI_FEATURE_RULES_SKIPS:
    case LSAPI_FEATURE_RULES_SKIPS_ADD: return !hos_game_is_mkw();
    case LSAPI_FEATURE_RULES_REWARDS:
    case LSAPI_FEATURE_RULES_REWARDS_ADD: return game_rewards_features() != 0;
    /* actors (host/modapi/actors.c over host/game/actors.h): the list needs GameActor's method, died the life component */
    case LSAPI_FEATURE_ACTORS:
    case LSAPI_FEATURE_ACTORS_LIST:
    case LSAPI_FEATURE_ACTORS_INFO:
    case LSAPI_FEATURE_ACTORS_ALIVE:
    case LSAPI_FEATURE_ACTORS_SPAWNED:
    case LSAPI_FEATURE_ACTORS_REMOVED: return (game_actors_features() & GAME_ACTORS_LIST) != 0;
    case LSAPI_FEATURE_ACTORS_DIED: return (game_actors_features() & GAME_ACTORS_LIFE) != 0;
    /* (writes, made by the site actors.write: life with the life component, position with the controller's method) */
    case LSAPI_FEATURE_ACTORS_SET_LIFE: return (game_actors_features() & GAME_ACTORS_WRITE_LIFE) != 0;
    case LSAPI_FEATURE_ACTORS_SET_POSITION: return (game_actors_features() & GAME_ACTORS_WRITE_POS) != 0;
    case LSAPI_FEATURE_ACTORS_SET_ROTATION: return (game_actors_features() & GAME_ACTORS_WRITE_ROT) != 0;
    case LSAPI_FEATURE_ACTORS_SET_VELOCITY: return (game_actors_features() & GAME_ACTORS_WRITE_VEL) != 0;
    case LSAPI_FEATURE_ACTORS_SET_VISIBLE: return (game_actors_features() & GAME_ACTORS_WRITE_SHOWN) != 0;
    /* (a bomb lit by its own tree: the site actors.lights at QueryShootableGetState's answer) */
    case LSAPI_FEATURE_ACTORS_LIGHT: return (game_actors_features() & GAME_ACTORS_LIGHT) != 0;
    /* (attaching: the model bind's routines, made at the site actors.bind; answers: the queries' functions) */
    case LSAPI_FEATURE_ACTORS_ATTACH:
    case LSAPI_FEATURE_ACTORS_DETACH:
    case LSAPI_FEATURE_ACTORS_ATTACHED: return game_attach_features() && (game_actors_features() & GAME_ACTORS_LIST);
    case LSAPI_FEATURE_ACTORS_ANSWER: return game_queries_features() && (game_actors_features() & GAME_ACTORS_LIST);
    /* (each hit: the damage rules' site, noted while a mod listens) */
    case LSAPI_FEATURE_ACTORS_DAMAGED:
        return (game_actors_features() & GAME_ACTORS_LIFE) && (game_rules_features() & GAME_RULES_DAMAGE);
    /* (the liftables' events: the liftable component's state, read by the list's poll) */
    case LSAPI_FEATURE_ACTORS_LIFTED:
    case LSAPI_FEATURE_ACTORS_THROWN:
    case LSAPI_FEATURE_ACTORS_DROPPED: return (game_actors_features() & GAME_ACTORS_LIST) != 0;
    /* (spawning: the spawner's build and routines, host/game/spawn.h; the made actor's key is the list's) */
    case LSAPI_FEATURE_ACTORS_SPAWN:
    case LSAPI_FEATURE_ACTORS_REMOVE: return game_spawn_features() && (game_actors_features() & GAME_ACTORS_LIST);
    /* the world (host/modapi/world.c): no build casts a ray yet (docs/dev/reference/world.md); travel and the age switch
       are the host's own map change (host/modapi/travel.c over host/hos_main.c), in every Ocarina of Time build */
    case LSAPI_FEATURE_WORLD_RAY: return false;
    case LSAPI_FEATURE_WORLD:
    case LSAPI_FEATURE_WORLD_DESTINATIONS:
    case LSAPI_FEATURE_WORLD_TRAVEL:
    case LSAPI_FEATURE_PLAYER_SET_AGE: return !hos_game_is_mkw();
    /* the world's state by name: the game's own flags (host/modapi/worldstate.c) */
    case LSAPI_FEATURE_WORLD_STATES:
    case LSAPI_FEATURE_WORLD_STATE:
    case LSAPI_FEATURE_WORLD_SET_STATE: return !hos_game_is_mkw();
    default: return modrt_input_game_has(f);   /* (input, camera and pause: services_input.c) */
    }
}

int modrt_game_mode(void) {
    GameState s;
    game_state_read(&s);
    if (!(s.have & GAME_STATE_MODE)) return -1;
    switch (s.mode) {
    case GAME_MODE_LOADING: return LSAPI_GAME_MODE_LOADING;
    case GAME_MODE_PLAY: return modrt_pause_held() ? LSAPI_GAME_MODE_PAUSED : LSAPI_GAME_MODE_PLAY;   /* (a mod's pause) */
    case GAME_MODE_PAUSED: return LSAPI_GAME_MODE_PAUSED;
    case GAME_MODE_MOVIE: return LSAPI_GAME_MODE_MOVIE;
    default: return LSAPI_GAME_MODE_TITLE;
    }
}

lsapi_status lsapi_impl_game_state(lsapi_ctx *ctx, lsapi_game_state *out) {
    (void)ctx;
    /* (the map's text stays valid until the next call: the runtime copies it into the script's at once, on this thread) */
    static char map[sizeof ((GameState *)0)->map];
    GameState s;
    memset(out, 0, sizeof *out);
    out->frame = modrt_frame_no;
    game_state_read(&s);
    switch (s.have & GAME_STATE_MODE ? s.mode : GAME_MODE_TITLE) {
    case GAME_MODE_LOADING: out->mode = LSAPI_GAME_MODE_LOADING; break;
    case GAME_MODE_PLAY: out->mode = modrt_pause_held() ? LSAPI_GAME_MODE_PAUSED : LSAPI_GAME_MODE_PLAY; break;
    case GAME_MODE_PAUSED: out->mode = LSAPI_GAME_MODE_PAUSED; break;
    case GAME_MODE_MOVIE: out->mode = LSAPI_GAME_MODE_MOVIE; break;
    default: out->mode = LSAPI_GAME_MODE_TITLE; break;
    }
    const size_t n = strnlen(s.map, sizeof s.map);
    if (s.have & GAME_STATE_MAP && n && modrt_utf8(s.map, n)) {   /* (the game's names are ASCII; anything else: nothing) */
        memcpy(map, s.map, n);
        out->has_map = true, out->map = (lsapi_str){map, n};
    }
    if (s.have & GAME_STATE_AGE) out->has_age = true, out->age = s.child ? LSAPI_AGE_CHILD : LSAPI_AGE_ADULT;
    if (s.have & GAME_STATE_TIME_OF_DAY && s.hours >= 0 && s.hours < 24)
        out->has_time_of_day = true, out->time_of_day = s.hours;
    return LSAPI_OK;
}

/* A number flag of that name: 1 with its value, 0 none, -1 the game's flags are not made yet (the first frames) */
static int flag_value(lsapi_str name, int64_t *v) {
    const uint64_t mgr = game_flags_mgr();
    if (!mgr) return -1;
    const uint32_t hash = game_flag_hash(name.ptr, name.len);
    int b;
    if (game_flag_bool(mgr, hash, &b)) {
        *v = b;
        return 1;
    }
    static const int kinds[] = {GAME_FLAG_INT, GAME_FLAG_ENUM, GAME_FLAG_UINT};
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++)
        if (game_flag_number(mgr, kinds[k], hash, v)) return 1;
    return 0;
}

/* (a name with a ":" that names no content flag: the same refusal as a name the game does not have) */
static lsapi_status no_flag(lsapi_ctx *ctx, lsapi_str name) {
    modrt_message(ctx, "no flag named \"%.*s\" in this game build (\":id\" names one of your mod's content flags, "
                  "\"<mod>:id\" another mod's)", (int)(name.len > 80 ? 80 : name.len), name.ptr);
    return LSAPI_E_UNKNOWN_NAME;
}

lsapi_status lsapi_impl_game_flags_get(lsapi_ctx *ctx, lsapi_str name, int64_t *out) {
    *out = 0;
    char buf[MOD_CONTENT_NAME];
    if (!modrt_flag_name(ctx->mod, name, buf, sizeof buf, &name)) return no_flag(ctx, name);
    const int r = flag_value(name, out);
    if (r > 0) return LSAPI_OK;
    if (r < 0) modrt_message(ctx, "the game's flags are not made yet (flags.has says false until they are)");
    else modrt_message(ctx, "no flag named \"%.*s\" in this game build", (int)(name.len > 80 ? 80 : name.len), name.ptr);
    return LSAPI_E_UNKNOWN_NAME;
}

lsapi_status lsapi_impl_game_flags_has(lsapi_ctx *ctx, lsapi_str name, bool *out) {
    int64_t v;
    char buf[MOD_CONTENT_NAME];
    *out = modrt_flag_name(ctx->mod, name, buf, sizeof buf, &name) && flag_value(name, &v) > 0;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_player_state(lsapi_ctx *ctx, bool *present, lsapi_player_state *out) {
    (void)ctx;
    GamePlayer p;
    memset(out, 0, sizeof *out);
    if (!game_player_read(&p) || !(p.have & GAME_PLAYER_PRESENT)) return LSAPI_OK;   /* (no Link: null) */
    *present = true;
    out->frame = modrt_frame_no;
    if (p.have & GAME_PLAYER_POS) out->position = (lsapi_vec3){p.pos[0], p.pos[1], p.pos[2]};
    if (p.have & GAME_PLAYER_VEL) out->velocity = (lsapi_vec3){p.vel[0], p.vel[1], p.vel[2]};
    if (p.have & GAME_PLAYER_LIFE) out->life = p.life;
    if (p.have & GAME_PLAYER_MAX_LIFE) out->max_life = p.max_life;
    if (p.have & GAME_PLAYER_RUPEES) out->rupees = p.rupees;
    if (p.have & GAME_PLAYER_WALLET) out->max_rupees = p.wallet;
    if (p.have & GAME_PLAYER_TOKENS) out->has_skulltulas = true, out->skulltulas = p.tokens;
    if (p.have & GAME_PLAYER_PIECES) out->has_heart_pieces = true, out->heart_pieces = p.pieces;
    /* (the boss containers' ids, which heartPieces needs: read once, on a thread of their own, at the first ask) */
    hos_oot_heart_containers_want();
    return LSAPI_OK;
}

/* ---- writes: the game's half (modrt_internal.h; the rules are writes.c's) ---- */

uint32_t modrt_game_flag_hash(const char *name, size_t len) { return game_flag_hash(name, len); }

int modrt_game_flag_find(uint32_t hash, const char **kind, int64_t *value) {
    const uint64_t mgr = game_flags_mgr();
    *kind = NULL, *value = 0;
    if (!mgr) return -1;
    int b;
    if (game_flag_bool(mgr, hash, &b)) return *kind = "bool", *value = b, 1;
    if (game_flag_number(mgr, GAME_FLAG_INT, hash, value)) return *kind = "int", 1;
    /* (the kinds no mod writes, named for the refusal's message) */
    static const struct { int kind; const char *name; } others[] = {
        {GAME_FLAG_ENUM, "enum"}, {GAME_FLAG_UINT, "uint"}, {GAME_FLAG_FLOAT, "float"}, {GAME_FLAG_TEXT, "text"}};
    for (size_t k = 0; k < sizeof others / sizeof *others; k++)
        if (game_flag_entry(mgr, others[k].kind, hash)) return *kind = others[k].name, 1;
    return 0;
}

int modrt_game_flag_write(uint32_t hash, const char *kind, int64_t value) {
    const uint64_t mgr = game_flags_mgr();
    if (!mgr) return 0;
    if (!strcmp(kind, "bool")) return game_flag_set_bool_queued(mgr, hash, value != 0);
    if (!strcmp(kind, "int") && value >= INT32_MIN && value <= INT32_MAX) return game_flag_set_int(mgr, hash, (int32_t)value);
    return 0;
}

/* Whether this game is in a co-op room: the one place the API learns it (host/modapi/spawn.c's spawn_route asks).
   Co-op is not in the game yet (#68): never. When it lands, its session's view answers here. */
int modrt_coop_room(void) { return 0; }
