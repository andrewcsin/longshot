// Co-op progress sync: the merge engine, without the game. Each player's game reports its flags here (the game side
// reads them from the game's flag database); the engine keeps the merged state of the room, gossips it between the
// players (the session carries the messages) and hands back what the local game lacks. It knows flags only as
// (category, 32-bit hash, value), so tests/coop_sync_test.c drives it with a fake flag store.
//
// The state is a set of registers, each merged by keeping the highest value: a flag's register holds 1 for a flag that
// changed from its default (it stays changed), or the count of an item (the highest wins). Merging is commutative,
// associative and idempotent, so lost, repeated and reordered messages do no harm, and nothing a player has shrinks.
// Spendable counters (rupees, ammunition, small keys) in a shared pool are records, one per contributor (a member's
// identity) and pool: the base it brought when it joined the pool, and the units it gained and spent, signed with the
// member's key, so every member passes them on and nobody but their owner can change them. The pool's value is the
// highest base (at least 0) + all gains - all spends, where no contributor's spends count beyond its own gains plus the
// counter's limit: a contributor can take at most what the pool can hold. Only identities the maker admitted
// contribute, and a game counts only the records of the keys its own player accepted (and its own). A game remembers
// what it joined a pool with and the records it saw then, and makes its claim again when the records it counts change
// (a removal, or its player accepting more keys), so a removed player takes no keys another player brought.
//
// Gossip. Registers are split into COOP_SYNC_SECTIONS sections by hash; a DIGEST carries a sum per section (and the
// room's rules), every 2 s and at once to a member who joins; a section whose sum differs from a peer's is sent to it in
// SYNC messages, so two players converge within a few digests and a late joiner catches up with everything. A local
// change goes out at once and again 80 and 250 ms later. Sending is paced (32 KB/s) under the relay's per-member limit.
// Every SECTION (a push or an answer) carries its sender's signature over the room, its member id and session, a
// counter and its bytes, checked before anything of it counts: the room's message key, which every holder of the
// secret has (a relay run by one, a sender on a player's network), makes no values in a member's name.
//
// Identities. Each game has a signing key for each room and start of the game (from coop_sync_seed's random value and the
// room's secret; the room's maker keeps one per room across starts, coop_sync_room_seed), and signs its identity in that
// room: the key, the name, the session the relay lists for it and its session in the room before that one. A game takes
// values only from a member whose identity it checked, an identity is bound to one session, and a session a member's
// later identity names as the one before is never taken again, so an identity cannot be copied or reused by another
// member; nothing else (a roster, a lost room) ends a session, since anyone on the path can send those. A signature
// that fails its check counts against the member that sent it, as a refused value does (a section's against the
// member's budget of checks only: someone else made it), and each member gets a bounded number of checks a second.
//
// Rules belong to the room: every game merges the same way. The maker's game signs a charter: the rules (the maker's
// settings, coop_sync_settings), the identities admitted to the pools, the identities removed and the pools' epoch,
// with an epoch it raises at each change; it rides in every DIGEST, so every member passes it on. A game takes a
// charter only signed by the key it pinned when its player accepted the room (coop_sync_accept); before that, its own
// for a room it made in this session; else the key of the member the relay names as the maker, but only while no
// identified member carries a charter of another key; else, while no maker is there, the one key every member's
// charter carries. A member the relay marks later (a restart, a hostile relay) changes nothing for a player who
// accepted. A category switched to shared starts merging (its digest sums differ, the sections are exchanged); one
// switched to per player stops; what was merged stays. A removed identity's messages are ignored and its records
// dropped everywhere, and each game keeps every removal it saw in the room; a pool reset starts a new pools' epoch in
// which the games join the pools again with what each held for the identities the reset admits.
//
// Acceptance. Flags are taken (stored, passed on, applied) only from a member whose key this player accepted in this
// room: what a member brings that the player did not accept never enters this game's state. Acceptance is transitive:
// a member the player accepted passes on what it took from members it accepted. Pool records are stored and passed on
// as the maker admits them, so the games converge, but a pool counts only the records of keys this player accepted
// (and its own), and joins the pools only once the player accepted the room: those are not transitive. Nothing is
// handed to the game (coop_sync_take) until its player accepted the room as it is now (the identities in it, the
// rules, the maker's key and the save being played: coop_sync_offer) and a copy of the save was made
// (coop_sync_copied), and another save joins the pools only once it is accepted too; a member that is
// present and has not identified itself after a few seconds keeps the room unaccepted. The offer's number is keyed
// with this start's random value, so nobody can compute it in advance; it changes with any of those, and so does the
// acceptance. Seeing and talking with a member (coop_sync_presence) asks for less: the room's terms (the rules and
// permissions, the key that signs them, the save) accepted, and that member accepted by itself, so a member that appears,
// stays silent about who it is, identifies itself, is accepted, or leaves changes nobody else's.
//
// Threads: none of its own and no lock. The game side holds one lock around every call.
#pragma once
#include <stddef.h>
#include <stdint.h>

