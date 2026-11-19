/* (longshot) Co-op progress sync, the game side: reads the game's flag database between frames, hands what changed to the
   merge engine (coop_state.c), and gives the game what the room has through the game's own set routines, so the game takes
   it as if the player had done it. Nothing is read or written while the game is on its title screen, loading or changing
   scene; what arrives meanwhile waits. docs/coop.md says what is shared. */
#ifndef OOT_COOP_H
#define OOT_COOP_H
#include <stdint.h>
#include "a64.h"
#include "coop_state.h"
#include "coop_proto.h"   /* (COOP_POS_TEXT, the POS flags: hos_oot_coop_players_last) */
#include "coop_gameplay.h"
#include "coop_players.h"
#include "oot_coop_kit.h"

/* nvnQueuePresentTexture's end (host/nvn_native.c), between frames on the presenting game thread with its core held.
   With co-op off it reads one value and returns. */
void hos_oot_coop_present(Ctx *c);
/* host/nn_fs.c, at every open of a file of the game's data on any thread: notes the start of the title screen, after
   which sync waits for a save to be loaded, and the save file a load reads (slot_NN/progress.sav: which save it is). With
   co-op off it reads one value and returns. */
void hos_oot_coop_rom_open(const char *guest_path);
/* host/nn_fs.c, at every file of the game opened for writing, once it is open: a save file written (slot_NN/progress.sav)
   belongs to the save this game plays, so that a load of it (Game Over's Try Again reads the latest save) is the same save. */
void hos_oot_coop_save_written(const char *guest_path);

/* For the menu (any thread, never waiting on the game): the room's offer as the co-op thread last saw it (1 when there
   is one), the player's acceptance of the offer of that number (1 when taken or already accepted), the maker's remedies
   (1 when this game is the maker and the request was queued) and the pools' contributors (their count, at most max). */
int hos_oot_coop_offer(CoopOffer *out);
int hos_oot_coop_accept(uint32_t token);
int hos_oot_coop_presence_accept(uint32_t token);
int hos_oot_coop_is_maker(void);
int hos_oot_coop_reset_pools(void);
int hos_oot_coop_remove_key(const char *fingerprint);
int hos_oot_coop_contributors(CoopContributor *out, int max);
/* For the layer that shows the other players (host/oot_coop_players.c), from the game's threads, never waiting: 1 while
   co-op is on and the game is being played (a save loaded, Link in a map, the clock running, no load and no scene
   change, as the present last saw it); the members the player accepted, bit <member id> set (identified, not removed,
   their key accepted), as the co-op thread last saw them. */
int hos_oot_coop_playing(void);
/* Body-only liveness grace; never authorizes progress, travel or a new body while HELD. */
int hos_oot_coop_presence_play(void);
uint32_t hos_oot_coop_shown(void);
int hos_oot_coop_presence(void);   /* accepted signed COOP_PRESENCE_* mask; 0 when context is closed */
/* Live presentation consent and its signed rules/member mask. No durable or download permission. Every adapter
   checks its own explicitly present rule; native effects additionally use owner tickets below. NULL outputs allowed. */
int hos_oot_coop_presentation(CoopRules *rules, uint32_t *members);
int hos_oot_coop_presentation_wait(CoopRules *rules, uint32_t *members, uint32_t wait_ms);   /* 1 presented, 0 not, -1 the lock stayed busy for all of wait_ms */
int hos_oot_coop_gameplay_register(const CoopGameplayWriter *writer);
int hos_oot_coop_gameplay_ticket(unsigned slot, unsigned member, CoopGameplayTicket *ticket);   /* 1 given; 0 not given, which is also what a busy lock reads as */
/* The same ticket, told apart: 1 given, 0 not available (a real answer: the capability is not there), -1 the lock is busy this moment (nothing was asked, so nothing is
   known: defer and ask again; it is no revocation, as hos_oot_coop_gameplay_dispatch's -1 is none). *ticket is written for 1 and 0 and left alone for -1. */