// Categories of shared state (the game side classifies the game's flags) and their modes.
enum {
    COOP_CAT_PROGRESS,   // story, world and dungeon flags: shared | own
    COOP_CAT_ITEMS,      // equipment, key items, upgrades and capacities: shared | own
    COOP_CAT_SONGS,      // shared | own
    COOP_CAT_QUEST,      // medallions, stones and the other quest items: shared | own
    COOP_CAT_KEYS,       // small keys, per dungeon: pool | own
    COOP_CAT_RUPEES,     // own | pool
    COOP_CAT_AMMO,       // own | pool
    COOP_CAT_N
};
enum { COOP_MODE_OWN = 0, COOP_MODE_SHARED = 1, COOP_MODE_POOL = 2 };

// Numbered feature rules are separate from flag categories. Keep IDs stable: an older implementation of this
// wire format preserves rules it does not know, including their signed bytes. Values fit a signed 16-bit integer.
enum { COOP_FEATURE_MAX = 64, COOP_FEATURE_BYTES = 1 + 3 * COOP_FEATURE_MAX };
typedef struct {
    int id;
    const char *key;     // longshot_options.ini
    int lo, hi, def;
    // Optional presentation metadata, owned by this static entry for the process lifetime. An absent/empty name keeps
    // the rule off the menu; old five-field entries remain valid. The menu renders at most 63/255 bytes of name/help.
    const char *name;
    const char *help;
} CoopFeatureRule;
enum { COOP_RULE_ROOM_MODE = 80, COOP_ROOM_OFF = -1, COOP_ROOM_COOP = 0, COOP_ROOM_PVP_SETUP = 1 };
enum {
    COOP_RULE_NAMES = 72, COOP_RULE_PRESENCE = 99,
    COOP_PRESENCE_CHILD_BODY = 1, COOP_PRESENCE_ADULT_BODY = 2, COOP_PRESENCE_HEALTH = 4,
    COOP_PRESENCE_ARROWS = 8, COOP_PRESENCE_EQUIPMENT = 16, COOP_PRESENCE_PLACE = 64,
    COOP_PRESENCE_BODIES = COOP_PRESENCE_CHILD_BODY | COOP_PRESENCE_ADULT_BODY,
    COOP_PRESENCE_SUPPORTED = COOP_PRESENCE_BODIES | COOP_PRESENCE_EQUIPMENT | COOP_PRESENCE_HEALTH |
                              COOP_PRESENCE_ARROWS | COOP_PRESENCE_PLACE
};
enum { COOP_RULE_WARP = 64 };
// Story scenes (host/coop_scenes.h): 0 each player (the default; absent is the same), 1 shared. The game sets a saved flag for every event it
// plays; with 0 the ones that only say "this scene was played" stay each player's own, so every player watches each scene in their own game,
// and what a scene gives (items, opened doors and chests, defeated bosses: other flags) is shared as before. With 1 they are shared too.
// The same value rules the game's other "seen it" markers that nothing else reads: the hints Navi gives, the action guide's tutorial hints and
// the first talk to each person (docs/coop.md, Story scenes).
enum { COOP_RULE_SCENES = 66, COOP_SCENES_EACH = 0, COOP_SCENES_SHARED = 1 };
enum { COOP_RULE_SOCIAL = 101, COOP_SOCIAL_CHAT = 1 };
enum { COOP_RULE_CLOCK = 57 };   // 0 off, 1 players in the same map follow the furthest-ahead clock (host/coop_clock.h)
enum { COOP_RULE_WORLD = 48 };   // coop_world: bits of what is shared in the world (host/coop_world.h); 0 and absent are off
enum { COOP_RULE_DIFFICULTY = 51 };   // coop_difficulty: 1 scales an enemy's life by the players in its area (host/coop_world.h); 0, absent and any other value are off
enum { COOP_RULE_DAMAGE = 52 };   // coop_damage: 1 scales the damage the local Link takes by the members of the fight, +20% for each beyond the first (host/coop_world.h); 0, absent and any other value are off
// Down but not out (host/coop_downed.h, host/coop_downed_room.h): 56 the mode (0 and absent off, only 1 on), 58 the bleed-out seconds (10 to 240), 59 the revive hold in tenths of a second
// (5 to 100), 61 spectating (0 and absent: a bled-out player is out; 1: he watches a teammate and comes back; counts only while 56 is on), 62 the quarter hearts a revive gives (1 to 80).
enum { COOP_RULE_DOWNED = 56, COOP_RULE_DOWNED_BLEED = 58, COOP_RULE_DOWNED_HOLD = 59, COOP_RULE_DOWNED_SPECTATE = 61, COOP_RULE_DOWNED_HEARTS = 62 };
typedef struct {
    uint8_t count;
    uint8_t bytes[3 * COOP_FEATURE_MAX];   // ascending unique u8 ID, little-endian i16 value; ID 0 is reserved
} CoopFeatures;

typedef struct {
    uint32_t epoch;      // 0: no rules
    uint8_t maker;       // the member whose rules they are (this game's view: who sent them)
    uint8_t mode[COOP_CAT_N];
    CoopFeatures features;
} CoopRules;

// The one registry (coop_state.c), by ID or zero-based row; NULL for an unknown ID or past its end.
const CoopFeatureRule *coop_feature_definition(int id);
const CoopFeatureRule *coop_feature_at(int index);
// The explicit value, otherwise the registered default; 0 for an absent unknown rule.
int coop_feature_rule(const CoopRules *r, int id);
// Sets one value, preserving unknown rules. 0 for an invalid ID/value, malformed list, or a full list; unchanged.
int coop_feature_set(CoopRules *r, int id, int value);

const char *coop_cat_name(int cat);    // "progress", ... (the settings key without "coop_")
const char *coop_mode_name(int mode);  // "own", "shared", "pool"
int coop_cat_is_pool(int cat);         // keys, rupees, ammo: own | pool; the others own | shared
// The defaults: everything shared, keys in a pool, rupees and ammunition per player.
void coop_rules_default(CoopRules *r);
// Makes r a set the engine can run: a mode a category does not have becomes its default; with progress per player, keys
// are per player too (a pool would pay twice for a key each world still holds); with progress shared, items, songs and
// quest items are shared (per player, the one who took one from the shared world would leave the others without it).
// The categories it changed, as a bit mask.
unsigned coop_rules_normalize(CoopRules *r);
// "progress shared, items shared, ..." into out.
void coop_rules_text(const CoopRules *r, char *out, size_t cap);

// Register kinds on the wire (2 to 4 were protocol 2's unsigned pool registers).
enum { COOP_R_FLAG = 1, COOP_R_POOL = 5 };
enum { COOP_SYNC_SECTIONS = 64, COOP_K_DIGEST_VER = 5 };   // 5: signed, numbered feature rules; 4: signed sections