int hos_oot_coop_gameplay_ticket_try(unsigned slot, unsigned member, CoopGameplayTicket *ticket);
int hos_oot_coop_gameplay_dispatch(const CoopGameplayTicket *ticket, const void *payload, size_t size, void *game);
/* Temporary-kit readback, never a duel permission. Current accepted context only. */
int hos_oot_coop_kit_ready(uint32_t offer, uint32_t epoch);
/* The same look, told: 1 verified, 0 not (`why` names the first condition that failed), -1 the lock stayed busy for all of wait_ms. */
int hos_oot_coop_kit_check(uint32_t offer, uint32_t epoch, uint32_t wait_ms, char *why, size_t cap);
/* Generation counters for the native duel adapter (host/oot_coop_pvp.c): save load, area scene, verified kit. */
int hos_oot_coop_duel_generations(uint64_t *save, uint64_t *area, uint64_t *kit);
int hos_oot_coop_kit_token(char *out, size_t cap);
int hos_oot_coop_kit_accept(const char *stamp, uint32_t token);
int oot_coop_kit_step(Ctx *c, OotCoopKitRun *run, const OotCoopKitWork *work);
/* A log line with every typed container's pending-set ring (capacity/pending), read from Link's update (HOS_COOP_PVP_TRACE). */
void oot_coop_kit_queue_trace(Ctx *c);
extern volatile int hos_oot_coop_kit_active;
void hos_oot_coop_kit_update(Ctx *c);
/* The room's magic meter, from Link's update when hos_oot_coop_meter_wanted is set (a size the room gave that this game lacks): the game's own pickup of the
   Magic Meter or Double Magic, given through the progress ticket, never on a temporary copy; docs/coop.md. */
extern volatile int hos_oot_coop_meter_wanted;
void hos_oot_coop_meter_update(Ctx *c);
/* The game's equipment asked for the ocarina the room gave, from Link's update (actor: Link) when hos_oot_coop_ocarina_wanted is set (the mend ended with the
   ocarina's name right): the game's own refresh of the accessory kinds 13 and 16, once, through the progress ticket, never on a temporary copy; docs/coop.md. */
extern volatile int hos_oot_coop_ocarina_wanted;
void hos_oot_coop_ocarina_update(Ctx *c, uint64_t actor);

/* A dungeon's map, compass or boss key the room gave shows on the HUD's minimap only after the game's own refresh of the HUD screen
   (host/oot_hud_refresh.c runs it, at the HUD screen's own update, on every platform). Asked by that update, on the game thread that runs it, never waiting:
   1 once, when the refresh is owed now (300 ms after the last such write, while Link is in play and no event plays; the call takes the debt); docs/coop.md. */
int hos_oot_coop_hud_due(Ctx *c);

/* The other players in the world (host/oot_coop_players.c; docs/coop.md). _start: once, from co-op's start, whether
   co-op is on or not (the Co-op tab may switch it on later): registers the sole body writer on the supported build.
   The accepted signed presence permission gates all map/pose disclosure and native effects; no allocation happens
   before an authorized body effect. _update: each update of Link (host/hos_main.c
   hos_oot_lift_player), on the guest thread that runs it; until co-op is on and a save is played it reads two values
   and returns. _tick: each present of hos_oot_coop_present on the presenting thread, with whether a save was loaded
   since the title screen and whether the game is being played (gate). Real title/load/map changes publish a
   not-in-world status; a missing pose or stopped clock sends nothing, so peers expire the last pose after the shared
   body grace. The low-rate status is every 2 s and at a change; never waiting. _last: for the Co-op tab, any thread:
   1 when member id was heard in its current session, with its last area (a map's name, "" on the title screen), its flags (COOP_POS_ADULT, _IN_WORLD,
   _LOADED, _SLOW: coop_proto.h) and the age of that message in ms; 0 when nothing was heard from it, it is no member
   of the room, or the layer is not running (another build of the game). area, flags and age_ms may be NULL. */
void hos_oot_coop_players_start(void);
void hos_oot_coop_players_update(Ctx *c, uint64_t actor);
void hos_oot_coop_players_tick(int loaded, int open);
int hos_oot_coop_players_last(int id, char area[COOP_POS_TEXT + 1], uint8_t *flags, uint64_t *age_ms);
/* The remote body as shown (interpolated, 100 ms behind) for the PvP receiver; 1 only for an accepted, current, same-map member.
   0: why (when not NULL) is set to the text of the condition that failed (a static string). */
int hos_oot_coop_players_shown(int id, CoopPos *out, uint64_t *age_ms, const char **why);
/* Copied newest pose, only for the still-current accepted presentation ticket. Freshness is returned, not assumed. */
int hos_oot_coop_players_snapshot(int id, CoopPos *out, uint64_t *age_ms);
int hos_oot_coop_players_mismatch(int member, uint64_t session);

/* Co-op's shared day and night (host/oot_coop_clock.c; docs/coop.md, "Shared day and night"). _start: once, from co-op's start,
   whether co-op is on or not: registers the CLOCK writer (durable) and the handler of kind 13 on the supported build.
   _update: each update of Link (host/hos_main.c hos_oot_lift_player, under the debug tools' lock); co-op off, or no save being
   played, returns before any guest read. The clock is set only through the gameplay owner's ticket for the leading member. */
void hos_oot_coop_clock_start(void);
void hos_oot_coop_clock_update(Ctx *c, uint64_t actor);
/* Co-op's down but not out, the game side (host/oot_coop_downed.c; docs/coop.md, "Down but not out"). _start: once, from co-op's start, whether co-op is on or not:
   registers the DOWNED writer (durable) and the handler of kind 23 on the supported build. _update: each update of Link (host/hos_main.c hos_oot_lift_player,
   under the debug tools' lock); co-op off, or no save being played, returns before any guest read. _pad: from host/nn_hid.c's npad_states, after the chat-focus
   filter: the player's A is kept and the pad filtered by the layer's last frame; layer off: one load. */
void hos_oot_coop_downed_start(void);
void hos_oot_coop_downed_update(Ctx *c, uint64_t actor);
void hos_oot_coop_downed_pad(uint64_t *buttons, int32_t stick[4]);
/* The spectator camera (host/hos_main.c hos_oot_free_view, on a worker thread of the game): 1 with the eye and the target of the gameplay view while this player watches a friend whose place is
   fresh in this map (down but not out, rules 56 and 61), else 0 and the game's own camera. */
int hos_oot_coop_downed_camera(double eye[3], double target[3]);
/* The state of a member for the Co-op tab's rows (or this game's own for its own number): 1 with *state (1 down, 2 out, 3 watching) and, while down, *left_s the seconds of
   bleed-out left; 0 when the layer is off, the member is up, nothing was heard or the layer's lock is busy. From any thread, never waiting. */
int hos_oot_coop_downed_member(int id, uint8_t *state, uint32_t *left_s);
/* The shared world, the game side (host/oot_coop_world.c; docs/coop.md "The shared world"). _start: once, from co-op's start, whether co-op is on or not:
   registers the world writer (durable) and the message kinds on the supported build. _update: each update of Link, on the guest thread; until co-op is on,
   the room's coop_world rule says breakables are shared, this game has not opted out and a save is played it reads two values and returns. _tick: each
   present that read the game's flags, on the presenting thread, with the gate's answer (open: the game is being played) and why it is closed (the owner engine's own words:
   COOP_OWNER_ST_LOADING a save is loading, COOP_OWNER_ST_DEAD Link's life reads 0 in a loaded save; 0 for a menu, a pause, a cutscene or a scene change, and for an open gate):
   a closed gate (a menu, a pause, a cutscene, a loading screen, an area change) only makes the world wait and keep what it knew, until the gate has been closed for a
   minute at a stretch, and then it stops and forgets; an open tick cancels that count. _end: a hard stop, each present with no save loaded or on a temporary copy: the
   world stops and forgets at once. */
void hos_oot_coop_world_start(void);
void hos_oot_coop_world_update(Ctx *c, uint64_t actor);
void hos_oot_coop_world_tick(int open, unsigned why);
void hos_oot_coop_world_end(void);
/* The damage the local Link takes at the shared world's difficulty (rule 52 coop_damage; host/oot_damage.c calls it from the Life step of his own component, on a guest worker): a hit of `hit`
   life points scaled by the percentage the world published (+20% for each member of the fight beyond the first, at most 200%, a boss fight's 240%), with a carry so that over a fight the points
   taken are exactly floor(points x pct / 100). The hit itself when the rule is off, the world does not run or this game is alone. Lock-free. */
uint32_t hos_oot_coop_world_damage(uint32_t hit);

/* host/nn_fs.c: the save folder copied, under the lock the save mount's writes take, to <user>/<folder>/<prefix><UTC
   time>/ (the newest keep copies without a prefix are kept; prefixed ones stay until the player deletes them). 1 and
   the copy's path in out ("" when nothing was saved yet), 0 when it failed, -1 when a save file is being written: try
   again later. */
int hos_save_copy(const char *folder, const char *prefix, int keep, char *out, size_t cap);
#endif