typedef struct CoopSync CoopSync;
// self_id: random for this start of the game (contributor ids derive from it). schema: games merge only with the same
// (this layer's version, the game's, and the classified table); 0 until the table is known.
CoopSync *coop_sync_new(uint64_t self_id, uint32_t schema);
void coop_sync_free(CoopSync *s);
// Trace lines (sent, received, by hash and value) go to fn when set.
void coop_sync_trace(CoopSync *s, void (*fn)(void *user, const char *line), void *user);
/* A newly raised verified shared flag, observed locally; the sender may be forwarding progress.
   Called under the engine owner's lock, never for unaccepted sessions or unchanged/replayed values. */
typedef void (*CoopSharedFn)(int member, uint64_t session, int category, uint32_t hash, uint32_t value, void *user);
void coop_sync_observe_shared(CoopSync *s, CoopSharedFn fn, void *user);
// What the local game takes from the room: the highest value of flag or counter (cat, hash), 0 when this game does not
// share that hash in that category (a flag: 1 for a Bool; a pool counter: what the game can show). Every value a
// member sends is checked against it before it is stored or passed on; one that fails is dropped and counted, and a
// member that sends many is ignored while it stays in the room. Called with the engine's lock held; no limits, nothing
// is taken.
typedef uint32_t (*CoopSyncLimitFn)(int cat, uint32_t hash, void *user);
void coop_sync_limits(CoopSync *s, CoopSyncLimitFn fn, void *user);
// A random key of this process for the register index (SipHash-2-4), so a peer cannot choose where its registers go.
void coop_sync_index_key(CoopSync *s, const uint8_t key[16]);
uint64_t coop_siphash24(uint64_t k0, uint64_t k1, const uint8_t *m, size_t n);
// The schema, once the local game's table is known: a new one forgets everything merged.
void coop_sync_schema(CoopSync *s, uint32_t schema);
// Members (a bit per id) whose messages are ignored for sending values this game refuses.
unsigned coop_sync_ignored(const CoopSync *s);

// ---- the room (the coop thread)
// The room and who is in it: code "" when in none. A new code (or none) forgets the peers and everything merged:
// nothing of one room reaches the next. The acceptance, the pinned maker, the charter, the removals, the sessions that
// ended and this game's own pool records stay while the code comes back the same (the session reached the room again);
// another room starts them anew.
// self: this player's member id; ids and sessions: every member's (self included: this game's own session, the one it
// joined with, which its identity and sections are signed for; sessions NULL: each id's own number); maker: the member
// the relay names as the room's maker, 0 when none is in the room.
void coop_sync_room(CoopSync *s, const char *code, int self, const int *ids, const uint64_t *sessions, int n, int maker,
                    uint64_t now_ms);
// The room's own seed for this player's key in the room of that code (the maker's, kept in its profile so that its key
// outlives a restart of the game); without it the key comes from coop_sync_seed's value of this start.
void coop_sync_room_seed(CoopSync *s, const char *code, const uint8_t seed[32]);
// This player's own rule settings, and whether it made the room in this session (its settings are the room's).
void coop_sync_settings(CoopSync *s, const CoopRules *mine, int made_room);
// A peer message (kind COOP_K_DIGEST or COOP_K_SECTION, the bytes after the kind) from member from.
void coop_sync_receive(CoopSync *s, int from, uint8_t kind, const uint8_t *bytes, size_t n, uint64_t now_ms);
// Timers: digests, repeated pushes, answers to digests. send(member or 0 for all, kind, bytes, n, user) queues one
// message (1 when queued); call it every few ms.
typedef int (*CoopSyncSendFn)(int member, uint8_t kind, const uint8_t *bytes, size_t n, void *user);
void coop_sync_tick(CoopSync *s, uint64_t now_ms, CoopSyncSendFn send, void *user);
// The rules in force (epoch 0: none yet; maker: the member holding the key that signed them, 0 none) and a counter
// that changes when they do.
unsigned coop_sync_rules(const CoopSync *s, CoopRules *out);

// ---- identity, the offer and acceptance
// A random value of this start of the game: the identity keys (one per room) and the offer's number derive from it.
void coop_sync_seed(CoopSync *s, const uint8_t seed[32]);
void coop_sync_name(CoopSync *s, const char *name);   // this player's name, signed into its identity
// What joining the room means, for the player to accept: the other members (by the names their identities carry), the
// rules and the key that signed them. heard: its identity was checked (a member not identified a few seconds after
// it appeared shows with heard 0, counts in unidentified and keeps the room unaccepted); removed: the maker removed
// it. A key the player accepted counts as accepted only under the name it signed then: under another name it is a new
// offer (accepted_as says the name it was accepted as). No offer (token 0) outside a room, before the rules are known
// (the members and disagree are filled in), and while a member that just appeared is not identified yet. accepted: this
// player accepted that member, one by one, under the terms it accepted (the rules, the key that signs them, the save): what the
// tab shows beside each name; pending counts the identified members that are not. The offer as a whole is accepted when the
// terms and every member are, but a member's acceptance does not wait for the others': see coop_sync_presence. terms is the room's terms alone, the number
// coop_sync_presence calls its terms (0: this player did not accept the terms as they stand, the room is refused, or its mode or the copy of the save rules
// it out): set whoever else is in the room, also while an offer waits for a member that just appeared (token 0) and while one is not identified or not
// accepted. What stands on the terms and on one friend, not on the whole offer (Go to friend, the sword-practice kit, the maker's Room rules page), reads it.
typedef struct {
    int id, heard, maker, removed, accepted;
    char name[COOP_NAME_MAX + 1];   // the name it signed; "" until heard (the game side shows the relay's)
    char key[20];                   // its key's fingerprint, xxxx-xxxx-xxxx-xxxx; "" until heard
    char accepted_as[COOP_NAME_MAX + 1];   // its key was accepted under this other name ("" when not, or under this one)
} CoopOfferMember;
typedef struct {
    uint32_t token;     // the offer's number, random for each start of the game; 0: none
    uint32_t terms;     // the terms' number (see above); 0: none accepted now
    int accepted;       // the player accepted this offer (values are applied once the copy is made: copy)
    int presence_accepted; // temporary-copy see/talk consent only; never ordinary acceptance or a completed backup
    int n;              // the other members
    CoopOfferMember member[COOP_MAX_MEMBERS];
    CoopRules rules;
    char maker_key[20]; // the fingerprint of the key that signed the rules
    int maker_moved;    // the relay names another member as the maker than the one whose key signs the rules
    int new_save;       // another save was loaded since the last acceptance: it gets the room's progress, which holds
                        // what every save played in the room brought (the last one's too)
    int copy;           // the copy of the save for this acceptance: 0 not yet, 1 made, -1 failed (accept again to retry)
    int unidentified;   // members in the room that never identified themselves: the room cannot be accepted meanwhile
    int pending;        // identified members this player has not accepted (all of them, while the terms are not accepted)
    int disagree;       // members carry rules signed by different keys (or by another than the one in force)
    char refusal[96];   // why this room cannot be accepted; host-authored, not remote text
    uint32_t membership_revision;   // local revision of signed admit/removed sets; independent of rules/pool epochs
    uint32_t pool_epoch;            // signed pool reset epoch, separate from membership changes
} CoopOffer;
// A signed, explicitly present rule; unlike coop_feature_rule, absence never substitutes a local default.
int coop_feature_present(const CoopRules *rules, int id, int *value);
// The room's presence permissions as the game applies them: the signed mask of rule 99 (0 when absent) and, while the maker signed down but not out (56)
// or its respawn (61) with 1, the place bit as well: a revive and a respawn name the places of the others. The place is the area's name only; exact
// positions still need bodies or arrows in the mask.
static inline int coop_presence_permissions(const CoopRules *rules) {
    int mask = 0, on = 0;
    coop_feature_present(rules, COOP_RULE_PRESENCE, &mask);
    if ((coop_feature_present(rules, COOP_RULE_DOWNED, &on) && on == 1) || (coop_feature_present(rules, COOP_RULE_DOWNED_SPECTATE, &on) && on == 1)) mask |= COOP_PRESENCE_PLACE;
    return mask;
}
int coop_sync_offer(CoopSync *s, CoopOffer *out, uint64_t now_ms);   // 1 when there is an offer
// Accepts the offer of that number: its identities, rules and maker's key (pinned from now on in this room). 1 when
// token is the current offer's and no member in the room is unidentified. A copy of the save is wanted when none was
// made for the save being played.
int coop_sync_accept(CoopSync *s, uint32_t token);
// A current remote session whose signed identity/name this player accepted, not disputed, ignored or removed.
// False outside the room, before acceptance, for another session, or after a different save needs acceptance.
// This is identity consent, not a feature-rule/authority check and not permission to write a save.
int coop_sync_member_accepted(const CoopSync *s, int member, uint64_t session);
// Mount-domain boundary, set locally before the engine is used. Both transitions discard every consent and merged
// value. Temporary engines exchange identities/charters only; ordinary acceptance and durable APIs stay closed.
void coop_sync_temporary(CoopSync *s, int active);
// Separate local see/talk acceptance, only in that temporary domain. It binds the terms (the rules, the key and the save: a number over them,
// which no member's arrival or leave changes), this player's own session, and each member it saw, by the session it saw it in.
int coop_sync_presence_accept(CoopSync *s, uint32_t token);
void coop_sync_presence_revoke(CoopSync *s);
// What this player may show and talk about now, in the normal domain and on a copy alike (the host's presentation, host/oot_coop.c). terms: a
// number over the room's terms (0: none, nothing is shown), keyed with this start's random value like the offer's; it does not change when a member
// joins, identifies itself, is accepted, leaves or is admitted to the pools (the charter's epoch moves then), and it does when the rules, a
// permission, the key that signs them or the save change, when this player's own session ends, and on a copy when its acceptance is withdrawn.
// members: the members this player accepted, one by one (a bit per id), identified, not disputed, ignored or removed; session: the session each
// was accepted in (the caller binds them to its own roster). disagree: one of those members carries rules signed by another key than the one in
// force. A newcomer nobody accepted, or that has not said who it is, is in no mask and changes none of this. 1 when terms is not 0; the normal
// domain also needs the copy of the save, and a Co-op room (not PvP setup).
typedef struct {
    uint32_t terms, members;
    uint64_t session[COOP_MAX_MEMBERS + 1];
    CoopRules rules;
    int disagree;
} CoopPresence;
int coop_sync_presence(CoopSync *s, CoopPresence *out, uint64_t now_ms);
// A separate local choice for downloading a checkpoint. Never grants progress,
// pool membership, save application or another event kind. Any offer, charter or
// session change invalidates it; callers must ask again.
int coop_sync_download_accept(CoopSync *s, uint32_t token);
uint32_t coop_sync_download_members(CoopSync *s);
struct CoopSaveBinding;
int coop_sync_save_binding(CoopSync *s, int member, struct CoopSaveBinding *out);
int coop_sync_copy_wanted(const CoopSync *s);
void coop_sync_copied(CoopSync *s, int ok);
// Values are handed out: the current offer is accepted and its copy made (coop_sync_take checks it itself).
int coop_sync_open(CoopSync *s);
// The maker's game (it holds the key the charter is signed with): removes a member in the room (by member id) or any
// key the room knew (admitted to the pools, accepted by this player, or a member's; by key id, also once it left): its
// identity is dropped by every game, its messages ignored, its pool records gone. Or resets the pools: a new pools'
// epoch that admits this player and the members it accepted that are in the room, and in which every game joins the
// pools again with what they held for those. 1 when done.
int coop_sync_remove(CoopSync *s, int member);
int coop_sync_remove_key(CoopSync *s, uint64_t kid);
int coop_sync_reset_pools(CoopSync *s);
int coop_sync_is_maker(const CoopSync *s);
// A key's fingerprint as the offer shows it (xxxx-xxxx-xxxx-xxxx, or the 16 hex digits) into its id; 1 when it is one.
int coop_sync_key_parse(const char *text, uint64_t *kid);
// The identities the pools admit, with what each took beyond what it brought (per pool, what its spends took up to its
// gains plus the counter's limit and what entered the pool, beyond its gains; summed over the pools of keys, rupees and
// ammunition): whom a maker would remove after a drain. Their count (at most max).
typedef struct {
    char key[20];                   // its fingerprint
    int member;                     // its member id in the room, 0 when it is not in it
    int self;                       // this player's
    int removed;                    // the maker removed it
    char name[COOP_NAME_MAX + 1];   // the name its identity signed, while it is in the room
    int64_t spent[3];               // keys, rupees, ammunition taken beyond what it brought, in pools it took from (>= 0)
} CoopContributor;
int coop_sync_contributors(const CoopSync *s, CoopContributor *out, int max);
// 1 once every peer's digest matched this player's after it joined (or it is alone): the room's pools are known.
int coop_sync_caught_up(const CoopSync *s);

// ---- the local game (the game thread)
// A save is being played (the game calls it at every bind). After the first one: another save was loaded, so
// everything merged is forgotten, the pools bind again (this game's own pool records stay: they are the room's), and
// the acceptance is asked again with a new copy, since the room's progress holds what the last save brought.
void coop_sync_rebind(CoopSync *s);
// The same save was loaded again (Game Over's Try Again: the host decides it from the file the game read, host/oot_coop.c): what was merged is forgotten
// as for any bind and learned again from the room and the game (the flags the load put back are handed out again, only raised), but this is not another
// save: the acceptance, its terms, the copy of the save and the offer's number stand, and no copy is made again. coop_sync_rebind is another save.
void coop_sync_reload(CoopSync *s);
// A flag's local value: 1 for a flag that differs from its default, a count for an item. Values only grow the merged state.
void coop_sync_local(CoopSync *s, int cat, uint32_t hash, uint32_t value, uint64_t now_ms);
// A pool counter's local value and its cap (-1: none). Before the room is known and accepted it is only remembered;
// then it joins the pool (the pool rises to it if lower: nothing is taken away) and each later change counts as a gain
// or a spend.
void coop_sync_pool_local(CoopSync *s, int cat, uint32_t hash, int32_t value, int32_t cap, uint64_t now_ms);
// The chest flag chest (its hash) was set in this game by its own player's opening of the chest, not by the room: the gains of every pool that
// this game made since_ms (when the event that opened the chest began) up to now_ms are that chest's gift. This game's record of each such pool
// names the chest, and of the records of a pool that name one chest only the one of the lowest key keeps its gain: every other game takes
// its own back, as a spend of the same units, once it holds the lower key's record (the header of coop_state.c). Two players who press A at one
// chest before either chest flag exists give themselves its item twice and the pool counts it once. The pools it tied (0: no gain in the
// window, a pool that is not bound, or co-op on a copy).
int coop_sync_chest(CoopSync *s, uint32_t chest, uint64_t since_ms, uint64_t now_ms);

typedef struct {
    uint8_t pool;      // 0: a flag (value: the merged value), 1: a pool counter (value: what to show, within its cap)
    uint8_t cat;
    uint32_t hash;
    int32_t value;
} CoopApply;
// Up to max values the local game should take. A flag is handed out once per merged value, so the game may lower it
// afterwards (spend, lose) without getting it back; a pool counter until the game shows it (coop_sync_pool_wrote).
int coop_sync_take(CoopSync *s, CoopApply *out, int max);
// How many values coop_sync_take would hand out now (all of the queue, not capped by a batch), without taking any: for a
// game that waits to take them (an event is playing) and says so. 0 while the room is not open to this game, as for take.
int coop_sync_pending(CoopSync *s);
// The game was given the value of a pool counter (coop_sync_take): it is the expected local value from now on.
void coop_sync_pool_wrote(CoopSync *s, uint32_t hash, int32_t value);
// Put a taken apply back (the game could not take it this frame).
void coop_sync_untake(CoopSync *s, const CoopApply *a);

// ---- inspection (tests, logs)
typedef struct {
    unsigned regs, synced;          // registers, and those under the room's rules
    unsigned sent_msgs, recv_msgs, sent_bytes;
    unsigned merged;                // registers a message raised
    unsigned pools_bound;
    unsigned rejected;              // values refused (not shared here, out of range, the state full, failed record signatures)
    unsigned unaccepted;            // flags dropped because their sender's key is not one this player accepted
    unsigned sig_checks;            // signatures checked
    unsigned sig_skipped;           // messages dropped because their sender's budget of checks was spent
    unsigned forged;                // sections, and identities or charters in digests, whose signature did not check out (made
                                    // in a member's name by someone else); never held against that member
    unsigned replayed;              // sections whose counter was taken before (sealed again by someone with the secret)
    unsigned rate_dropped;          // messages over a member's rate
    unsigned probe_max;             // the longest run of index slots an insert walked
    unsigned own_key;               // identities of another member signed with this game's own key (a copy of its key file)
    int own_key_member;             // the member that sent the last of them
    unsigned key_changes;           // another key's identity for an identified member's session checked out: a dispute
    int key_change_member;          // began, or the other key took the place; the member of the last of them
    unsigned key_moves;             // a key this player accepted identified as another member number or under another
    int key_move_member, key_move_from;   // name than before: the member it is now, the number it had (0 none)
    unsigned schema_other;          // digests dropped because the sender's progress table is another one (its schema differs from this game's,
    int schema_other_member;        // both known): the member of the last of them and its schema (another build of the game, or another
    uint32_t schema_other_value;    // list of story scenes), never counted before this game knows its own
} CoopSyncStats;
void coop_sync_stats(const CoopSync *s, CoopSyncStats *out);
// The merged value of a flag (0 when absent), and a pool's value (as this game counts it) and whether it is bound.
uint32_t coop_sync_flag(const CoopSync *s, int cat, uint32_t hash);
int coop_sync_pool(const CoopSync *s, uint32_t hash, int64_t *value);
// The record this game signed for a pool in the pools' epoch in force (tests): 1 when it has one.
int coop_sync_own_record(const CoopSync *s, uint32_t hash, int32_t *base, uint32_t *gain, uint32_t *spend);
// The record of key kid this game holds for a pool in the pools' epoch in force, and that epoch (tests).
int coop_sync_record(const CoopSync *s, uint32_t hash, uint64_t kid, int32_t *base, uint32_t *gain, uint32_t *spend);
uint32_t coop_sync_pool_epoch(const CoopSync *s);
// 1 when this player accepted key kid in the room (its own key counts as accepted).
int coop_sync_accepted_key(const CoopSync *s, uint64_t kid);
// A SECTION message of n bytes in msg (cap at most) as this game sends one: its next counter and its signature for its
// member id and session appended (tests that hand an engine what a member sends). The new length, 0 when it does not fit.
size_t coop_sync_sign_section(CoopSync *s, uint8_t *msg, size_t n, size_t cap);
// The digest sums, for tests: two engines with equal sums hold the same synced state.
void coop_sync_sums(const CoopSync *s, uint32_t out[COOP_SYNC_SECTIONS]);
