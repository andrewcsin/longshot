// Co-op session layer (coop.h): the state machine of one player's connection to a relay, and the thread that runs it.
//
// States: OFF (co-op is off: HOS_COOP or the options file's coop= did not switch it on), LEFT (on, in no room),
// CONNECTING (reaching the relay to create or join a room), JOINED, RECONNECTING (the relay went silent; joining the
// same room again as the same member).
//
// A room is its secret (coop_proto.h): the relay knows it by the locator derived from it, and the players seal their
// messages with the message key derived from it, so the relay forwards what it cannot read, change or make.
//
// Reaching the relay is a cookie exchange (scripts/coop_relay.py): a CONNECT is answered by a CHALLENGE with a cookie, a
// CONNECT that carries the cookie is answered by JOINED or an ERROR. Every answer carries the nonce of the attempt and
// the locator's tag, so a datagram someone else sends from the relay's address does not end or redirect the attempt.
// A burst of four CONNECTs 250 ms apart carries the exchange over a lossy path; a burst without an answer is followed by
// a wait of 1, 2, 4, 8, then 15 s. A room the relay lost (it was restarted, and answers the rejoin "no such room") is made again by
// the player whose own CREATE made it, with the same secret, and asked for again by the others, whether it came from the Co-op tab
// or from HOS_COOP_AUTO (retry): the others ask after 1, 2 and 4 times the first wait, then every 10 s. A session without retry
// gives up after recover_ms ("the room is closed"); one with it goes on, as it does for a room that is not there yet at the
// start (asked for at most every 10 s) and when the relay refuses it for its network's joins (a minute), instead of ending. In a room a PING every
// 2 s keeps the NAT mapping open and measures the round trip, and 8 s without any datagram from the relay is
// RECONNECTING. JOINED hands out a rejoin token, which a later CONNECT of the same member carries: the relay gives a
// member's id back only to it.
//
// Every join is a new session: a random number the CONNECT tells the relay, which lists it in the roster. A player's
// messages carry its session and a counter from 1 in the sealed envelope; the others take a message only of the session
// the roster names for its sender and once within a window of 64 counters, so a message recorded before a rejoin, or
// sent again within the window, is refused. Four older ones in a row start the window again (window_below), after which
// a recorded message of that session can come again: a layer that must take a message once checks a counter of its own.
//
// One thread owns the socket, the DNS lookup and the state. Other threads reach it through a mailbox (commands, settings), an
// outbox (messages to send) and a copy of the state they may read; all three sit behind one lock that the thread holds only
// to copy. The thread is a plain host thread, as host/discord_rpc.c's: it never touches guest memory. The process's
// session has it only while co-op is switched on: switching co-op off, or the game closing, ends it (asked, then waited
// for at most STOP_WAIT_MS), and switching co-op on starts it again.
//
// With coop_direct=probe it also looks for a direct UDP path to each member this player accepted (coop_path.h): hellos and
// candidates travel as sealed PATH messages through the relay like any other message, an ICE agent per pair tries the addresses
// and a PROBE with its ECHO proves a pair. In probe mode that is all; every message of the game still goes through the relay.
// With coop_direct=on a message to a member goes over a pair that is proven (the same datagram the relay would get, so the
// receiver needs nothing new), on both the pair and the relay while the pair is suspect (nothing from the member for 1.5 s: the
// receiver takes the first copy and counts the second as a path duplicate, not as lost), and through the relay alone otherwise;
// a message for everyone is split into one copy for each member as soon as any pair carries one, and each copy takes its member's
// route. Acceptance is asked again at every send: a member this player no longer accepts is sent nothing over a pair.
//
// The co-op version gate (docs/coop.md, "Co-op version"). A game says its co-op version to every member with BUILD (coop_proto.h), a sealed
// message the session owns, when it joins or a member does and every two seconds after; each game judges the number it hears against
// its own. A member whose number is not this game's, or that was heard for BUILD_WAIT_MS and sent none (every build before the gate), is
// refused. Until a member's number has come and matches this game's, and also while it is refused, nothing it sends reaches a layer and
// nothing but BUILD and BYE is sent to it (a message for everyone becomes one for each of the others): the games of a room that match lose
// only the round trip of the first BUILD to it, and no game that cannot say its version is shown a word of this one's. The view says so
// (CoopPeer.compat) and the status says who and what to do in words (coop_version_words). The older game of a refused pair cannot say why
// (one from before the gate); it sees a member that never identifies itself, a room it cannot accept.
#include "coop_net.h"   // (first: winsock2.h before windows.h)

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop.h"
#include "coop_relay.h"
#include "coop_portmap.h"
#ifndef LONGSHOT_ENV_H   // (env_on: the switches' one rule)
#include "../gpu/vk/compat/longshot_env.h"
#endif

void hos_log(const char *fmt, ...);

enum {
    PING_MS = 2000, SILENCE_MS = 8000, BURST_GAP_MS = 250, BACKOFF_FIRST_MS = 1000, BACKOFF_MAX_MS = 15000,
    BURST_TRIES = 4,                 // CONNECTs per burst
    NO_ROOM_WAIT_MS = 10000,         // a room that is not there is asked for this often at most (each asks the relay for a join)
    RATE_WAIT_MS = 60000,            // the wait after the relay refused a join for the network's budget
    NO_ROOM_QUICK = 3,               // a room the relay lost is asked for again after 1, 2 and 4 times backoff_first_ms, then every NO_ROOM_WAIT_MS
    RECOVER_MS = 120000,             // a session that does not keep its room (no HOS_COOP_AUTO) waits this long for a room the relay lost
    NOTE_MS = 15000,                 // a refusal of the player's own request (a removal) shows in the status this long
    ROSTER_AHEAD = 1 << 20,          // a roster's number is taken at most this far ahead of the last one's
    ROSTER_STALE_MS = 4000,          // after the silence time and this long without a roster taken, any roster is taken
    STATS_MS = 60000,                // the periodic counters line, while in a room
    LOG_EVERY_MS = 30000,            // a repeated cause logs this often
    RENAME_MS = 1000,                // a name change joins the room again after this much quiet
    OUT_SLOTS = 64,                  // messages waiting to be sent
    DEFAULT_PORT = 24680,
    VIEW_HOOKS = 8,
    TICK_HOOKS = 4,
    BUILD_MS = 2000,                 // BUILD to everyone this often, once the first few have gone
    BUILD_WAIT_MS = 5000,            // a member heard this long that sent no BUILD is a game from before the gate
};

typedef struct {
    uint8_t dst, kind;
    uint16_t len;
    uint64_t pos_self, pos_session, pos_epoch; // POS recipients fixed at enqueue, rechecked at send
    uint8_t data[COOP_MAX_MESSAGE];
} OutMsg;
typedef struct { CoopMsgFn fn; void *user; } MsgHandler;
// What one member's game said of its co-op version and what the gate made of it (the stepping thread's). It is of one session of the member:
// while the roster names another for the member the verdict is PENDING, and when the roster names this one again (a forged roster, a relay that
// lists the member's session again after another) so is the verdict; the first message of another session starts the record again.
typedef struct {
    uint64_t session;         // the session of the member this is the record of (0: none)
    uint64_t first_heard;     // the first message of that session that opened (0: none yet)
    uint16_t version;         // the number it said (when known)
    char label[COOP_BUILD_LABEL_MAX + 1];
    uint8_t known, compat;    // COOP_COMPAT_*
    CoopMods mods;            // the digest of its RomFS mods that came with the number (known 0: none yet)
    uint64_t said_whole, said_own;   // the digests (the member's, this game's) the words of a mods refusal were last said for
} PeerBuild;
typedef struct { CoopViewFn fn; void *user; } ViewHook;
typedef struct { CoopTickFn fn; void *user; } TickHook;

enum { EVENT_RETRY_MS = 250, EVENT_ACK_MS = 50, EVENT_SEND_MS = 32 };
typedef struct { CoopEventFn fn; void *user; } EventHandler;
typedef struct {
    uint64_t session, next, ack_epoch;
    uint16_t acked, sent, attempted;
} EventTarget;
typedef struct {
    uint64_t id;
    uint16_t len;
    uint8_t kind;
    uint64_t deadline;                        // save events only; monotonic local deadline
    uint8_t transfer[16];                     // scoped cancellation, never another application's event
    EventTarget target[COOP_MAX_MEMBERS + 1];
    uint64_t queued_ms;                       // chat only: when it was first queued, on the events' clock (CoopSess.event_now)
    char name[COOP_MAX_MEMBERS + 1][COOP_NAME_MAX + 1];   // chat only: each recipient's name when it was queued
    uint8_t bytes[COOP_EVENT_MAX];
} EventOut;
// A chat line queued for a member whose session then ended (the relay dropped the player, which joined again as a new session of the same member id)
// before the line was acknowledged is kept, and queued for the member's next session: the same member id and name, bound by the consent owner,
// within CHAT_CARRY_MS (the relay keeps a dropped member's id for that long: it is the same player's) of the line first being queued, at most
// CHAT_CARRY_LINES lines in all, the oldest going first. Chat only: every other kind, and a chat line whose consent is revoked, is given up with the
// session as before. docs/coop.md, "Reliable events".
enum { CHAT_CARRY_MS = 60000, CHAT_CARRY_LINES = 4, CHAT_CARRY_BYTES = 256 };
typedef struct {
    uint64_t event, queued_ms, session;   // the id of the event it was (the lines keep their order), when it was first queued, the session it was queued for (gone)
    uint16_t len;
    uint8_t id;                           // the member it was queued for
    char name[COOP_NAME_MAX + 1];
    uint8_t bytes[CHAT_CARRY_BYTES];
} ChatCarry;
typedef struct {
    uint64_t session, id, high, ack_at, epoch, consent_epoch;
    uint16_t len, parts;
    uint8_t kind, dirty;
    uint8_t bytes[COOP_EVENT_MAX];
} EventIn;

// A cause that logs at most once per LOG_EVERY_MS.
enum { L_MALFORMED, L_SENDER, L_TAG, L_REPLAY, L_OUTBOX, L_NO_SERVER, L_RESOLVE, L_SOCKET, L_CAUSES };

// The counters of one sender's session seen last: a counter at most 64 below the highest is taken once, an older one
// is not, unless the sender's own messages keep arriving below the window (window_below). A new session (the roster
// names it) starts a new window. low and low_n: the last counter that opened below it, and how many did in a row. direct: bit k
// is set when the first copy of counter high - k came over a pair (not through the relay), and second when a copy that came by the
// other route has been counted, so that a copy that comes by the other route is told from a replay, and counted once.
typedef struct { uint64_t session; uint32_t high, low; uint64_t bits, direct, second; int valid, low_n; } Window;
enum { WINDOW_AGAIN = 4 };

struct CoopSess {
    // ---- settings, set by coop_sess_new and coop_sess_configure
    char tag[16];
    uint32_t ping_ms, silence_ms, burst_gap_ms, backoff_first_ms, backoff_max_ms, stats_ms, recover_ms;
    // what the stepping thread works with now
    char server[160], name[COOP_NAME_MAX + 1], host[128];
    uint16_t port, local_port;
    uint64_t client_id;
    unsigned drop_pct;
    int retry;
    const CoopPathOps *path_ops;                // the path layer (coop_path.h); NULL: none is linked, and there are no direct paths
    CoopPathParams path_params;                 // coop_direct, the backend, the ports and the path layer's timers
    char stun[96];                              // coop_stun: "host[:port]" of the STUN server for the agents; "": the relay's own address

    // ---- shared, behind lock
    CoopLock lock;
    CoopEvent off_done;
    CoopEvent wake;                             // a command or settings were queued: a session with no socket to wait on takes them now
    int cmd;                                    // a command waiting (COOP_CMD_*), 0 none; a later one replaces it
    char cmd_secret[COOP_SECRET_LEN + 1];
    int cmd_remove;                             // a member the maker removes, 0 none, and its session in the view then
    uint64_t cmd_remove_session;
    char cmd_note[96];                          // a refusal of a player's request that the next step shows in the status, "" none
    int cfg_pending;                            // pending holds settings the thread has not applied
    struct {
        char server[160], name[COOP_NAME_MAX + 1], why[48], stun[96];
        uint64_t client_id;
        uint16_t local_port;
        unsigned drop_pct;
        int retry, on;
        const CoopPathOps *path_ops;
        CoopPathParams path;
    } pending;
    OutMsg *out;
    unsigned out_head, out_tail;
    CoopView view;
    PeerBuild peer_build[COOP_MAX_MEMBERS + 1]; // the gate's verdicts, by member id: the stepping thread writes and reads them; the view copies them under the lock
    uint64_t heard_at[COOP_MAX_MEMBERS + 1];    // last message of each member that opened, by id; 0 never
    CoopPathInfo path_pub[COOP_MAX_MEMBERS + 1]; // what each pair shows, copied by the thread that owns the path layer; valid while path_pub_valid
    int path_pub_valid;
    MsgHandler msg[256];
    ViewHook hooks[VIEW_HOOKS];
    int n_hooks;
    TickHook ticks[TICK_HOOKS];
    int n_ticks;
    int pub_state;                              // state, readable without the lock
    int pub_joined;
    uint64_t accepted_self, accepted[COOP_MAX_MEMBERS + 1];
    uint64_t accepted_epoch[COOP_MAX_MEMBERS + 1]; // revocations remembered even across revoke/reaccept between steps
    uint64_t presence_self, presence[COOP_MAX_MEMBERS + 1];
    uint64_t download_self, download[COOP_MAX_MEMBERS + 1], download_epoch[COOP_MAX_MEMBERS + 1];
    uint64_t save_next_send;
    EventHandler event_handler[256];
    EventOut event_out[COOP_EVENT_SLOTS];
    uint64_t event_id;                         // allocated under lock, never reused in a session
    // Incoming reassembly and pacing are used only by the stepping thread.
    EventIn event_in[COOP_MAX_MEMBERS + 1];
    uint64_t event_next_send;
    unsigned event_turn;
    ChatCarry chat_carry[CHAT_CARRY_LINES];    // the kept lines, the oldest first (under lock)
    unsigned n_chat_carry;
    uint64_t event_now;                        // the clock of the last events_tick, which tells the age of a kept line wherever the call that needs it comes from (under lock)

    // ---- the stepping thread's
    CoopState state;
    CoopUdp *sock;
    CoopRelay *host_relay;                      // optional, only the process's Make a room owns one
    CoopPaths *paths;                           // the path layer: while in a room with coop_direct on and a backend linked
    int paths_said;                             // the log said why it is not made (or that it was) for the present settings
    CoopPortmap *map;                           // the router's mapping of the direct paths' port (coop_portmap.h), asked for with the first agent
    CoopPortmap *map_old;                       // one being asked removed (stepped until the gateway answers or 100 ms are over)
    uint16_t map_port;                          // the port map is for (0: no agent; map is NULL too, or with the switch off, for any port)
    uint8_t map_offered_ip[4];                  // what the path layer was last given to offer as the mapped address
    uint16_t map_offered_port;                  // (0: nothing)
    int process_session;
    CoopAddr relay;
    int relay_known;
    char relay_text[64];                        // the relay's resolved address, for the trace
    int intent, made_room;                      // CONNECT's intent; this session's own CREATE made the room
    int recovering;                             // the relay lost the room (a restart): this session makes it again or waits for it, until recover_ms if it has no retry
    uint64_t recover_at;                        // when the relay first said so
    unsigned no_room_asks;                      // "no such room" answers since
    uint64_t room_session;                      // the session the room lists for this player since its last JOINED
    char want[COOP_SECRET_LEN + 1];             // the secret of the room being joined or made
    uint8_t locator[COOP_KEY_LEN];              // of want: the relay's name of the room and the tags' key
    uint8_t msg_key[COOP_MSG_KEY_LEN];          // of want: seals the players' messages
    uint64_t session, nonce;                    // this join's session (in the roster); this attempt's nonce
    uint8_t cookie[COOP_COOKIE_LEN], token[COOP_COOKIE_LEN];
    int have_cookie, have_token, said_answer, heard_relay;
    uint32_t connect_seq, out_seq, out_counter;
    uint64_t next_tx, last_connect_tx, last_rx, next_ping, next_stats, rename_at;
    uint16_t build_version;                     // this game's co-op version and the name of its build (coop_proto.h), what BUILD says
    char build_label[COOP_BUILD_LABEL_MAX + 1];
    CoopMods mods;                              // the digest of the RomFS mods this game plays with, which BUILD carries: the process's (coop_set_mods), as of the last step
    int mods_set;                               // tests: this session's digest is its own, whatever the process's is
    const CoopMods *mods_seen;                  // the process's digest this session last took (coop_set_mods makes a new one each time): a pointer, never read through here
    int mods_taken;                             // mods_seen means something (a process with no mods layer has the NULL one)
    int gate_off;                               // tests: this session plays a build from before the gate: it sends no BUILD, takes none and refuses nobody
    uint64_t build_at;                          // when BUILD goes next (0: now)
    unsigned build_sent;                        // BUILD sent since the roster last changed: the first few come close together
    uint64_t roster_at, roster_rejoin_at;       // when a roster was last taken; the last rejoin a roster asked for
    int own_taken;                              // the roster taken last lists another session for this player
    uint32_t backoff;
    int burst_left;
    uint32_t room;
    int self;
    char secret[COOP_SECRET_LEN + 1];           // of the room we are in
    CoopRoster roster;
    uint32_t roster_seq;
    Window rw[COOP_MAX_MEMBERS + 1];
    char status[96];
    char note[96];                              // a refusal of the player's own request, shown as the status until note_until (the stepping thread's)
    uint64_t note_until;
    int dirty;
    int off_applied;                            // a stop was applied: off_done is set once the view saying so is published
    uint64_t rng;
    uint64_t log_at[L_CAUSES];
    uint32_t n_tx, n_rx, n_lost;                // (read by other threads for the view: written with bump)
    uint64_t bytes_tx, bytes_rx, pair_tx, pair_rx;   // the sizes of the datagrams n_tx and n_rx count, and of those sent and taken over pairs (the stepping thread's)
    uint32_t n_malformed, n_bad_tag, n_sender, n_dup, n_test_drop, n_outbox_full;
    uint64_t n_event_retries, n_event_given_up, stats_seen; /* lock: repeated fragments and retired recipient deliveries */
    uint8_t rx[2048];
};

/* Caller holds s->lock. Completion ACKs clear the session without going through this path. */
static void event_drop_target(CoopSess *s, EventTarget *target) {
    if (target->session) s->n_event_given_up++, target->session = 0;
}
static void event_out_discard(CoopSess *s, EventOut *event) {
    if (!event->id) return;
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) event_drop_target(s, &event->target[id]);
    event->id = 0;
}

// ---- logging

// HOS_COOP_TRACE=1: a line per datagram, and the relay's address (never logged otherwise)
static int trace_on(void) {
    static volatile int on = -1;   // (read once; two threads reading it at once both find the same answer)
    if (on < 0) on = env_on("HOS_COOP_TRACE");
    return on;
}
#define TRACE(s, ...) do { if (trace_on()) say(s, __VA_ARGS__); } while (0)
static void say(const CoopSess *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void say(const CoopSess *s, const char *fmt, ...) {
    char msg[1152];   /* includes worst-case decimal stats counters and byte counts, and the path state of seven members, without dropping the final fields */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (s->tag[0]) hos_log("coop[%s]: %s", s->tag, msg);
    else hos_log("coop: %s", msg);
}

// 1 when cause may log now: the first time, then once per LOG_EVERY_MS (the periodic counters line has the totals).
static int log_ready(CoopSess *s, int cause, uint64_t now) {
    if (s->log_at[cause] && now - s->log_at[cause] < LOG_EVERY_MS) return 0;
    s->log_at[cause] = now ? now : 1;
    return 1;
}
#define SAY_LIMITED(s, cause, now, ...) do { if (log_ready(s, cause, now)) say(s, __VA_ARGS__); } while (0)

static const char *type_name(unsigned t) {
    switch (t) {
    case COOP_T_CONNECT: return "CONNECT";
    case COOP_T_CHALLENGE: return "CHALLENGE";
    case COOP_T_JOINED: return "JOINED";
    case COOP_T_ERROR: return "ERROR";
    case COOP_T_ROSTER: return "ROSTER";
    case COOP_T_PING: return "PING";
    case COOP_T_PONG: return "PONG";
    case COOP_T_LEAVE: return "LEAVE";
    case COOP_T_KICK: return "KICK";
    case COOP_T_DATA: return "DATA";
    default: return "?";
    }
}

// ---- the co-op version gate (the header of this file; coop_proto.h's BUILD)

// 1 when the gate lets messages of this member through, both ways: only when its number matches this game's (a member whose number has
// not come is held back as one that is refused is, and for a build from before the gate that is for good).
static int gate_open(const CoopSess *s, int id) {
    return s->gate_off || id < 1 || id > COOP_MAX_MEMBERS || s->peer_build[id].compat == COOP_COMPAT_SAME;
}
// What the gate holds back from a member that is not the same: everything but BUILD (the number must go on, so that the member that updates is
// let in) and BYE.
static int gate_kind(uint8_t kind) { return kind != COOP_K_BUILD && kind != COOP_K_BYE; }
// The RomFS mods this game plays with (docs/coop.md, "Mods"): the process's digest, set by the game's mods layer. NULL is a game with no mods layer, which
// is a game with no mods; the pending digest is one the layer has not finished (nothing crosses until it has); a digest it sets is never changed or freed, so
// that a session may copy it while the layer sets the next.
static const CoopMods mods_pending_digest;   // (known 0)
static const CoopMods *volatile g_mods;
void coop_set_mods_pending(void) { __atomic_store_n(&g_mods, &mods_pending_digest, __ATOMIC_RELEASE); }
void coop_set_mods(const CoopMods *mods) {
    CoopMods *copy = (CoopMods *)malloc(sizeof *copy);
    if (!copy) {
        hos_log("coop: out of memory: this game's mods stay unknown to the other players");
        return;
    }
    *copy = *mods;
    __atomic_store_n(&g_mods, copy, __ATOMIC_RELEASE);
}
// This session's own digest, as the process's is now. A change is said to everyone at once (BUILD carries it) and published (the verdicts follow it).
static void mods_refresh(CoopSess *s) {
    if (s->mods_set) return;
    const CoopMods *now = __atomic_load_n(&g_mods, __ATOMIC_ACQUIRE);
    if (s->mods_taken && now == s->mods_seen) return;
    s->mods_taken = 1, s->mods_seen = now;
    CoopMods digest;
    if (now) digest = *now;
    else coop_mods_empty(&digest);
    if (digest.known == s->mods.known && digest.whole == s->mods.whole && digest.count == s->mods.count) return;
    s->mods = digest;
    s->build_at = 0, s->build_sent = 0, s->dirty = 1;
}

// A member nothing is known of: its number has not come (and it has not been heard), so its verdict is PENDING.
static void build_forget(CoopSess *s, int id) {
    memset(&s->peer_build[id], 0, sizeof s->peer_build[id]);
    s->peer_build[id].compat = COOP_COMPAT_PENDING;
}
static void build_forget_all(CoopSess *s) {
    for (int id = 0; id <= COOP_MAX_MEMBERS; id++) build_forget(s, id);
}

// ---- small things

// One more on a counter the view shows: coop_sess_view reads those three from other threads without waiting for the
// stepping thread, their only writer.
static void bump(uint32_t *n) { __atomic_store_n(n, *n + 1, __ATOMIC_RELAXED); }

static uint32_t rnd(CoopSess *s) {   // xorshift64*: for the test drop and nothing else
    s->rng ^= s->rng >> 12, s->rng ^= s->rng << 25, s->rng ^= s->rng >> 27;
    return (uint32_t)((s->rng * 0x2545F4914F6CDD1Dull) >> 32);
}

// 64 random bits from the system's source (sessions, nonces), never 0; 0 when the source failed: there is no fallback,
// since a session or nonce someone could guess would let them answer for the relay or take this player's place.
static uint64_t random64(void) {
    uint64_t v = 0;
    if (!coop_random(&v, sizeof v)) return 0;
    return v ? v : 1;
}

static void copy_str(char *dst, size_t cap, const char *src) {
    snprintf(dst, cap, "%s", src ? src : "");
}

// "XXX…" of a secret, for the log: the whole secret never goes there.
static const char *label_of(const char *secret, char out[8]) {
    if (secret[0]) coop_secret_short(secret, out);
    else copy_str(out, 8, "");
    return out;
}

static void set_status(CoopSess *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void set_status(CoopSess *s, const char *fmt, ...) {
    char text[sizeof s->status];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (strcmp(text, s->status)) memcpy(s->status, text, sizeof text), s->dirty = 1;
}

static void set_state(CoopSess *s, CoopState st) {
    if (s->state != st) s->dirty = 1;
    s->state = st;
    __atomic_store_n(&s->pub_state, (int)st, __ATOMIC_RELEASE);
    __atomic_store_n(&s->pub_joined, st == COOP_JOINED, __ATOMIC_RELEASE);
}

int coop_server_parse(const char *text, char *host, size_t cap, uint16_t *port) {
    while (*text == ' ') text++;
    size_t n = strlen(text);
    while (n && text[n - 1] == ' ') n--;
    if (!n) return 0;
    const char *h = text, *colon = NULL;
    size_t hn = n;
    if (*text == '[') {   // [v6] or [v6]:port
        const char *close = memchr(text, ']', n);
        if (!close) return 0;
        h = text + 1, hn = (size_t)(close - h);
        if (close + 1 < text + n) {
            if (close[1] != ':') return 0;
            colon = close + 1;
        }
    } else {
        size_t colons = 0;
        for (size_t i = 0; i < n; i++)
            if (text[i] == ':') colons++, colon = text + i;
        if (colons > 1) colon = NULL;   // a bare IPv6 address
        else if (colon) hn = (size_t)(colon - text);
    }
    uint32_t p = DEFAULT_PORT;
    if (colon) {
        const char *d = colon + 1;
        size_t dn = (size_t)(text + n - d);
        if (!dn || dn > 5) return 0;
        p = 0;
        for (size_t i = 0; i < dn; i++) {
            if (d[i] < '0' || d[i] > '9') return 0;
            p = p * 10 + (uint32_t)(d[i] - '0');
        }
        if (!p || p > 65535) return 0;
    }
    if (!hn || hn >= cap) return 0;
    memcpy(host, h, hn);
    host[hn] = 0;
    *port = (uint16_t)p;
    return 1;
}

// ---- sending

// A datagram, packed, to the relay.
static void send_packed(CoopSess *s, uint8_t type, uint8_t dst, const uint8_t *d, size_t k) {
    if (!k || !s->sock || !s->relay_known) return;
    coop_udp_send(s->sock, &s->relay, d, k);
    bump(&s->n_tx);
    s->bytes_tx += k;
    TRACE(s, "tx %s to %u, %u bytes", type_name(type), dst, (unsigned)k);
}

// One datagram to the relay, tagged with the locator.
static void send_dgram(CoopSess *s, uint8_t type, uint32_t room, uint8_t src, uint8_t dst, uint32_t seq,
                       const void *payload, size_t n) {
    uint8_t d[COOP_MAX_DGRAM];
    CoopHdr h = {.ver = COOP_PROTO, .type = type, .src = src, .dst = dst, .room = room, .seq = seq};
    send_packed(s, type, dst, d, coop_dgram_pack(d, sizeof d, &h, payload, n, s->locator));
}

// A datagram of the room we are in.
static void send_room(CoopSess *s, uint8_t type, uint8_t dst, const void *payload, size_t n) {
    send_dgram(s, type, s->room, (uint8_t)s->self, dst, s->out_seq++, payload, n);
}

static void go_left(CoopSess *s, const char *why, int log_it);
static void events_reset(CoopSess *s);
static void paths_stop(CoopSess *s);
static int path_accepted(CoopSess *s, int member, uint64_t *session, int held);

// A sealed payload as the datagram of the room's DATA type: the same bytes go to the relay, which forwards them in its own
// datagram, and over a pair, which delivers them to the member as they are.
static size_t pack_data(CoopSess *s, uint8_t dst, const uint8_t *payload, size_t n, uint8_t d[COOP_MAX_DGRAM]) {
    const CoopHdr h = {.ver = COOP_PROTO, .type = COOP_T_DATA, .src = (uint8_t)s->self, .dst = dst, .room = s->room, .seq = s->out_seq++};
    return coop_dgram_pack(d, COOP_MAX_DGRAM, &h, payload, n, s->locator);
}

// Where a message to member goes (COOP_ROUTE_*): the relay unless coop_direct is on, the member is still accepted (asked here, at
// every send, against the live roster and the acceptance: held says the caller has s->lock) and the pair to it is proven.
static int route_of(CoopSess *s, int member, int held) {
    uint64_t session;
    if (!s->paths || !path_accepted(s, member, &session, held)) return COOP_ROUTE_RELAY;
    return s->path_ops->route(s->paths, member);
}

// One message sealed for dst (a member, or everyone as one datagram for the relay to copy), on the route of its member: the relay's,
// the pair's, or both, in which case the receiver takes the first copy that arrives. A pair that does not take the datagram
// leaves it to the relay. 0 when the session ended doing it.
static int seal_to(CoopSess *s, uint8_t dst, uint8_t kind, const void *bytes, size_t n, int held) {
    if (dst != COOP_DST_ALL && gate_kind(kind) && !gate_open(s, dst)) return 1;   // a member refused for its co-op version is sent nothing
    if (s->out_counter == UINT32_MAX) {   // the nonce includes this counter: a new join must supply a new session
        go_left(s, "encrypted message counter exhausted; join the room again", 1);
        return 0;
    }
    uint8_t payload[COOP_MAX_PAYLOAD], d[COOP_MAX_DGRAM];
    const size_t k = coop_seal(payload, sizeof payload, s->msg_key, (uint8_t)s->self, dst, s->session, ++s->out_counter, kind, bytes, n);
    const size_t dn = k ? pack_data(s, dst, payload, k, d) : 0;
    if (!dn) return 1;
    const int route = dst == COOP_DST_ALL ? COOP_ROUTE_RELAY : route_of(s, dst, held);
    const int on_pair = route != COOP_ROUTE_RELAY && s->path_ops->send_direct(s->paths, dst, d, dn);
    if (on_pair) {
        s->pair_tx += dn;
        TRACE(s, "tx DATA to %u, %u bytes (direct path)", dst, (unsigned)dn);
    }
    if (route != COOP_ROUTE_DIRECT || !on_pair) send_packed(s, COOP_T_DATA, dst, d, dn);
    return 1;
}

// A player message, sealed with the room's message key under this session and the next counter. For everyone, it is one datagram for
// the relay to copy until a pair carries some member's messages; then each member gets a copy of its own (sealed for it, as a
// message to one member is), over its own route. held: the caller holds s->lock (the final check of a pose and its send are one step).
static void send_sealed_x(CoopSess *s, uint8_t dst, uint8_t kind, const void *bytes, size_t n, int held) {
    if (dst == COOP_DST_ALL) {
        // (one datagram for the relay to copy does not keep a member that is refused for its co-op version out of it: each of the others gets its own)
        int split = 0;
        for (int i = 0; i < s->roster.n; i++) {
            const int id = s->roster.m[i].id;
            if (id == s->self) continue;
            split |= (s->paths && route_of(s, id, held) != COOP_ROUTE_RELAY) || (gate_kind(kind) && !gate_open(s, id));
        }
        if (split) {
            for (int i = 0; i < s->roster.n; i++)
                if (s->roster.m[i].id != s->self && !seal_to(s, s->roster.m[i].id, kind, bytes, n, held)) return;
            return;
        }
    }
    seal_to(s, dst, kind, bytes, n, held);
}
static void send_sealed(CoopSess *s, uint8_t dst, uint8_t kind, const void *bytes, size_t n) { send_sealed_x(s, dst, kind, bytes, n, 0); }

static void send_connect(CoopSess *s, uint64_t now) {
    CoopConnect c = {.intent = (uint8_t)s->intent, .client_id = s->client_id, .session = s->session, .nonce = s->nonce};
    uint8_t payload[128];
    memcpy(c.locator, s->locator, COOP_KEY_LEN);
    copy_str(c.name, sizeof c.name, s->name);
    if (s->have_cookie) memcpy(c.cookie, s->cookie, COOP_COOKIE_LEN);
    if (s->have_token) memcpy(c.token, s->token, COOP_COOKIE_LEN);
    size_t n = coop_connect_pack(payload, sizeof payload, &c);
    send_dgram(s, COOP_T_CONNECT, 0, 0, 0, s->connect_seq, payload, n);
    if (!s->have_cookie) s->last_connect_tx = now;
}

// ---- leaving

static void close_socket(CoopSess *s) {
    if (s->sock) coop_udp_close(s->sock);
    s->sock = NULL;
}

// Tells the others and the relay, twice (a datagram may be lost): BYE to every member, then LEAVE.
static void say_goodbye(CoopSess *s) {
    if (!s->sock || !s->relay_known || !s->room) return;
    for (int i = 0; i < 2; i++) {
        if (s->state == COOP_JOINED) send_sealed(s, COOP_DST_ALL, COOP_K_BYE, NULL, 0);
        send_room(s, COOP_T_LEAVE, 0, NULL, 0);
    }
}

static void stop_host_relay(CoopSess *s) {
    if (!s->host_relay) return;
    coop_relay_stop(&s->host_relay);
    s->host[0] = 0;
    if (s->server[0]) coop_server_parse(s->server, s->host, sizeof s->host, &s->port);
    s->relay_known = 0;
}

// Out of the room (or never in): closes the socket and shows why. `why` is the log's reason; `shown` what the tab says: the same, or
// the reason shortened and what to do next (the status line holds about 45 characters at the Large menu size, a next step after
// them is cut off).
static void go_left_say(CoopSess *s, const char *why, const char *shown, int log_it) {
    int was_in = s->state == COOP_JOINED || s->state == COOP_RECONNECTING;
    if (log_it) {
        if (was_in) say(s, "left room (%s)", why);
        else say(s, "no room: %s", why);
    }
    close_socket(s);
    paths_stop(s);
    stop_host_relay(s);
    s->room = 0, s->self = 0, s->made_room = 0;
    s->recovering = 0, s->note[0] = 0;
    s->roster.n = 0;
    s->have_token = 0;
    memset(s->rw, 0, sizeof s->rw);
    build_forget_all(s);
    s->build_at = 0, s->build_sent = 0;
    events_reset(s);
    set_state(s, COOP_LEFT);
    set_status(s, "%s", shown);
    s->dirty = 1;
}
static void go_left(CoopSess *s, const char *why, int log_it) { go_left_say(s, why, why, log_it); }

// ---- reaching the relay

// A socket and the relay's address, when there are none yet. 0 and a status when they cannot be had.
static int ensure_socket(CoopSess *s, uint64_t now) {
    if (!s->sock) {
        s->sock = coop_udp_open(s->local_port);
        if (!s->sock) {
            set_status(s, "cannot open a UDP socket: check the firewall");
            SAY_LIMITED(s, L_SOCKET, now, "cannot open a UDP socket");
            return 0;
        }
    }
    if (!s->relay_known) {
        say(s, "connecting to the relay");
        TRACE(s, "the relay is %s", s->server);
        if (!coop_net_resolve(s->host, s->port, &s->relay)) {
            set_status(s, "cannot find the relay's address: check Relay");
            SAY_LIMITED(s, L_RESOLVE, now, "cannot resolve the relay's name");
            return 0;
        }
        coop_addr_str(&s->relay, s->relay_text, sizeof s->relay_text);
        s->relay_known = 1;
    }
    return 1;
}

static void schedule_backoff(CoopSess *s, uint64_t now) {
    s->next_tx = now + s->backoff;
    if (!s->heard_relay && s->sock && s->relay_known) set_status(s, "no answer from the relay; trying again in %u s", (s->backoff + 500) / 1000);
    s->backoff = s->backoff * 2 > s->backoff_max_ms ? s->backoff_max_ms : s->backoff * 2;
}

// A new attempt to get into a room: intent, the room's secret, and whether it is a rejoin of the room we were in (which
// keeps the rejoin token). Every attempt is a new session and a new nonce; 0 (and no room) when the system's random
// source cannot give them.
static int begin_episode(CoopSess *s, int intent, const char *secret, int rejoin, uint64_t now) {
    uint64_t session = random64(), nonce = random64();
    if (!session || !nonce) {
        go_left(s, "the system's random source failed: co-op needs it", 1);
        return 0;
    }
    s->intent = intent;
    if (secret != s->want) copy_str(s->want, sizeof s->want, secret);   // a rejoin passes the secret it already holds
    coop_room_keys(s->want, s->locator, s->msg_key);
    s->session = session, s->nonce = nonce, s->out_counter = 0;
    events_reset(s);
    paths_stop(s);   // (the agents of the old session end with it)
    s->connect_seq = s->out_seq++;
    s->have_cookie = s->said_answer = s->heard_relay = 0;
    if (!rejoin) s->have_token = 0;
    s->burst_left = 0;
    s->next_tx = now;
    s->backoff = s->backoff_first_ms;
    s->relay_known = 0;   // looked up again: the name may point elsewhere by now
    if (!rejoin) {
        s->room = 0, s->self = 0, s->made_room = 0;
        s->roster.n = 0;
    }
    set_state(s, rejoin ? COOP_RECONNECTING : COOP_CONNECTING);
    if (rejoin) set_status(s, "reconnecting to the relay");
    else set_status(s, "%s", intent == COOP_INTENT_CREATE ? "creating a room" : "joining the room");
    s->dirty = 1;
    return 1;
}

static void connect_timers(CoopSess *s, uint64_t now) {
    if (now < s->next_tx) return;
    if (s->burst_left == 0) {   // a new burst: the socket and the relay's address first
        if (!ensure_socket(s, now)) {
            s->relay_known = 0;
            schedule_backoff(s, now);
            return;
        }
        s->burst_left = BURST_TRIES;
    }
    send_connect(s, now);
    if (--s->burst_left) s->next_tx = now + s->burst_gap_ms;
    else schedule_backoff(s, now);
}

// ---- the roster

// 1 when every id of r is 1..8 and none repeats: what the rest of the code indexes by.
static int roster_valid(const CoopRoster *r) {
    unsigned seen = 0;
    for (int i = 0; i < r->n; i++) {
        unsigned id = r->m[i].id;
        if (id < 1 || id > COOP_MAX_MEMBERS || (seen & 1u << id)) return 0;
        seen |= 1u << id;
    }
    return 1;
}

static const CoopMemberInfo *member_of(const CoopSess *s, int id) {
    for (int i = 0; i < s->roster.n; i++)
        if (s->roster.m[i].id == id) return &s->roster.m[i];
    return NULL;
}

// ---- the co-op version gate: BUILD out, in, and the verdicts

// What the gate makes of a member now: the number it said against this game's, or, when none came and it was heard for BUILD_WAIT_MS, an
// older build than the gate. Says it once when the verdict changes (the view is published, the log has the words).
static void build_judge(CoopSess *s, int id, uint64_t now) {
    PeerBuild *b = &s->peer_build[id];
    const CoopMemberInfo *m = member_of(s, id);
    mods_refresh(s);
    int verdict = COOP_COMPAT_PENDING;
    if (m && b->session == m->session) {   // (what is known is of the session the roster names now)
        if (b->known) {
            verdict = coop_build_judge(s->build_version, b->version);
            if (verdict == COOP_COMPAT_SAME) verdict = coop_mods_judge(&s->mods, &b->mods);   // (the same version: the mods: SAME, MODS, or PENDING until both digests are here)
        } else if (b->first_heard && now - b->first_heard >= BUILD_WAIT_MS) verdict = COOP_COMPAT_NONE;
    }
    // the words of a mods refusal change with the mods lists, not only with the verdict: said again when they do
    const int mods_moved = verdict == COOP_COMPAT_MODS && b->compat == COOP_COMPAT_MODS && (b->said_whole != b->mods.whole || b->said_own != s->mods.whole);
    if (verdict == b->compat && !mods_moved) return;
    const int was = b->compat;
    b->compat = (uint8_t)verdict;
    s->dirty = 1;
    const char *name = m ? m->name : "";
    CoopVersionWords w;
    if (verdict == COOP_COMPAT_MODS) {
        b->said_whole = b->mods.whole, b->said_own = s->mods.whole;
        coop_mods_words(&s->mods, &b->mods, name, &w);
        say(s, "member %d (%s) has other mods than this game: the pair is refused, nothing crosses it. %s", id, name, w.full);
    } else if (coop_version_words(verdict, name, b->label, &w)) {
        if (verdict == COOP_COMPAT_NONE) say(s, "member %d (%s) sends no co-op version, so it is a build from before the gate; this game's is %u (%s): the pair is refused, nothing crosses it. %s",
                                              id, name, s->build_version, s->build_label, w.full);
        else say(s, "member %d (%s) uses co-op version %u (%s), this game's is %u (%s): the pair is refused, nothing crosses it. %s",
                 id, name, b->version, b->label, s->build_version, s->build_label, w.full);
    } else if (verdict == COOP_COMPAT_SAME && was == COOP_COMPAT_MODS) {
        say(s, "member %d (%s) has the same mods as this game now: the pair is no longer refused", id, name);
    } else if (verdict == COOP_COMPAT_SAME && coop_compat_refused(was)) {
        say(s, "member %d (%s) uses co-op version %u (%s) now, as this game does: the pair is no longer refused", id, name, b->version, b->label);
    }
}

// BUILD to everyone: this game's number and the name of its build.
static void build_send(CoopSess *s) {
    CoopBuild b = {.version = s->build_version};
    copy_str(b.label, sizeof b.label, s->build_label);
    b.mods = s->mods;
    uint8_t bytes[COOP_BUILD_BYTES];
    const size_t n = coop_build_pack(bytes, sizeof bytes, &b);
    if (n) send_sealed(s, COOP_DST_ALL, COOP_K_BUILD, bytes, n);
}

// What the stepping thread does of it every step in a room: BUILD out (at once, then 0.3, 1 and 2 s later, and every BUILD_MS: a lost one
// is made good at once, not at the next two seconds), and the members judged again (the wait for one that sends none runs out in here).
static void build_timers(CoopSess *s, uint64_t now) {
    if (s->gate_off) return;
    mods_refresh(s);
    if (!s->build_at || now >= s->build_at) {
        static const uint32_t gaps[] = {300, 700, 1000};
        build_send(s);
        s->build_at = now + (s->build_sent < 3 ? gaps[s->build_sent] : BUILD_MS);
        s->build_sent++;
    }
    for (int i = 0; i < s->roster.n; i++)
        if (s->roster.m[i].id != s->self) build_judge(s, s->roster.m[i].id, now);
}

// BUILD of a member: its number and the name of its build, judged. A message that is not one decides nothing.
static void build_receive(CoopSess *s, int from, const uint8_t *bytes, size_t n, uint64_t now) {
    CoopBuild b;
    if (!coop_build_parse(bytes, n, &b)) {
        SAY_LIMITED(s, L_MALFORMED, now, "a BUILD message of member %d that is not one was thrown away", from);
        return;
    }
    PeerBuild *p = &s->peer_build[from];
    if (!p->known || p->version != b.version || strcmp(p->label, b.label) || p->mods.known != b.mods.known || p->mods.whole != b.mods.whole) s->dirty = 1;
    p->known = 1, p->version = b.version;
    copy_str(p->label, sizeof p->label, b.label);
    p->mods = b.mods;
    build_judge(s, from, now);
}

// ---- reliable events and the consent owner's session-bound bindings
static int save_kind(uint8_t kind) { return kind >= COOP_K_SAVE_OFFER && kind <= COOP_K_SAVE_CHUNK; }
static int presentation_kind(uint8_t kind) {
    return kind == COOP_K_HIT || kind == COOP_K_COMBAT_CONTROL || kind == COOP_K_ATTACK || kind == COOP_K_CHAT;
}
static int presence_locked(const CoopSess *s, int member) {
    if (member < 1 || member > COOP_MAX_MEMBERS || member == s->view.self ||
        !__atomic_load_n(&s->pub_joined, __ATOMIC_ACQUIRE) || s->presence_self != s->view.session) return 0;
    for (int i = 0; i < s->view.n; i++)
        if (s->view.member[i].id == member)
            return s->presence[member] && s->presence[member] == s->view.member[i].session;
    return 0;
}
static int accepted_locked(const CoopSess *s, int member);
static int bound_locked(const CoopSess *s, int member, uint8_t kind) {
    if (!save_kind(kind)) return accepted_locked(s, member) || (presentation_kind(kind) && presence_locked(s, member));
    if (member < 1 || member > COOP_MAX_MEMBERS || member == s->view.self ||
        !__atomic_load_n(&s->pub_joined, __ATOMIC_ACQUIRE) || s->download_self != s->view.session) return 0;
    for (int i = 0; i < s->view.n; i++)
        if (s->view.member[i].id == member)
            return s->download[member] && s->download[member] == s->view.member[i].session;
    return 0;
}

static int accepted_locked(const CoopSess *s, int member) {
    if (member < 1 || member > COOP_MAX_MEMBERS || member == s->view.self ||
        !__atomic_load_n(&s->pub_joined, __ATOMIC_ACQUIRE) || s->accepted_self != s->view.session) return 0;
    for (int i = 0; i < s->view.n; i++)
        if (s->view.member[i].id == member)
            return s->accepted[member] && s->accepted[member] == s->view.member[i].session;
    return 0;
}

int coop_sess_member_accepted(CoopSess *s, int member) {
    coop_lock(&s->lock);
    int ok = accepted_locked(s, member);
    coop_unlock(&s->lock);
    return ok;
}

int coop_sess_member_present(CoopSess *s, int member) {
    coop_lock(&s->lock);
    int ok = accepted_locked(s, member) || presence_locked(s, member);
    coop_unlock(&s->lock);
    return ok;
}

// ---- a chat line across a rejoin (CHAT_CARRY_MS): these hold s->lock

static const CoopPeer *view_peer(const CoopSess *s, int id) {
    for (int i = 0; i < s->view.n; i++)
        if (s->view.member[i].id == id) return &s->view.member[i];
    return NULL;
}
// Whether member id is gone from the published view, or has another session than session
static int departed_in_view(const CoopSess *s, int id, uint64_t session) {
    const CoopPeer *p = view_peer(s, id);
    return !p || p->session != session;
}
static uint64_t event_age(uint64_t now, uint64_t then) { return now > then ? now - then : 0; }

// The line of event e, queued for member id, is kept for the member's next session instead of being given up: 1 when it was (the oldest kept line
// is given up and counted for it when all CHAT_CARRY_LINES places were taken), 0 when it is too old, is no chat line or is older than every kept one.
static int chat_carry_push(CoopSess *s, const EventOut *e, int id) {
    if (e->kind != COOP_K_CHAT || e->len > CHAT_CARRY_BYTES || event_age(s->event_now, e->queued_ms) >= CHAT_CARRY_MS) return 0;
    ChatCarry c = {.event = e->id, .queued_ms = e->queued_ms, .session = e->target[id].session, .len = e->len, .id = (uint8_t)id};
    copy_str(c.name, sizeof c.name, e->name[id]);
    memcpy(c.bytes, e->bytes, e->len);
    unsigned at = s->n_chat_carry;
    while (at && s->chat_carry[at - 1].event > c.event) at--;   // (in the order the lines were queued)
    if (s->n_chat_carry == CHAT_CARRY_LINES) {
        if (!at) return 0;
        s->n_event_given_up++;
        memmove(&s->chat_carry[0], &s->chat_carry[1], sizeof(ChatCarry) * (CHAT_CARRY_LINES - 1));
        s->n_chat_carry--, at--;
    }
    memmove(&s->chat_carry[at + 1], &s->chat_carry[at], sizeof(ChatCarry) * (s->n_chat_carry - at));
    s->chat_carry[at] = c;
    s->n_chat_carry++;
    return 1;
}

// The delivery of event e to member id ends: the member's session is not the one the event was queued for (departed: it is gone from the roster or
// listed with another), or it is no longer bound to this player. Given up and counted, except a chat line whose member departed: kept for its next
// session (chat_carry_push), counted if it is never delivered.
static void event_retire(CoopSess *s, EventOut *e, int id, int departed) {
    EventTarget *t = &e->target[id];
    if (!t->session) return;
    if (departed && chat_carry_push(s, e, id)) t->session = 0;
    else event_drop_target(s, t);
}

void coop_sess_presence_members(CoopSess *s, const CoopView *view, uint32_t members) {
    coop_lock(&s->lock);
    if (view && (view->version != s->view.version || view->session != s->view.session)) {
        coop_unlock(&s->lock); return;
    }
    uint64_t self = view && view->state == COOP_JOINED ? view->session : 0;
    uint64_t next[COOP_MAX_MEMBERS + 1] = {0};
    for (int i = 0; view && self && i < view->n; i++) {
        const CoopPeer *p = &view->member[i];
        if (p->id >= 1 && p->id <= COOP_MAX_MEMBERS && p->id != view->self && (members & (1u << p->id)))
            next[p->id] = p->session;
    }
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        if (s->presence[id] && (s->presence_self != self || s->presence[id] != next[id]) &&
            s->accepted_epoch[id] != UINT64_MAX) s->accepted_epoch[id]++;
        s->presence[id] = s->accepted_epoch[id] == UINT64_MAX ? 0 : next[id];
    }
    s->presence_self = self;
    for (int i = 0; i < COOP_EVENT_SLOTS; i++) {
        EventOut *e = &s->event_out[i];
        if (!presentation_kind(e->kind)) continue;
        int any = 0;
        for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
            if (!bound_locked(s, id, e->kind)) event_retire(s, e, id, departed_in_view(s, id, e->target[id].session));
            any |= e->target[id].session != 0;
        }
        if (!any) e->id = 0;
    }
    coop_unlock(&s->lock);
}

void coop_sess_accept_members(CoopSess *s, const CoopView *view, uint32_t members) {
    coop_lock(&s->lock);
    if (view && (view->version != s->view.version || view->session != s->view.session)) {
        coop_unlock(&s->lock);
        return;
    }
    uint64_t self = view && view->state == COOP_JOINED ? view->session : 0;
    uint64_t accepted[COOP_MAX_MEMBERS + 1] = {0};
    for (int i = 0; view && self && i < view->n; i++) {
        const CoopPeer *p = &view->member[i];
        if (p->id >= 1 && p->id <= COOP_MAX_MEMBERS && p->id != view->self && (members & (1u << p->id)))
            accepted[p->id] = p->session;
    }
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        if (s->accepted[id] && (s->accepted_self != self || s->accepted[id] != accepted[id]) &&
            s->accepted_epoch[id] != UINT64_MAX) s->accepted_epoch[id]++;
        // Never reuse a receipt epoch. Exhaustion stays closed until this local session ends.
        s->accepted[id] = s->accepted_epoch[id] == UINT64_MAX ? 0 : accepted[id];
    }
    s->accepted_self = self;
    /* A gameplay rebind must not grant or revoke independently accepted downloads. */
    for (int i = 0; i < COOP_EVENT_SLOTS; i++) {
        EventOut *e = &s->event_out[i];
        if (save_kind(e->kind)) continue;
        int any = 0;
        for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
            if (!bound_locked(s, id, e->kind)) event_retire(s, e, id, departed_in_view(s, id, e->target[id].session));
            any |= e->target[id].session != 0;
        }
        if (!any) e->id = 0;
    }
    coop_unlock(&s->lock);
}

void coop_sess_download_members(CoopSess *s, const CoopView *view, uint32_t members) {
    coop_lock(&s->lock);
    if (view && (view->version != s->view.version || view->session != s->view.session)) {
        coop_unlock(&s->lock); return;
    }
    uint64_t self = view && view->state == COOP_JOINED ? view->session : 0;
    uint64_t accepted[COOP_MAX_MEMBERS + 1] = {0};
    for (int i = 0; view && self && i < view->n; i++) {
        const CoopPeer *p = &view->member[i];
        if (p->id >= 1 && p->id <= COOP_MAX_MEMBERS && p->id != view->self && (members & (1u << p->id))) accepted[p->id] = p->session;
    }
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        if (s->download[id] && (s->download_self != self || s->download[id] != accepted[id]) && s->download_epoch[id] != UINT64_MAX)
            s->download_epoch[id]++;
        s->download[id] = s->download_epoch[id] == UINT64_MAX ? 0 : accepted[id];
    }
    s->download_self = self;
    for (int i = 0; i < COOP_EVENT_SLOTS; i++) {
        EventOut *e = &s->event_out[i];
        if (!save_kind(e->kind)) continue;
        int any = 0;
        for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
            if (!bound_locked(s, id, e->kind)) event_drop_target(s, &e->target[id]);
            any |= e->target[id].session != 0;
        }
        if (!any) e->id = 0;
    }
    coop_unlock(&s->lock);
}

static void events_reset(CoopSess *s) {
    coop_lock(&s->lock);
    s->accepted_self = s->event_id = 0;
    memset(s->accepted, 0, sizeof s->accepted);
    memset(s->accepted_epoch, 0, sizeof s->accepted_epoch);
    s->presence_self = 0;
    memset(s->presence, 0, sizeof s->presence);
    s->download_self = s->save_next_send = 0;
    memset(s->download, 0, sizeof s->download);
    memset(s->download_epoch, 0, sizeof s->download_epoch);
    for (int i = 0; i < COOP_EVENT_SLOTS; i++) {
        event_out_discard(s, &s->event_out[i]);
        memset(s->event_out[i].target, 0, sizeof s->event_out[i].target);
    }
    s->n_event_given_up += s->n_chat_carry;   // (a line kept for a member's next session is cancelled with the rest: a new local session, or leaving)
    s->n_chat_carry = 0;
    coop_unlock(&s->lock);
    // No payload clearing: lengths/ids make the old storage unreachable.
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        EventIn *e = &s->event_in[id];
        e->session = e->id = e->high = e->ack_at = e->epoch = e->consent_epoch = 0;
        e->parts = e->dirty = 0;
    }
    s->event_next_send = 0, s->event_turn = 0;
}

int coop_sess_on_event(CoopSess *s, uint8_t kind, CoopEventFn fn, void *user) {
    if (!coop_event_kind(kind) || save_kind(kind)) return 0;
    coop_lock(&s->lock);
    s->event_handler[kind] = (EventHandler){fn, user};
    coop_unlock(&s->lock);
    return 1;
}

int coop_sess_on_save_event(CoopSess *s, uint8_t kind, CoopEventFn fn, void *user) {
    if (!save_kind(kind)) return 0;
    coop_lock(&s->lock);
    s->event_handler[kind] = (EventHandler){fn, user};
    coop_unlock(&s->lock);
    return 1;
}

// s->lock held. member and kind are valid (enqueue_event checks them).
static int enqueue_event_locked(CoopSess *s, int member, uint8_t kind, const uint8_t transfer[16], uint64_t deadline, const void *bytes, size_t n) {
    if (save_kind(kind)) {
        unsigned saves = 0;
        for (int i = 0; i < COOP_EVENT_SLOTS; i++) {
            EventOut *e = &s->event_out[i];
            if (!e->id) continue;
            saves += save_kind(e->kind);
            /* At most one data chunk per recipient; never jump the current FIFO.
               Do not enqueue a new data event ahead of ordinary work. */
            if (kind == COOP_K_SAVE_CHUNK && (!save_kind(e->kind) || (e->kind == kind && e->target[member].session))) return COOP_EVENT_FULL;
        }
        if (saves >= 2) return COOP_EVENT_FULL;
    }
    uint64_t recipients[COOP_MAX_MEMBERS + 1] = {0};
    int any = 0;
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++)
        if ((!member || member == COOP_DST_ALL || member == id) && bound_locked(s, id, kind))
            recipients[id] = save_kind(kind) ? s->download[id] : accepted_locked(s, id) ? s->accepted[id] : s->presence[id], any = 1;
    int result = COOP_EVENT_UNAVAILABLE;
    if (any) {
        result = s->event_id == UINT64_MAX ? COOP_EVENT_INVALID : COOP_EVENT_FULL;
        for (int i = 0; s->event_id != UINT64_MAX && i < COOP_EVENT_SLOTS; i++) {
            EventOut *e = &s->event_out[i];
            if (e->id) continue;
            memset(e->target, 0, sizeof e->target);
            for (int id = 1; id <= COOP_MAX_MEMBERS; id++) e->target[id].session = recipients[id];
            e->id = ++s->event_id, e->kind = kind, e->len = (uint16_t)n;
            e->deadline = deadline;
            if (transfer) memcpy(e->transfer, transfer, 16); else memset(e->transfer, 0, 16);
            if (n) memcpy(e->bytes, bytes, n);
            if (kind == COOP_K_CHAT) {   // (what a line kept for a returning member needs: when it was queued, and whom it was for)
                e->queued_ms = s->event_now;
                memset(e->name, 0, sizeof e->name);
                for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
                    const CoopPeer *p = recipients[id] ? view_peer(s, id) : NULL;
                    if (p) copy_str(e->name[id], sizeof e->name[id], p->name);
                }
            }
            result = COOP_EVENT_QUEUED;
            break;
        }
    }
    return result;
}

static int enqueue_event(CoopSess *s, int member, uint8_t kind, const uint8_t transfer[16], uint64_t deadline, const void *bytes, size_t n) {
    if (!coop_event_kind(kind) || n > COOP_EVENT_MAX || (n && !bytes) || member < 0 ||
        (member > COOP_MAX_MEMBERS && member != COOP_DST_ALL)) return COOP_EVENT_INVALID;
    coop_lock(&s->lock);
    const int result = enqueue_event_locked(s, member, kind, transfer, deadline, bytes, n);
    coop_unlock(&s->lock);
    return result;
}

int coop_sess_send_event(CoopSess *s, int member, uint8_t kind, const void *bytes, size_t n) {
    if (save_kind(kind)) return COOP_EVENT_INVALID;
    return enqueue_event(s, member, kind, NULL, 0, bytes, n);
}
int coop_sess_send_save_event(CoopSess *s, int member, uint8_t kind, const uint8_t transfer[16], uint64_t deadline, const void *bytes, size_t n) {
    if (!save_kind(kind) || member < 1 || member > COOP_MAX_MEMBERS || !transfer || !deadline) return COOP_EVENT_INVALID;
    return enqueue_event(s, member, kind, transfer, deadline, bytes, n);
}
void coop_sess_cancel_save_events(CoopSess *s, const uint8_t transfer[16]) {
    if (!transfer) return;
    coop_lock(&s->lock);
    for (int i = 0; i < COOP_EVENT_SLOTS; i++) {
        EventOut *e = &s->event_out[i];
        if (e->id && save_kind(e->kind) && !memcmp(e->transfer, transfer, 16)) event_out_discard(s, e);
    }
    coop_unlock(&s->lock);
}

// The stepping thread also checks the live roster: a new roster may not have been published to callers yet.
static int event_peer(CoopSess *s, int id, uint64_t session, uint8_t kind, uint64_t *epoch) {
    const CoopMemberInfo *m = member_of(s, id);
    coop_lock(&s->lock);
    int ok = m && m->session == session && bound_locked(s, id, kind);
    if (ok) *epoch = save_kind(kind) ? s->download_epoch[id] : s->accepted_epoch[id];
    coop_unlock(&s->lock);
    return ok;
}

// Every actual partial discard advances the receipt epoch, regardless of what invalidated the binding. Keep the
// id as a monotonic floor and keep completed receipts: neither abandonment nor revocation can revive an old id.
static void event_discard(EventIn *e) {
    e->dirty = 0;
    if (e->id > e->high && e->parts) {
        e->parts = 0;
        if (e->epoch != UINT64_MAX) e->epoch++;
    }
}

static void event_binding(EventIn *e, uint64_t session, uint64_t consent_epoch) {
    if (e->session != session) {
        e->session = session, e->id = e->high = e->ack_at = e->epoch = 0;
        e->parts = e->dirty = 0;
    }
    if (e->consent_epoch != consent_epoch) {
        e->consent_epoch = consent_epoch;
        event_discard(e);
    }
}

static int event_receive(CoopSess *s, int from, uint64_t session, uint8_t kind, const uint8_t *bytes, size_t n, uint64_t now) {
    (void)now;
    uint64_t epoch;
    const CoopMemberInfo *peer = member_of(s, from);
    if (from < 1 || from > COOP_MAX_MEMBERS || !peer || peer->session != session) return 0;
    if (kind == COOP_K_EVENT_ACK) {
        CoopEventAck a;
        if (!coop_event_ack_parse(bytes, n, &a) || a.sender_session != s->session) return 0;
        coop_lock(&s->lock);
        for (int i = 0; i < COOP_EVENT_SLOTS; i++) {
            EventOut *e = &s->event_out[i];
            if (e->id != a.id || e->target[from].session != session) continue;
            if (!bound_locked(s, from, e->kind)) break;
            uint16_t full = coop_event_parts(e->len);
            EventTarget *t = &e->target[from];
            if ((a.parts & ~full) || a.epoch < t->ack_epoch) break;
            if (a.epoch > t->ack_epoch) {
                t->ack_epoch = a.epoch, t->acked = 0;
                t->sent = a.parts, t->next = 0;   // the receiver discarded the earlier assembly
            }
            t->acked |= a.parts;
            if (t->acked == full) t->session = 0;
            int any = 0;
            for (int id = 1; id <= COOP_MAX_MEMBERS; id++) any |= e->target[id].session != 0;
            if (!any) e->id = 0;
            break;
        }
        coop_unlock(&s->lock);
        return 1;
    }
    CoopEventPart p;
    if (!coop_event_part_parse(bytes, n, &p) || p.recipient_session != s->session) return 0;
    if (!event_peer(s, from, session, p.kind, &epoch)) return 0;
    coop_lock(&s->lock);
    EventHandler h = s->event_handler[p.kind];
    coop_unlock(&s->lock);
    if (!h.fn) return 0;   // No application handler: never claim delivery.
    EventIn *e = &s->event_in[from];
    event_binding(e, session, epoch);
    if (e->epoch == UINT64_MAX) return 0;   // no receipt epoch may wrap within this session
    if (p.id < e->id || p.id < e->high) return 0;
    if (e->id != p.id) {
        if (p.id <= e->high) return 0;
        // Every fragment is the sender's oldest live event for this recipient. A higher id therefore retires any
        // lower unfinished id: it was abandoned, not an out-of-order event still waiting to be delivered.
        event_discard(e);
        if (e->epoch == UINT64_MAX) return 0;
        e->id = p.id, e->len = p.total, e->kind = p.kind, e->parts = 0;
    }
    if (e->len != p.total || e->kind != p.kind) return 0;
    uint16_t bit = (uint16_t)(1u << p.part);
    if (!(e->parts & bit)) {
        size_t count = n - COOP_EVENT_HEAD;
        if (count) memcpy(e->bytes + (size_t)p.part * COOP_EVENT_PART, p.bytes, count);
        e->parts |= bit;
    }
    if (e->parts == coop_event_parts(e->len) && e->id > e->high) {
        e->high = e->id;   // commit before the callback; no repeated dispatch, even after envelope resync
        h.fn(from, session, e->id, e->bytes, e->len, h.user);
    }
    e->dirty = 1;   // ACKs coalesce, including a duplicate whose previous ACK was lost.
    return 1;
}

// The lines kept for returning members (chat_carry_push), s->lock held: one whose time is over is given up and counted; one whose member is back, under
// the same name and a session the consent owner has bound, is queued again for it as an event of its own (the new session knows nothing of the old one's
// ids), with the age it had; a full queue is tried again at the next step.
static void chat_carry_step(CoopSess *s, uint64_t now) {
    for (unsigned i = 0; i < s->n_chat_carry;) {
        ChatCarry *c = &s->chat_carry[i];
        if (!c->queued_ms) c->queued_ms = now;   // (queued before the first step of the session: the clock was not known yet)
        const CoopPeer *p = view_peer(s, c->id);
        int done = 0;
        if (event_age(now, c->queued_ms) >= CHAT_CARRY_MS) {
            s->n_event_given_up++, done = 1;
        } else if (p && p->session != c->session && !strcmp(p->name, c->name) && bound_locked(s, c->id, COOP_K_CHAT)) {
            const int r = enqueue_event_locked(s, c->id, COOP_K_CHAT, NULL, 0, c->bytes, c->len);
            if (r == COOP_EVENT_QUEUED) {
                for (int k = 0; k < COOP_EVENT_SLOTS; k++)
                    if (s->event_out[k].id == s->event_id) s->event_out[k].queued_ms = c->queued_ms;
                done = 1;
            } else if (r != COOP_EVENT_FULL) {
                s->n_event_given_up++, done = 1;
            }
        }
        if (done) {
            memmove(c, c + 1, sizeof *c * (s->n_chat_carry - i - 1));
            s->n_chat_carry--;
        } else {
            i++;
        }
    }
}

static void events_tick(CoopSess *s, uint64_t now) {
    if (s->state != COOP_JOINED) return;
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        EventIn *e = &s->event_in[id];
        if (!e->session) continue;
        uint64_t epoch;
        if (!event_peer(s, id, e->session, e->kind, &epoch)) {
            event_discard(e);
            continue;
        }
        event_binding(e, e->session, epoch);
        if (e->dirty && now >= e->ack_at) {
            uint8_t bytes[COOP_EVENT_ACK_SIZE];
            CoopEventAck a = {.sender_session = e->session, .id = e->id, .parts = e->parts, .epoch = e->epoch};
            size_t n = coop_event_ack_pack(bytes, sizeof bytes, &a);
            e->dirty = 0, e->ack_at = now + EVENT_ACK_MS;
            if (save_kind(e->kind)) {
                if (now < s->save_next_send) { e->dirty = 1; continue; }
                s->save_next_send = now + (2 * (n + 54) * 1000 + 12287) / 12288;
            }
            if (n) send_sealed(s, (uint8_t)id, COOP_K_EVENT_ACK, bytes, n);
            if (s->state != COOP_JOINED) return;
        }
    }
    // Drop departed recipients even when there is no send due. No new peer inherits queued events.
    coop_lock(&s->lock);
    s->event_now = now;
    for (int i = 0; i < COOP_EVENT_SLOTS; i++) {
        EventOut *e = &s->event_out[i];
        if (!e->id) continue;
        if (e->kind == COOP_K_CHAT && !e->queued_ms) e->queued_ms = now;   // (queued before the first step of the session: the clock was not known yet)
        if (e->deadline && now >= e->deadline) { event_out_discard(s, e); continue; }
        int any = 0;
        for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
            EventTarget *t = &e->target[id];
            const CoopMemberInfo *m = member_of(s, id);
            if (!m || m->session != t->session) event_retire(s, e, id, 1);   // (the member left, or is listed with another session)
            else if (!bound_locked(s, id, e->kind)) event_retire(s, e, id, 0);
            any |= t->session != 0;
        }
        if (!any) e->id = 0;
    }
    chat_carry_step(s, now);
    uint8_t bytes[COOP_EVENT_HEAD + COOP_EVENT_PART];
    size_t n = 0;
    int dst = 0;
    for (unsigned turn = 0; now >= s->event_next_send && turn < COOP_MAX_MEMBERS; turn++) {
        int id = (int)((s->event_turn + turn) % COOP_MAX_MEMBERS) + 1;
        EventOut *first = NULL;
        for (int i = 0; i < COOP_EVENT_SLOTS; i++) {
            EventOut *e = &s->event_out[i];
            if (e->id && e->target[id].session && (!first || e->id < first->id)) first = e;
        }
        if (!first) continue;
        if (save_kind(first->kind) && now < s->save_next_send) continue;
        EventTarget *t = &first->target[id];
        uint16_t full = coop_event_parts(first->len), missing = (uint16_t)(full & ~(t->sent | t->acked));
        if (!missing && now >= t->next) t->sent = t->acked, missing = (uint16_t)(full & ~t->acked);
        if (!missing) continue;
        uint8_t part = 0;
        while (!(missing & (1u << part))) part++;
        CoopEventPart p = {.recipient_session = t->session, .id = first->id, .total = first->len,
                           .kind = first->kind, .part = part, .bytes = first->bytes + (size_t)part * COOP_EVENT_PART};
        n = coop_event_part_pack(bytes, sizeof bytes, &p);
        if (n && (t->attempted & (1u << part))) s->n_event_retries++;
        if (n) t->attempted |= (uint16_t)(1u << part);
        if (save_kind(first->kind)) s->save_next_send = now + (2 * (n + 54) * 1000 + 12287) / 12288;
        t->sent |= (uint16_t)(1u << part);
        if ((t->sent | t->acked) == full) t->next = now + EVENT_RETRY_MS;
        dst = id, s->event_turn = (unsigned)id, s->event_next_send = now + EVENT_SEND_MS;
        break;
    }
    coop_unlock(&s->lock);
    if (n) send_sealed(s, (uint8_t)dst, COOP_K_EVENT, bytes, n);
}

// The roster the relay sent replaces ours; the log tells who came, went, changed name or went away. 1 when this
// player's own line lists another session than its own: someone took its place at the relay (a CONNECT with its
// token, seen on the way), and the session joins again to take it back (roster_rejoin).
static int apply_roster(CoopSess *s, const CoopRoster *r) {
    int taken = 0, changed = s->roster.n != r->n;
    for (int i = 0; i < r->n; i++) {
        const CoopMemberInfo *m = &r->m[i], *old = member_of(s, m->id);
        if (!old || old->session != m->session || old->flags != m->flags ||
            strcmp(old->name, m->name) || s->roster.m[i].id != m->id) changed = 1;
        if (m->id == s->self) {   // the relay's maker mark is not taken for this session's own creation (on_joined)
            taken = m->session != s->session;
            continue;
        }
        if (!old) say(s, "%s (member %u) joined the room", m->name, m->id);
        else if (strcmp(old->name, m->name)) say(s, "member %u is now %s", m->id, m->name);
        else if ((old->flags ^ m->flags) & COOP_FLAG_AWAY)
            say(s, "%s (member %u) %s", m->name, m->id, m->flags & COOP_FLAG_AWAY ? "is away" : "is back");
        // a new member, or a new session of it: nothing heard from it yet. Its replay window stays: a window belongs to
        // one session (window_check takes another session as new), so the same session, listed again after this player
        // joined again, keeps refusing what it already delivered
        if (!old || old->session != m->session) {
            coop_lock(&s->lock);
            s->heard_at[m->id] = 0;
            coop_unlock(&s->lock);
            s->build_at = 0, s->build_sent = 0;   // (the game it comes back with may be another build, and has not heard this game's number)
        }
    }
    for (int j = 0; j < s->roster.n; j++) {
        int id = s->roster.m[j].id, found = 0;
        for (int i = 0; i < r->n; i++) found |= r->m[i].id == id;
        if (found) continue;
        say(s, "%s (member %u) left the room", s->roster.m[j].name, id);
        coop_lock(&s->lock);
        s->heard_at[id] = 0;
        coop_unlock(&s->lock);
        build_forget(s, id);
    }
    // A repeated heartbeat is not a new view: publishing it would expose a new version before the
    // consent hook has consumed it, briefly revoking an otherwise unchanged native context.
    if (changed) {
        s->roster = *r, s->dirty = 1;
        for (int i = 0; i < r->n; i++)   // (a member whose session changed is judged by nothing until a message of that session says it)
            if (r->m[i].id != s->self) build_judge(s, r->m[i].id, coop_now_ms());
    }
    return taken;
}

// ---- receiving

// 1 when counter of session is new in the window, 0 when it was taken before, -1 when it is too old to tell (64 or more
// below the highest); nothing changes (commit after the message opened).
static int window_check(const Window *w, uint64_t session, uint32_t counter) {
    if (!w->valid || w->session != session) return 1;
    int32_t d = (int32_t)(counter - w->high);
    if (d > 0) return 1;
    if (d <= -64) return -1;
    return !(w->bits >> (unsigned)-d & 1);
}

// direct: the copy came over a pair, not through the relay
static void window_commit(Window *w, uint64_t session, uint32_t counter, int direct) {
    if (!w->valid || w->session != session) {
        *w = (Window){.session = session, .high = counter, .bits = 1, .direct = direct ? 1 : 0, .valid = 1};
        return;
    }
    int32_t d = (int32_t)(counter - w->high);
    if (d > 0) {
        w->bits = d >= 64 ? 1 : w->bits << d | 1;
        w->direct = d >= 64 ? (direct ? 1 : 0) : w->direct << d | (direct ? 1u : 0u);
        w->second = d >= 64 ? 0 : w->second << d;
        w->high = counter;
        w->low_n = 0;
    } else {
        w->bits |= 1ull << (unsigned)-d;
        if (direct) w->direct |= 1ull << (unsigned)-d;
    }
}

// Of a counter the window has taken (window_check said 0): whether its first copy came over a pair, and whether a copy by the other
// route has been counted (window_second_counted)
static int window_first_direct(const Window *w, uint32_t counter) { return (int)(w->direct >> (unsigned)-(int32_t)(counter - w->high) & 1); }
static int window_second_seen(const Window *w, uint32_t counter) { return (int)(w->second >> (unsigned)-(int32_t)(counter - w->high) & 1); }
static void window_second_counted(Window *w, uint32_t counter) { w->second |= 1ull << (unsigned)-(int32_t)(counter - w->high); }

// A message that opened with the room's message key but is too old for the window. That key is the whole room's, so
// whoever holds it can seal one message in a member's name with a counter far ahead and leave every later message of
// that member below the window for the rest of its session. The sender's own next messages then keep arriving below
// it, each later than the one before: at the WINDOW_AGAIN-th in a row the window starts again from it, which takes this
// one. One that is not later than the last starts the row again (a copy of one counts once, and one sealed above the
// sender's own cannot hold the row there). The window forgets what it took: recorded messages of the session above the
// new start, and its last 64, can then be taken again (coop.h says what a handler does about it). 1 when the window
// started again.
static int window_below(Window *w, uint32_t counter, int direct) {
    if (w->low_n && (int32_t)(counter - w->low) <= 0) w->low_n = 0;
    w->low = counter;
    if (++w->low_n < WINDOW_AGAIN) return 0;
    *w = (Window){.session = w->session, .high = counter, .bits = 1, .direct = direct ? 1 : 0, .valid = 1};
    return 1;
}

// The answers to a CONNECT: the attempt's nonce and the locator's tag.
static int answer_ok(CoopSess *s, const uint8_t *d, size_t n, uint64_t nonce) {
    if (nonce != s->nonce || !coop_dgram_verify(d, n, s->locator)) {
        s->n_bad_tag++, bump(&s->n_lost);
        return 0;
    }
    return 1;
}

// The on_* handlers return 1 for a datagram that passed its checks and made sense: only those show the relay is there.
static int on_challenge(CoopSess *s, const uint8_t *d, size_t n, const CoopHdr *h, const uint8_t *p, uint64_t now) {
    uint64_t nonce;
    uint8_t cookie[COOP_COOKIE_LEN];
    if ((s->state != COOP_CONNECTING && s->state != COOP_RECONNECTING) || !coop_challenge_parse(p, h->len, &nonce, cookie)) return 0;
    if (!answer_ok(s, d, n, nonce)) return 0;
    memcpy(s->cookie, cookie, COOP_COOKIE_LEN);
    s->have_cookie = 1;
    s->heard_relay = 1;
    if (!s->said_answer) {
        s->said_answer = 1;
        say(s, "the relay answered in %u ms", (unsigned)(now - s->last_connect_tx));
        TRACE(s, "the relay is at %s", s->relay_text);
    }
    send_connect(s, now);   // the CONNECT with the cookie, at once
    return 1;
}

static int on_joined(CoopSess *s, const uint8_t *d, size_t n, const CoopHdr *h, const uint8_t *p, uint64_t now) {
    if (s->state != COOP_CONNECTING && s->state != COOP_RECONNECTING) return 0;
    CoopJoined j;
    if (!coop_joined_parse(p, h->len, &j) || !h->room || j.member < 1 || j.member > COOP_MAX_MEMBERS || !roster_valid(&j.roster)) {
        s->n_malformed++, bump(&s->n_lost);
        return 0;
    }
    if (!answer_ok(s, d, n, j.nonce)) return 0;   // the room asked for (our locator), this attempt (our nonce)
    int rejoined = s->state == COOP_RECONNECTING;
    s->room = h->room;
    s->recovering = 0;
    s->self = j.member;
    memcpy(s->secret, s->want, sizeof s->secret);
    memcpy(s->token, j.token, COOP_COOKIE_LEN);
    s->have_token = 1;
    if (!rejoined) s->made_room = s->intent == COOP_INTENT_CREATE;   // this session's own creation, not the relay's mark
    s->room_session = s->session;
    apply_roster(s, &j.roster);   // after a rejoin: against the roster before it, so a member whose session is the same stays as it was
    s->roster_seq = h->seq;
    s->roster_at = now, s->own_taken = 0;
    s->last_rx = now;
    s->build_at = 0, s->build_sent = 0;
    s->next_ping = now + s->ping_ms;
    s->next_stats = now + s->stats_ms;
    char label[8];
    label_of(s->secret, label);
    if (rejoined) say(s, "rejoined room %s as member %u", label, s->self);
    else if (s->intent == COOP_INTENT_CREATE) say(s, "room %s created (member %u)", label, s->self);
    else say(s, "joined room %s as member %u", label, s->self);
    set_state(s, COOP_JOINED);
    set_status(s, "%s", "");
    s->dirty = 1;
    return 1;
}

// A session keeps asking for its room when the game was started with HOS_COOP_AUTO, and when the relay lost the room it was in.
static int keeps_room(const CoopSess *s) { return s->retry || s->recovering; }

// How long to wait before asking for a room that is not there again. A room the relay lost: its maker noticed the loss when this
// player did, give or take a keep-alive, so the first asks come soon (1, 2 and 4 times backoff_first_ms); every other wait is
// NO_ROOM_WAIT_MS.
static uint32_t no_room_wait(const CoopSess *s) {
    if (!s->recovering || s->no_room_asks >= NO_ROOM_QUICK) return NO_ROOM_WAIT_MS;
    const uint32_t wait = s->backoff_first_ms << s->no_room_asks;
    return wait < NO_ROOM_WAIT_MS ? wait : NO_ROOM_WAIT_MS;
}

static void refused(CoopSess *s, uint8_t reason, const char *text, uint64_t now) {   // text: the relay's words for the log, "" when it sent none
    char label[8];
    label_of(s->want, label);
    switch (reason) {
    case COOP_E_NO_ROOM:
        if (s->state == COOP_RECONNECTING) {   // the relay lost the room: a restart. Every session gets it back, the Co-op tab's as well as HOS_COOP_AUTO's
            say(s, "room %s is gone from the relay", label);
            s->recovering = 1, s->recover_at = now, s->no_room_asks = 0;
            if (s->made_room) {   // its own CREATE made the room: it makes it again under the same secret
                say(s, "creating room %s again", label);
                if (begin_episode(s, COOP_INTENT_CREATE, s->want, 0, now)) set_status(s, "the room was lost; creating it again");
            } else if (begin_episode(s, COOP_INTENT_JOIN, s->want, 0, now)) {
                set_status(s, "the room was lost; waiting for it");
            }
        } else if (keeps_room(s)) {   // not made yet, perhaps (or its maker is a moment behind, after a restart): wait and ask again
            s->heard_relay = 1;
            if (s->recovering) set_status(s, "the room was lost; waiting for it");
            else set_status(s, "room %s not found; waiting for it", label);
            if (s->burst_left || now >= s->next_tx) {   // the first answer of a burst ends it; a CONNECT sent twice is answered twice
                s->burst_left = 0;
                schedule_backoff(s, now);
                // the same attempt asked again costs the relay no join while the room is not there, but each ask is a burst of datagrams
                // from every player behind one address that waits: at most one every NO_ROOM_WAIT_MS, but for the first asks after a
                // restart, which come at 1, 2 and 4 times the first backoff
                const uint64_t at = now + no_room_wait(s);
                if ((s->recovering && s->no_room_asks < NO_ROOM_QUICK) || s->next_tx < at) s->next_tx = at;
                s->no_room_asks++;
            }
        } else {
            go_left_say(s, "no such room", "no such room: check its secret", 1);
        }
        break;
    case COOP_E_ROOM_FULL: go_left_say(s, "the room is full", "the room is full: ask its maker", 1); break;
    case COOP_E_PROTO:
        go_left_say(s, "update required: the relay speaks another protocol version", "relay and game versions differ: update one", 1);
        break;
    case COOP_E_RATE: {
        // the relay's reason is one of two limits: the network's joins (one every 3 s once its 20 are spent) or its open rooms (each
        // stays 10 minutes after its last player left, so a minute does not help); the player is told which
        const int rooms = text && !strncmp(text, "too many rooms", 14);
        if (keeps_room(s)) {   // a session that keeps its room waits until the network's joins are back (or a room closed), and stays
            if (s->next_tx < now + RATE_WAIT_MS) {
                say(s, rooms ? "the relay refused: too many rooms are open from this network; trying again in a minute"
                             : "the relay refused: too many joins from this network; trying again in a minute");
                s->next_tx = now + RATE_WAIT_MS;
            }
            s->heard_relay = 1, s->burst_left = 0;
            set_status(s, rooms ? "too many rooms are open from this network; trying again in a minute"
                                : "too many joins from this network; trying again in a minute");
        } else {
            go_left_say(s, rooms ? "too many rooms are open from this network; wait for one to close (10 minutes) or join one"
                                 : "too many joins from this network; try again in a minute",
                        rooms ? "too many rooms here: join one or wait 10 min" : "too many joins from here: try in a minute", 1);
        }
        break;
    }
    case COOP_E_ROOM_EXISTS:
        if (keeps_room(s) && s->intent == COOP_INTENT_CREATE) {
            // a session that keeps its room: someone made the room again first after the relay lost it, or it is open already.
            // Joining it keeps the player in the room they meant; the rules stay the ones the players accepted, since a game
            // takes them only signed by the maker it pinned (coop_state.h)
            say(s, "room %s is open already; joining it", label);
            if (begin_episode(s, COOP_INTENT_JOIN, s->want, 0, now)) set_status(s, "the room is open already; joining it");
        } else {
            go_left_say(s, "a room with this secret is already open on the relay: join it", "room already open on the relay: join it", 1);
        }
        break;
    case COOP_E_REMOVED: go_left_say(s, "the room's maker removed this player", "removed by the room's maker: ask them", 1); break;
    case COOP_E_SERVER_FULL: go_left_say(s, "the relay cannot take another room", "the relay is full: use another relay", 1); break;
    case COOP_E_SESSION_USED:
        if (keeps_room(s)) {   // someone sent this attempt's CONNECT first (seen on the way): a new attempt, a new session
            say(s, "the relay saw this session in the room before (a replay on the way?); trying again with a new one");
            int rejoin = s->state == COOP_RECONNECTING;
            if (begin_episode(s, s->intent, s->want, rejoin, now)) s->next_tx = now + NO_ROOM_WAIT_MS;
        } else {
            go_left_say(s, "the relay saw this session in the room before (a replay on the way?)", "relay saw this session before: join again", 1);
        }
        break;
    default: go_left_say(s, "the relay refused", "the relay refused: try again later", 1); break;
    }
}

static int on_error(CoopSess *s, const uint8_t *d, size_t n, const CoopHdr *h, const uint8_t *p, uint64_t now) {
    int connecting = s->state == COOP_CONNECTING || s->state == COOP_RECONNECTING;
    CoopError e;
    if (!coop_error_parse(p, h->len, &e)) {
        s->n_malformed++, bump(&s->n_lost);
        return 0;
    }
    // an answer to this attempt; in a room, only a removal (nonce 0, the room's tag). A removal in the room never
    // arrives (it carries nonce 0, never this attempt's), and must not be taken by accepting nonce 0: anyone who saw a
    // CONNECT can tag a datagram with its locator. The maker's removal shows as the member leaving the roster instead.
    if (connecting ? !answer_ok(s, d, n, e.nonce) : s->state != COOP_JOINED || e.reason != COOP_E_REMOVED || h->room != s->room ||
                                                        !answer_ok(s, d, n, 0))
        return 0;
    refused(s, e.reason, e.text, now);
    return 1;
}

// This player's own line lists another session: join again to take the place back, at most once per backoff_max_ms,
// so that rosters from someone on the path cannot use up the network's joins; a later one waits for its turn (timers).
static void roster_rejoin(CoopSess *s, uint64_t now) {
    if (s->roster_rejoin_at && now - s->roster_rejoin_at < s->backoff_max_ms) return;
    s->roster_rejoin_at = now ? now : 1;
    say(s, "the relay lists another session for this player; joining the room again");
    begin_episode(s, COOP_INTENT_JOIN, s->want, 1, now);
}

static int on_roster(CoopSess *s, const uint8_t *d, size_t n, const CoopHdr *h, const uint8_t *p, uint64_t now) {
    CoopRoster r;
    if (s->state != COOP_JOINED || h->room != s->room) return 0;
    if (!coop_dgram_verify(d, n, s->locator)) {
        s->n_bad_tag++, bump(&s->n_lost);
        return 0;
    }
    if (!coop_roster_parse(p, h->len, &r, NULL) || !roster_valid(&r)) {
        s->n_malformed++, bump(&s->n_lost);
        return 0;
    }
    // a later roster, up to ROSTER_AHEAD past the last one: anyone who saw a CONNECT can tag one, and a number far
    // ahead would make every roster of the relay after it look old. An older one arriving late is dropped, unless no
    // roster was taken for a while (the relay sends one every few seconds): then the last one's number was not the
    // relay's
    int32_t ahead = (int32_t)(h->seq - s->roster_seq);
    int stale = now - s->roster_at >= (uint64_t)s->silence_ms + ROSTER_STALE_MS;
    if ((ahead > 0 && ahead <= ROSTER_AHEAD) || (stale && ahead)) {
        s->roster_seq = h->seq, s->roster_at = now;
        s->own_taken = apply_roster(s, &r);
        if (s->own_taken) roster_rejoin(s, now);
    }
    return 1;
}

static int on_pong(CoopSess *s, const uint8_t *d, size_t n, const CoopHdr *h, const uint8_t *p, uint64_t now) {
    uint32_t token;
    if (s->state != COOP_JOINED || h->room != s->room || !coop_u32_parse(p, h->len, &token)) return 0;
    if (!coop_dgram_verify(d, n, s->locator)) {
        s->n_bad_tag++, bump(&s->n_lost);
        return 0;
    }
    uint32_t rtt = (uint32_t)now - token;
    if (rtt <= 60000) {   // a token of ours
        coop_lock(&s->lock);
        s->view.ping_ms = rtt ? rtt : 1;
        coop_unlock(&s->lock);
    }
    return 1;
}

static int on_data(CoopSess *s, const uint8_t *d, size_t n, const CoopHdr *h, const uint8_t *p, uint64_t now, int via_direct) {
    (void)d, (void)n;
    if (s->state != COOP_JOINED || h->room != s->room) return 0;
    const CoopMemberInfo *m = h->src != s->self ? member_of(s, h->src) : NULL;
    uint64_t session;
    uint32_t counter;
    if (!m || (h->dst != COOP_DST_ALL && h->dst != s->self)) {
        s->n_sender++, bump(&s->n_lost);
        SAY_LIMITED(s, L_SENDER, now, "a message from member %u to %u was thrown away: not a member the roster names", h->src, h->dst);
        return 0;
    }
    if (!coop_envelope_peek(p, h->len, &session, &counter)) {
        s->n_malformed++, bump(&s->n_lost);
        return 0;
    }
    uint8_t kind, bytes[COOP_MAX_PAYLOAD];
    size_t nb;
    int fresh = session == m->session ? window_check(&s->rw[h->src], session, counter) : 0;
    if (!fresh) {   // an earlier session's, or seen
        // A copy that came by the other route than the first one (a pair's and the relay's, sent both ways while the pair is suspect)
        // is not a replay, the first time: it counts for the pair, and, since it opened with the room's key, it is a datagram of the
        // member's and taken (a forged one is not: a datagram the relay's address or a pair seems to send must open, or it does
        // not keep the relay or the pair alive). Another copy by either route is one, as before.
        Window *w = &s->rw[h->src];
        if (session == m->session && s->paths && window_first_direct(w, counter) != via_direct && !window_second_seen(w, counter) &&
            coop_open(p, h->len, s->msg_key, h->src, h->dst, &kind, bytes, sizeof bytes, &nb) && s->path_ops->duplicate(s->paths, h->src)) {
            window_second_counted(w, counter);
            return 1;
        }
        s->n_dup++, bump(&s->n_lost);
        SAY_LIMITED(s, L_REPLAY, now, "a message of member %u that is not of its present session, or seen before, was thrown away", h->src);
        return 0;
    }
    if (!coop_open(p, h->len, s->msg_key, h->src, h->dst, &kind, bytes, sizeof bytes, &nb)) {
        s->n_bad_tag++, bump(&s->n_lost);
        SAY_LIMITED(s, L_TAG, now, "a message that does not open with the room's key was thrown away");
        return 0;
    }
    if (fresh < 0 && !window_below(&s->rw[h->src], counter, via_direct)) {
        s->n_dup++, bump(&s->n_lost);
        SAY_LIMITED(s, L_REPLAY, now, "a message of member %u older than its last 64 was thrown away", h->src);
        return 0;
    }
    if (fresh > 0) window_commit(&s->rw[h->src], session, counter, via_direct);
    coop_lock(&s->lock);
    s->heard_at[h->src] = now;
    coop_unlock(&s->lock);
    TRACE(s, "rx message kind %u from member %u, %u bytes", kind, h->src, (unsigned)nb);
    if (!s->gate_off) {   // the co-op version gate: BUILD is the session's; a member refused for its version reaches no layer
        PeerBuild *pb = &s->peer_build[h->src];
        if (pb->session != m->session) build_forget(s, h->src), pb->session = m->session;   // (the first message of another session starts the record again)
        if (!pb->first_heard) pb->first_heard = now;
        if (kind == COOP_K_BUILD) {
            build_receive(s, h->src, bytes, nb, now);
            return 1;
        }
        if (gate_kind(kind) && !gate_open(s, h->src)) {   // (until the member's number matches, and while it does not: nothing of it reaches a layer)
            bump(&s->n_lost);
            return 0;
        }
    }
    if (kind == COOP_K_PATH)   // the path layer's, never a handler's; taken and ignored when coop_direct is off
        return h->dst == s->self && (!s->paths || s->path_ops->message(s->paths, h->src, via_direct, bytes, nb, now));
    if (kind == COOP_K_EVENT || kind == COOP_K_EVENT_ACK)
        return h->dst == s->self && event_receive(s, h->src, session, kind, bytes, nb, now);
    CoopMsgFn fn = __atomic_load_n(&s->msg[kind].fn, __ATOMIC_ACQUIRE);
    if (fn) fn(h->src, bytes, nb, s->msg[kind].user);
    return 1;
}

static void handle_datagram(CoopSess *s, size_t n, const CoopAddr *from, uint64_t now) {
    if (s->drop_pct && rnd(s) % 100 < s->drop_pct) {
        s->n_test_drop++;
        return;
    }
    CoopHdr h;
    const uint8_t *p;
    if (!coop_dgram_parse(s->rx, n, &h, &p)) {
        s->n_malformed++, bump(&s->n_lost);
        SAY_LIMITED(s, L_MALFORMED, now, "a datagram that is not a co-op datagram was thrown away");
        return;
    }
    if (!s->relay_known || !coop_addr_eq(from, &s->relay)) {   // only the relay talks to us
        s->n_sender++, bump(&s->n_lost);
        SAY_LIMITED(s, L_SENDER, now, "a datagram from an address that is not the relay was thrown away");
        return;
    }
    if (h.ver != COOP_PROTO) {
        // a relay of another version answers a CONNECT with an untagged ERROR it cannot word in our format: taken only
        // as the first answer of an attempt, so a stray one does not end a session
        if (h.type == COOP_T_ERROR && coop_dgram_tag_zero(s->rx) && !s->heard_relay &&
            (s->state == COOP_CONNECTING || s->state == COOP_RECONNECTING)) {
            bump(&s->n_rx);
            refused(s, COOP_E_PROTO, "", now);
        }
        return;
    }
    TRACE(s, "rx %s, %u bytes", type_name(h.type), (unsigned)n);
    int ok = 0;
    switch (h.type) {
    case COOP_T_CHALLENGE: ok = on_challenge(s, s->rx, n, &h, p, now); break;
    case COOP_T_JOINED: ok = on_joined(s, s->rx, n, &h, p, now); break;
    case COOP_T_ERROR: ok = on_error(s, s->rx, n, &h, p, now); break;
    case COOP_T_ROSTER: ok = on_roster(s, s->rx, n, &h, p, now); break;
    case COOP_T_PONG: ok = on_pong(s, s->rx, n, &h, p, now); break;
    case COOP_T_DATA: ok = on_data(s, s->rx, n, &h, p, now, 0); break;
    default: break;
    }
    if (ok) {
        bump(&s->n_rx);
        s->bytes_rx += n;
        s->last_rx = now;   // a datagram the relay made: it is there
    }
}

// ---- direct paths (coop_path.h)
//
// The path layer has everything it does done here, on this thread: what this player accepted, a sealed message to send (through
// the relay, or over the pair it found), a datagram that arrived over a pair, a line for the log. The game's own messages take
// a pair only with coop_direct=on, and only through send_sealed (above), which asks the path layer where each goes.

// The settings the path layer is made from, the same: nothing else restarts the pairs.
static int same_public_stun(const CoopPathParams *a, const CoopPathParams *b) {
    if (a->n_public_stun != b->n_public_stun || a->resolve != b->resolve || a->stun_ms != b->stun_ms) return 0;
    for (unsigned i = 0; i < a->n_public_stun && i < COOP_PATH_PUBLIC_STUN_MAX; i++)
        if (strcmp(a->public_stun[i].host, b->public_stun[i].host) || a->public_stun[i].port != b->public_stun[i].port) return 0;
    return 1;
}
static int path_params_same(const CoopPathParams *a, const CoopPathParams *b) {
    return a->mode == b->mode && a->ice == b->ice && a->cfg.port_first == b->cfg.port_first && a->cfg.port_count == b->cfg.port_count &&
           a->no_lan == b->no_lan && a->loopback == b->loopback && a->drop_pct == b->drop_pct && a->hello_ms == b->hello_ms &&
           a->cand_ms == b->cand_ms && a->give_up_ms == b->give_up_ms && a->suspect_ms == b->suspect_ms && a->silence_ms == b->silence_ms &&
           a->probe_ms == b->probe_ms && a->wait_ms == b->wait_ms && a->healthy_ms == b->healthy_ms && same_public_stun(a, b);
}

// 1 and the member's session when this player accepted that member (the gameplay acceptance, never the presentation-only
// binding: a direct path shows this PC's addresses to the member), the roster lists it and it is not away. Asked again at
// every send, against the live roster. held: the caller already holds s->lock (a pose's final check and its send are one step).
static int path_accepted(CoopSess *s, int member, uint64_t *session, int held) {
    const CoopMemberInfo *m = member >= 1 && member <= COOP_MAX_MEMBERS && member != s->self ? member_of(s, member) : NULL;
    if (!m || s->state != COOP_JOINED || (m->flags & COOP_FLAG_AWAY) || !gate_open(s, member)) return 0;
    if (!held) coop_lock(&s->lock);
    const int ok = s->accepted_self == s->room_session && s->accepted[member] && s->accepted[member] == m->session;
    if (!held) coop_unlock(&s->lock);
    if (ok) *session = m->session;
    return ok;
}
static int path_consent(void *user, int member, uint64_t *session) { return path_accepted(user, member, session, 0); }

static int path_send(void *user, int member, int direct, const uint8_t *msg, size_t n) {
    CoopSess *s = user;
    uint64_t session;
    // (never the counter's last: running out ends the session, which would take the path layer away from under its own call)
    if (s->state != COOP_JOINED || !s->sock || !s->relay_known || s->out_counter >= UINT32_MAX - 1 || !path_consent(s, member, &session)) return 0;
    uint8_t payload[COOP_MAX_PAYLOAD];
    const size_t k = coop_seal(payload, sizeof payload, s->msg_key, (uint8_t)s->self, (uint8_t)member, s->session, ++s->out_counter, COOP_K_PATH, msg, n);
    if (!k) return 0;
    if (!direct) {
        send_room(s, COOP_T_DATA, (uint8_t)member, payload, k);
        return 1;
    }
    uint8_t d[COOP_MAX_DGRAM];
    const size_t dn = pack_data(s, (uint8_t)member, payload, k, d);
    const int sent = dn && s->path_ops->send_direct(s->paths, member, d, dn);
    if (sent) {
        s->pair_tx += dn;
        TRACE(s, "tx PATH to %u, %u bytes (direct path)", (unsigned)member, (unsigned)dn);
    }
    return sent;
}

// A datagram that came over member's pair: the checks of one from the relay (tag, room, the roster's member and session, the
// window, the message key) and, since nothing but that member may use its pair, that it is that member's message to this
// player. It is not the relay's: neither the relay's liveness (last_rx) nor its counters (n_rx).
static int path_deliver(void *user, int member, const uint8_t *d, size_t n) {
    CoopSess *s = user;
    const uint64_t now = coop_now_ms();
    CoopHdr h;
    const uint8_t *p;
    if (s->state != COOP_JOINED) return 0;
    if (!coop_dgram_parse(d, n, &h, &p)) {
        s->n_malformed++, bump(&s->n_lost);
        SAY_LIMITED(s, L_MALFORMED, now, "a datagram that is not a co-op datagram was thrown away");
        return 0;
    }
    if (h.ver != COOP_PROTO || h.type != COOP_T_DATA || h.room != s->room || h.src != member || h.dst != s->self) {
        s->n_sender++, bump(&s->n_lost);
        SAY_LIMITED(s, L_SENDER, now, "a datagram over a direct path that is not a message of its member to this player was thrown away");
        return 0;
    }
    if (!coop_dgram_verify(d, n, s->locator)) {
        s->n_bad_tag++, bump(&s->n_lost);
        return 0;
    }
    TRACE(s, "rx DATA, %u bytes (direct path)", (unsigned)n);
    const int ok = on_data(s, d, n, &h, p, now, 1);
    if (ok) s->pair_rx += n;
    return ok;
}

static void path_log(void *user, const char *line) { say(user, "%s", line); }

// Whether text names a port: "host:port" or "[v6]:port", not a bare IPv6 address or a name.
static int has_port(const char *text) {
    const char *close = strchr(text, ']'), *colon = strrchr(text, ':');
    if (*text == '[') return close && close[1] == ':';
    return colon && colon == strchr(text, ':');
}

// What every agent is given of the STUN server: coop_stun's (port 3478 when it names none) or, with none, the relay's own address
// and port (scripts/coop_relay.py answers STUN on it). Both numeric: the agents never look a name up.
static void paths_cfg(CoopSess *s, CoopIceCfg *cfg) {
    cfg->stun_host[0] = 0, cfg->stun_port = 0;
    CoopAddr a;
    if (s->stun[0]) {
        char host[sizeof cfg->stun_host];
        uint16_t port = 0;
        if (!coop_server_parse(s->stun, host, sizeof host, &port) || !coop_net_resolve(host, has_port(s->stun) ? port : 3478, &a)) {
            say(s, "direct paths: the STUN server of coop_stun could not be found; only this PC's own addresses are offered");
            return;
        }
    } else if (s->relay_known) {
        a = s->relay;
    } else {
        return;
    }
    coop_addr_host(&a, cfg->stun_host, sizeof cfg->stun_host);
    cfg->stun_port = a.port;
}

static const char *path_state_name(int state) {
    static const char *const names[] = {"relay", "gathering", "checking", "direct", "waiting", "suspect"};
    return state >= 0 && state < (int)(sizeof names / sizeof *names) ? names[state] : "?";
}

// The path state of each member for the stats line: "; paths: member 2 direct (sent 812, taken 790, duplicates 14, thrown away 0), member 3 relay";
// empty with no path layer. activity: what the pairs counted so far, so that a minute of nothing but direct traffic still prints the line.
static void path_stats(const CoopSess *s, char *out, size_t cap, uint64_t *activity) {
    size_t n = 0;
    out[0] = 0, *activity = 0;
    if (!s->paths || !s->path_pub_valid) return;
    for (int i = 0; i < s->roster.n && n + 1 < cap; i++) {
        const int id = s->roster.m[i].id;
        if (id == s->self || id < 1 || id > COOP_MAX_MEMBERS) continue;
        const CoopPathInfo *p = &s->path_pub[id];
        *activity += (uint64_t)p->tx_direct + p->rx_direct + p->path_dups + p->limited;
        const char *lead = n ? "," : "; paths:";
        int k;
        if (p->state == COOP_PATH_RELAY && !p->tx_direct && !p->rx_direct && !p->failures)
            k = snprintf(out + n, cap - n, "%s member %d relay", lead, id);
        else if (p->failures)
            k = snprintf(out + n, cap - n, "%s member %d %s (sent %u, taken %u, duplicates %u, thrown away %u, failed %u)", lead, id, path_state_name(p->state),
                         p->tx_direct, p->rx_direct, p->path_dups, p->limited, p->failures);
        else
            k = snprintf(out + n, cap - n, "%s member %d %s (sent %u, taken %u, duplicates %u, thrown away %u)", lead, id, path_state_name(p->state),
                         p->tx_direct, p->rx_direct, p->path_dups, p->limited);
        if (k < 0 || (size_t)k >= cap - n) break;
        n += (size_t)k;
    }
}

static void paths_stop(CoopSess *s) {
    if (!s->paths) return;
    s->path_ops->destroy(s->paths);   // closes every agent
    s->paths = NULL;
    coop_lock(&s->lock);
    s->path_pub_valid = 0;
    memset(s->path_pub, 0, sizeof s->path_pub);
    coop_unlock(&s->lock);
}

// Once per step: the path layer exists exactly while this session is in a room with coop_direct on and a backend linked, and
// runs its timers; what it shows (coop_sess_path_info) is copied under the lock.
static void paths_sync(CoopSess *s, uint64_t now) {
    if (s->state != COOP_JOINED || s->path_params.mode == COOP_DIRECT_OFF) {
        paths_stop(s);
        return;
    }
    if (!s->paths) {
        if (s->paths_said) return;
        s->paths_said = 1;   // (said once for these settings, made or not)
        if (!s->path_ops || !s->path_params.ice) {
            say(s, "direct paths are not available in this build");
            return;
        }
        CoopPathParams p = s->path_params;
        paths_cfg(s, &p.cfg);
        const CoopPathHost host = {.user = s, .consent = path_consent, .send = path_send, .deliver = path_deliver, .log = path_log};
        s->paths = s->path_ops->create(&p, &host);
        if (!s->paths) {
            say(s, "direct paths could not start");
            return;
        }
        s->paths_said = 0;   // (made: said again when it ends and starts anew)
        s->path_ops->start(s->paths, s->self, s->session, s->host_relay != NULL);
        if (s->path_params.mode == COOP_DIRECT_ON)
            say(s, "direct paths: on; a message goes over a direct path to a member once one is proven, and through the relay otherwise");
        else
            say(s, "direct paths: probing; every message of the game still goes through the relay");
    }
    s->path_ops->step(s->paths, now);
    CoopPathInfo info[COOP_MAX_MEMBERS + 1];
    memset(info, 0, sizeof info);
    for (int m = 1; m <= COOP_MAX_MEMBERS; m++) s->path_ops->info(s->paths, m, &info[m]);
    coop_lock(&s->lock);
    memcpy(s->path_pub, info, sizeof info);
    s->path_pub_valid = 1;
    coop_unlock(&s->lock);
}

// ---- the router's mapping of the direct paths' port

// With coop_portmap on (the options file or HOS_COOP_PORTMAP, the switch of the relay's mapping: coop_portmap.h) and a pair being looked
// for, the router is asked for a UDP mapping of the one port the agents are bound to: with the first agent, once it has reported its
// port (the first host candidate), kept while any agent is open, asked removed with the last, and asked again for the port the next agents
// are bound to. A public answer is handed to the path layer, which offers it to the members this player accepted as one more candidate;
// nothing is logged with an address in it. A game that hosts the relay opens no agent, and its relay's port has a mapping of its own:
// the two are never both. This thread asks and steps, and never waits: a removal is stepped until the gateway answers or 100 ms are over.
static void portmap_release(CoopSess *s, uint64_t now) {
    if (s->map_old) {   // (a second removal inside the first's 100 ms: the first is waited for, at most that long)
        coop_portmap_finish(s->map_old);
        coop_portmap_free(s->map_old);
        s->map_old = NULL;
    }
    if (!s->map) return;
    coop_portmap_release(s->map, now);
    s->map_old = s->map, s->map = NULL;
}

static void portmap_sync(CoopSess *s, uint64_t now) {
    const uint16_t port = s->paths && !s->host_relay ? s->path_ops->local_port(s->paths) : 0;
    if (port != s->map_port) {   // the first agent's socket, or its end, or another port of the range
        if (s->map) portmap_release(s, now);   // (nothing of this game's own to remove: a removal still in flight is not waited for)
        s->map_port = port;
        s->map = port ? coop_portmap_new_direct(port) : NULL;   // (NULL with the switch off: nothing allocated, no route read, nothing sent)
    }
    if (s->map_old) {
        coop_portmap_step(s->map_old, now);
        if (coop_portmap_done(s->map_old)) {
            coop_portmap_free(s->map_old);
            s->map_old = NULL;
        }
    }
    uint8_t ip[4] = {0};
    uint16_t external = 0;
    if (s->map) {
        coop_portmap_step(s->map, now);
        if (!coop_portmap_external(s->map, ip, &external)) external = 0, memset(ip, 0, sizeof ip);
    }
    if (!s->paths) {   // (a path layer made again knows nothing of what the last was given)
        s->map_offered_port = 0, memset(s->map_offered_ip, 0, sizeof s->map_offered_ip);
    } else if (external != s->map_offered_port || memcmp(ip, s->map_offered_ip, sizeof ip)) {
        s->path_ops->offer(s->paths, s->map_port, external ? ip : NULL, external);
        s->map_offered_port = external, memcpy(s->map_offered_ip, ip, sizeof ip);
    }
}

// The session ends: what is mapped is asked removed and waited for, at most 100 ms each (the stop of the relay's mapping does the same).
static void portmap_end(CoopSess *s) {
    coop_portmap_finish(s->map_old);
    coop_portmap_free(s->map_old);
    s->map_old = NULL;
    coop_portmap_finish(s->map);
    coop_portmap_free(s->map);
    s->map = NULL, s->map_port = 0;
}

int coop_sess_path_info(CoopSess *s, int member, CoopPathInfo *out) {
    if (member < 1 || member > COOP_MAX_MEMBERS) return 0;
    coop_lock(&s->lock);
    const int ok = s->path_pub_valid;
    if (ok) *out = s->path_pub[member];
    coop_unlock(&s->lock);
    return ok;
}

// ---- the outbox

static void flush_outbox(CoopSess *s) {
    for (int i = 0; i < OUT_SLOTS; i++) {
        OutMsg m;
        coop_lock(&s->lock);
        if (s->out_head == s->out_tail) {
            coop_unlock(&s->lock);
            return;
        }
        OutMsg *slot = &s->out[s->out_tail];
        if (slot->kind == COOP_K_POS) {
            const int exhausted = s->out_counter == UINT32_MAX;
            // Serialize the final check and UDP send with revocation. Reacceptance cannot revive an old pose.
            if (!exhausted && (accepted_locked(s, slot->dst) || presence_locked(s, slot->dst)) &&
                slot->pos_self == s->view.session && slot->pos_epoch == s->accepted_epoch[slot->dst] &&
                slot->pos_session == (presence_locked(s, slot->dst) ? s->presence[slot->dst] : s->accepted[slot->dst]))
                send_sealed_x(s, slot->dst, slot->kind, slot->data, slot->len, 1);
            s->out_tail = (s->out_tail + 1) % OUT_SLOTS;
            coop_unlock(&s->lock);
            if (exhausted) go_left(s, "encrypted message counter exhausted; join the room again", 1);
            continue;
        }
        m.dst = slot->dst, m.kind = slot->kind, m.len = slot->len;
        memcpy(m.data, slot->data, slot->len);
        s->out_tail = (s->out_tail + 1) % OUT_SLOTS;
        coop_unlock(&s->lock);
        if (s->state == COOP_JOINED) send_sealed(s, m.dst, m.kind, m.data, m.len);   // anywhere else it is dropped
    }
}

int coop_sess_send(CoopSess *s, int member, uint8_t kind, const void *bytes, size_t n) {
    if (kind == COOP_K_EVENT || kind == COOP_K_EVENT_ACK || kind == COOP_K_PATH || kind == COOP_K_BUILD ||
        !__atomic_load_n(&s->pub_joined, __ATOMIC_ACQUIRE) || n > COOP_SEND_MESSAGE || member < 0 ||
        (member > COOP_MAX_MEMBERS && member != COOP_DST_ALL))
        return 0;
    coop_lock(&s->lock);
    if (kind == COOP_K_POS) {
        unsigned recipients = 0, count = 0;
        for (int id = 1; id <= COOP_MAX_MEMBERS; id++)
            if ((!member || member == COOP_DST_ALL || member == id) && (accepted_locked(s, id) || presence_locked(s, id)))
                recipients |= 1u << id, count++;
        const unsigned free_slots = (s->out_tail + OUT_SLOTS - s->out_head - 1) % OUT_SLOTS;
        if (!count || count > free_slots) {
            coop_unlock(&s->lock);
            if (count) __atomic_add_fetch(&s->n_outbox_full, 1, __ATOMIC_RELAXED);
            return 0;
        }
        for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
            if (!(recipients & (1u << id))) continue;
            OutMsg *slot = &s->out[s->out_head];
            slot->dst = (uint8_t)id, slot->kind = kind, slot->len = (uint16_t)n;
            slot->pos_self = s->view.session;
            slot->pos_session = presence_locked(s, id) ? s->presence[id] : s->accepted[id];
            slot->pos_epoch = s->accepted_epoch[id];
            if (n) memcpy(slot->data, bytes, n);
            s->out_head = (s->out_head + 1) % OUT_SLOTS;
        }
        coop_unlock(&s->lock);
        return 1;
    }
    unsigned next = (s->out_head + 1) % OUT_SLOTS;
    if (next == s->out_tail) {
        coop_unlock(&s->lock);
        __atomic_add_fetch(&s->n_outbox_full, 1, __ATOMIC_RELAXED);
        return 0;
    }
    OutMsg *slot = &s->out[s->out_head];
    slot->dst = member ? (uint8_t)member : COOP_DST_ALL;
    slot->kind = kind;
    slot->len = (uint16_t)n;
    if (n) memcpy(slot->data, bytes, n);
    s->out_head = next;
    coop_unlock(&s->lock);
    return 1;
}

// ---- commands and settings

// The settings coop_sess_configure queued, on the stepping thread.
static void apply_settings(CoopSess *s, uint64_t now) {
    coop_lock(&s->lock);
    if (!s->cfg_pending) {
        coop_unlock(&s->lock);
        return;
    }
    s->cfg_pending = 0;
    char server[sizeof s->server], name[sizeof s->name], why[sizeof s->pending.why];
    copy_str(server, sizeof server, s->pending.server);
    copy_str(name, sizeof name, s->pending.name);
    copy_str(why, sizeof why, s->pending.why);
    s->client_id = s->pending.client_id;
    s->local_port = s->pending.local_port;
    s->drop_pct = s->pending.drop_pct;
    s->retry = s->pending.retry;
    const CoopPathOps *path_ops = s->pending.path_ops;
    const CoopPathParams path = s->pending.path;
    char stun[sizeof s->stun];
    copy_str(stun, sizeof stun, s->pending.stun);
    int on = s->pending.on;
    coop_unlock(&s->lock);
    if (path_ops != s->path_ops || strcmp(stun, s->stun) || !path_params_same(&path, &s->path_params)) {
        paths_stop(s);   // (the next step makes them again under the new settings)
        s->path_ops = path_ops, s->path_params = path, s->paths_said = 0;
        copy_str(s->stun, sizeof s->stun, stun);
    }
    if (strcmp(server, s->server)) {
        copy_str(s->server, sizeof s->server, server);
        s->relay_known = 0;
        s->host[0] = 0;
        if (s->server[0] && !coop_server_parse(s->server, s->host, sizeof s->host, &s->port))
            say(s, "the coop_server setting is not host or host:port");
        if (s->state == COOP_JOINED || s->state == COOP_RECONNECTING) {
            say_goodbye(s);
            go_left(s, "the server changed", 1);
        } else if (s->state == COOP_CONNECTING) {
            go_left(s, "the server changed", 0);
        }
    }
    if (strcmp(name, s->name)) {
        copy_str(s->name, sizeof s->name, name);
        s->dirty = 1;   // (the view shows the name in use, in a room or not)
        if (s->state == COOP_JOINED) s->rename_at = now + RENAME_MS;   // joins again once the typing has stopped
    }
    if (on && s->state == COOP_OFF) {
        set_state(s, COOP_LEFT);
        set_status(s, "%s", "");
    } else if (!on) {
        if (s->state == COOP_JOINED || s->state == COOP_RECONNECTING) {
            say_goodbye(s);
            say(s, "left room (%s)", why[0] ? why : "co-op turned off");
        }
        close_socket(s);
        stop_host_relay(s);
        s->room = 0, s->self = 0, s->made_room = 0, s->roster.n = 0;
        s->rename_at = 0;
        set_state(s, COOP_OFF);
        set_status(s, "%s", "");
        s->dirty = 1;
        s->off_applied = 1;
    }
}

static void do_command(CoopSess *s, int cmd, const char *secret, uint64_t now) {
    if (s->state == COOP_OFF) return;
    switch (cmd) {
    case COOP_CMD_LEAVE:
        if (s->state == COOP_LEFT) break;
        if (s->state == COOP_JOINED || s->state == COOP_RECONNECTING) {
            say_goodbye(s);
            say(s, "left room (leave requested)");
        } else {
            say(s, "stopped trying to get into a room");
        }
        go_left(s, "you left the room", 0);
        break;
    case COOP_CMD_CREATE:
    case COOP_CMD_JOIN:
        if (s->state == COOP_JOINED || s->state == COOP_RECONNECTING) say_goodbye(s);
        stop_host_relay(s);
        if (cmd == COOP_CMD_CREATE && s->process_session && coop_relay_enabled()) {
            uint8_t locator[COOP_KEY_LEN], key[COOP_MSG_KEY_LEN];
            coop_room_keys(secret, locator, key);
            if (!s->sock) s->sock = coop_udp_open(s->local_port);
            const char *error = s->sock ? coop_relay_host_start(&s->host_relay, s->server, locator, s->client_id,
                coop_udp_port(s->sock), &s->port) : "cannot open the maker's UDP socket";
            if (error) { go_left(s, error, 1); break; }
            copy_str(s->host, sizeof s->host, "127.0.0.1");
        }
        if (!s->host[0]) {
            SAY_LIMITED(s, L_NO_SERVER, now, "no relay given (coop_server= in longshot_options.ini or HOS_COOP_SERVER)");
            // (the status says what to do: a game can host the relay itself, but only to make a room, never to join one)
            go_left(s, cmd == COOP_CMD_CREATE ? "no relay: type its address in Relay (or coop_host=1 to host here)"
                                              : "no relay: type its address in Relay", 0);
            break;
        }
        s->recovering = 0;
        begin_episode(s, cmd == COOP_CMD_CREATE ? COOP_INTENT_CREATE : COOP_INTENT_JOIN, secret, 0, now);
        break;
    }
}

// Why this player cannot ask the relay to remove member, 0 when it can (the text is for the status). The relay takes a KICK only from
// the member its roster marks as the room's maker (not from a game whose own CREATE made the room: the old maker's game ended, its
// mark went with it, and a new game of the same player is an ordinary member), and ignores any other without a word.
static int removal_refusal(const CoopView *v, int member, char *out, size_t cap) {
    const CoopPeer *self = NULL, *target = NULL, *maker = NULL;
    for (int i = 0; i < v->n; i++) {
        if (v->member[i].id == v->self) self = &v->member[i];
        if (v->member[i].id == member) target = &v->member[i];
        if (v->member[i].maker) maker = &v->member[i];
    }
    if (v->state != COOP_JOINED || !self) snprintf(out, cap, "%s", "not in a room");
    else if (!self->maker && maker) snprintf(out, cap, "only the room's maker (%s) can remove a player at the relay", maker->name);
    else if (!self->maker) snprintf(out, cap, "%s", "the relay has no maker for this room, so it cannot remove players; make a new room");
    else if (!target) snprintf(out, cap, "%s", "that player is not in the room");
    else if (target == self) snprintf(out, cap, "%s", "to leave the room, use Leave the room");
    else return 0;
    return 1;
}

// The status shows text for NOTE_MS (the stepping thread).
static void show_note(CoopSess *s, const char *text, uint64_t now) {
    copy_str(s->note, sizeof s->note, text);
    s->note_until = now + NOTE_MS;
    s->dirty = 1;
}

// The maker's KICK of a member, with the member's session so that a KICK sent again later cannot remove whoever has the
// id then: the session the published view listed when the maker removed it (progress sync removed that member's key at
// that moment), so that a member that rejoined since, or another player given the id, is not the one kicked.
static void do_remove(CoopSess *s, int member, uint64_t session) {
    const CoopMemberInfo *m = member_of(s, member);
    char why[sizeof s->note];
    coop_lock(&s->lock);
    const int refuse = removal_refusal(&s->view, member, why, sizeof why);
    coop_unlock(&s->lock);
    if (refuse || !m) {
        say(s, "removal refused: %s", refuse ? why : "that player is not in the room");
        show_note(s, refuse ? why : "that player is not in the room", coop_now_ms());
        return;
    }
    uint8_t payload[16];
    size_t k = coop_kick_pack(payload, sizeof payload, (uint8_t)member, session ? session : m->session);
    for (int i = 0; i < 2; i++) send_room(s, COOP_T_KICK, 0, payload, k);
    say(s, "removing %s (member %d) from the room", m->name, member);
}

// ---- the step

// How long a step waits for the relay's socket in a room: 8 ms, and 2 ms while a pair carries messages (coop_direct=on): what comes
// over a pair is taken by the next step, not by the socket, so the wait is the delay (and the delay of a message queued to be sent).
#ifndef COOP_DIRECT_WAIT_MS
#define COOP_DIRECT_WAIT_MS 2
#endif
static int paths_carrying(const CoopSess *s) {
    for (int i = 0; s->paths && i < s->roster.n; i++)
        if (s->path_ops->route(s->paths, s->roster.m[i].id) != COOP_ROUTE_RELAY) return 1;
    return 0;
}

static void lost_relay(CoopSess *s, uint64_t now) {
    say(s, "relay lost; rejoining");
    begin_episode(s, COOP_INTENT_JOIN, s->want, 1, now);
}

static void timers(CoopSess *s, uint64_t now) {
    switch (s->state) {
    case COOP_CONNECTING:
    case COOP_RECONNECTING:
        if (s->recovering && !s->retry && now - s->recover_at >= s->recover_ms) {   // the room did not come back: a tab session says so and ends
            char label[8];
            say(s, "room %s did not come back in %u s", label_of(s->want, label), s->recover_ms / 1000);
            go_left_say(s, "the room is closed", "the room is closed: make or join one", 1);
            break;
        }
        connect_timers(s, now);
        break;
    case COOP_JOINED:
        if (s->note[0] && now >= s->note_until) s->note[0] = 0, s->dirty = 1;   // the status shows what it did before
        if (now - s->last_rx >= s->silence_ms) {
            lost_relay(s, now);
            break;
        }
        if (s->rename_at && now >= s->rename_at) {   // the name changed: the relay learns it with a new CONNECT
            s->rename_at = 0;
            say(s, "joining the room again as %s", s->name);
            begin_episode(s, COOP_INTENT_JOIN, s->want, 1, now);
            break;
        }
        if (s->own_taken && now - s->roster_rejoin_at >= s->backoff_max_ms) {   // a roster's rejoin that waited for its turn
            roster_rejoin(s, now);
            break;
        }
        build_timers(s, now);
        if (now >= s->next_ping) {
            uint8_t token[4];
            coop_u32_pack(token, sizeof token, (uint32_t)now);
            send_room(s, COOP_T_PING, 0, token, sizeof token);
            s->next_ping = now + s->ping_ms;
        }
        if (now >= s->next_stats) {
            s->next_stats = now + s->stats_ms;
            coop_lock(&s->lock);
            const uint64_t retries = s->n_event_retries, given_up = s->n_event_given_up;
            const uint32_t ping = s->view.ping_ms;
            coop_unlock(&s->lock);
            char paths[640];
            uint64_t path_seen;
            path_stats(s, paths, sizeof paths, &path_seen);
            const uint64_t seen = (uint64_t)s->n_rx + s->n_tx + s->n_lost + s->n_test_drop + retries + given_up + path_seen;
            if (seen != s->stats_seen) {
                s->stats_seen = seen;
                say(s, "stats: sent %u, accepted %u, thrown away %u (tag %u, sender %u, not co-op %u, replay %u), dropped by the test %u, outbox full %u, reliable retries %llu, events given up %llu, round trip %u ms, bytes sent %llu, bytes accepted %llu, direct bytes sent %llu, direct bytes taken %llu%s",
                    s->n_tx, s->n_rx, s->n_lost, s->n_bad_tag, s->n_sender, s->n_malformed, s->n_dup, s->n_test_drop,
                    __atomic_load_n(&s->n_outbox_full, __ATOMIC_RELAXED), (unsigned long long)retries,
                    (unsigned long long)given_up, ping, (unsigned long long)s->bytes_tx, (unsigned long long)s->bytes_rx,
                    (unsigned long long)s->pair_tx, (unsigned long long)s->pair_rx, paths);
            }
        }
        break;
    default:
        break;
    }
}

static void view_rebuild(CoopSess *s) {
    coop_lock(&s->lock);
    CoopView *v = &s->view;
    int in_room = s->state == COOP_JOINED || s->state == COOP_RECONNECTING;
    const char *secret = in_room ? s->secret : s->state == COOP_CONNECTING ? s->want : "";
    v->state = s->state;
    if (secret[0]) coop_secret_format(secret, v->code);
    else v->code[0] = 0;
    label_of(secret, v->label);
    v->self = in_room ? s->self : 0;
    v->made = in_room && s->made_room;
    v->session = in_room ? s->room_session : 0;
    copy_str(v->name, sizeof v->name, s->name);
    v->maker = 0;
    v->n = in_room ? s->roster.n : 0;
    for (int i = 0; i < v->n; i++) {
        v->member[i].id = s->roster.m[i].id;
        v->member[i].away = s->roster.m[i].flags & COOP_FLAG_AWAY ? 1 : 0;
        v->member[i].maker = s->roster.m[i].flags & COOP_FLAG_MAKER ? 1 : 0;
        if (v->member[i].maker) v->maker = v->member[i].id;
        v->member[i].session = s->roster.m[i].session;
        copy_str(v->member[i].name, sizeof v->member[i].name, s->roster.m[i].name);
        const PeerBuild *pb = &s->peer_build[v->member[i].id];
        const int said = pb->known && pb->session == s->roster.m[i].session;   // (what the member said, of the session the roster names now)
        v->member[i].compat = s->gate_off || v->member[i].id == s->self ? COOP_COMPAT_SAME : pb->compat;
        v->member[i].build_version = said ? pb->version : 0;
        copy_str(v->member[i].build, sizeof v->member[i].build, said ? pb->label : "");
        v->member[i].mods_line1[0] = v->member[i].mods_line2[0] = 0;
        CoopVersionWords mw;
        if (v->member[i].compat == COOP_COMPAT_MODS && coop_mods_words(&s->mods, &pb->mods, v->member[i].name, &mw)) {   // (the words say who has which mods)
            copy_str(v->member[i].mods_line1, sizeof v->member[i].mods_line1, mw.line1);
            copy_str(v->member[i].mods_line2, sizeof v->member[i].mods_line2, mw.line2);
        }
    }
    copy_str(v->status, sizeof v->status, s->status);
    const int noted = s->state == COOP_JOINED && s->note[0] && coop_now_ms() < s->note_until;
    if (noted) copy_str(v->status, sizeof v->status, s->note);
    // a member refused for its co-op version: the first of them is the status, unless the player's own request has just been refused
    // (what the player must do about it is more than the news of the room, which the log has)
    for (int i = 0; in_room && !noted && i < v->n; i++) {
        CoopVersionWords w;
        if (coop_peer_words(&v->member[i], &w)) {
            copy_str(v->status, sizeof v->status, w.line1);
            break;
        }
    }
    if (s->state != COOP_JOINED) v->ping_ms = 0;
    v->version++;
    coop_unlock(&s->lock);
}

static void publish(CoopSess *s) {
    if (!s->dirty) return;
    s->dirty = 0;
    view_rebuild(s);
    CoopView copy;
    ViewHook hooks[VIEW_HOOKS];
    coop_lock(&s->lock);
    copy = s->view;
    int n = s->n_hooks;
    memcpy(hooks, s->hooks, sizeof hooks);
    coop_unlock(&s->lock);
    for (int i = 0; i < n; i++) hooks[i].fn(&copy, hooks[i].user);
    // A stop is signalled only now: whoever it wakes (coop_shutdown's caller, a page that switched co-op off) reads the
    // view that says the session is off, and every view hook has been told of it.
    if (s->off_applied) {
        s->off_applied = 0;
        coop_event_set(&s->off_done);
    }
}

void coop_sess_step(CoopSess *s) {
    uint64_t now = coop_now_ms();
    if (s->host_relay && (s->state == COOP_LEFT || s->state == COOP_OFF)) stop_host_relay(s);
    coop_lock(&s->lock);
    int cmd = s->cmd, remove = s->cmd_remove;
    uint64_t remove_session = s->cmd_remove_session;
    char secret[sizeof s->cmd_secret];
    memcpy(secret, s->cmd_secret, sizeof secret);
    char note[sizeof s->cmd_note];
    memcpy(note, s->cmd_note, sizeof note);
    s->cmd_note[0] = 0;
    s->cmd = 0, s->cmd_remove = 0;
    coop_unlock(&s->lock);
    apply_settings(s, now);
    const int stopped = s->off_applied;   // (a stop carried out in this step: no wait after it, its thread may end now)
    if (cmd) do_command(s, cmd, secret, now);
    if (remove) do_remove(s, remove, remove_session);
    if (note[0]) {
        say(s, "removal refused: %s", note);
        show_note(s, note, now);
    }
    flush_outbox(s);
    publish(s);   // what a command or a setting changed shows before this thread waits for a datagram
    uint32_t wait = stopped ? 0 : s->state == COOP_JOINED ? (paths_carrying(s) ? COOP_DIRECT_WAIT_MS : 8) : s->state == COOP_CONNECTING || s->state == COOP_RECONNECTING ? 50 : 250;
    if (wait > 20 && s->map_old) wait = 20;   // (a mapping being removed reads the gateway's answer as the relay's thread would: every 20 ms)
    if (s->sock) {
        CoopAddr from;
        int n = coop_udp_recv(s->sock, s->rx, sizeof s->rx, &from, wait);
        for (int i = 0; n > 0 && i < 64; i++) {
            handle_datagram(s, (size_t)n, &from, coop_now_ms());
            if (!s->sock) break;   // a handler ended it
            n = coop_udp_recv(s->sock, s->rx, sizeof s->rx, &from, 0);
        }
        if (n < 0 && s->sock) {
            SAY_LIMITED(s, L_SOCKET, now, "the socket failed");
            close_socket(s);
            if (s->state == COOP_JOINED) lost_relay(s, coop_now_ms());
        }
    } else if (wait) {
        coop_event_wait_ns(&s->wake, (uint64_t)wait * 1000000u);   // (a command, new settings or a stop end the wait)
    }
    timers(s, coop_now_ms());
    paths_sync(s, coop_now_ms());
    portmap_sync(s, coop_now_ms());
    if (s->state == COOP_JOINED && s->host_relay) {
        char hosting[sizeof s->status];
        coop_relay_status(s->host_relay, hosting, sizeof hosting);
        if (hosting[0] && strcmp(hosting, s->status)) set_status(s, "%s", hosting);
    }
    publish(s);
    TickHook ticks[TICK_HOOKS];
    coop_lock(&s->lock);
    int nt = s->n_ticks;
    memcpy(ticks, s->ticks, sizeof ticks);
    coop_unlock(&s->lock);
    for (int i = 0; i < nt; i++) ticks[i].fn(coop_now_ms(), ticks[i].user);
    events_tick(s, coop_now_ms());
}

// ---- the session's interface

CoopSess *coop_sess_new(const CoopParams *p) {
    CoopSess *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->out = calloc(OUT_SLOTS, sizeof *s->out);
    if (!s->out) {
        free(s);
        return NULL;
    }
    copy_str(s->tag, sizeof s->tag, p->tag);
    s->build_version = COOP_VERSION;
    copy_str(s->build_label, sizeof s->build_label, COOP_BUILD_LABEL);
    build_forget_all(s);
    s->ping_ms = p->ping_ms ? p->ping_ms : PING_MS;
    s->silence_ms = p->silence_ms ? p->silence_ms : SILENCE_MS;
    s->burst_gap_ms = p->burst_gap_ms ? p->burst_gap_ms : BURST_GAP_MS;
    s->backoff_first_ms = p->backoff_first_ms ? p->backoff_first_ms : BACKOFF_FIRST_MS;
    s->backoff_max_ms = p->backoff_max_ms ? p->backoff_max_ms : BACKOFF_MAX_MS;
    s->stats_ms = p->stats_ms ? p->stats_ms : STATS_MS;
    s->recover_ms = p->recover_ms ? p->recover_ms : RECOVER_MS;
    coop_lock_init(&s->lock);
    coop_event_init(&s->off_done, 1, 0);
    coop_event_init(&s->wake, 0, 0);
    uint64_t seed = 0;
    if (!coop_random(&seed, sizeof seed) || !seed) seed = coop_now_ns() | 1;
    s->rng = seed;
    s->state = COOP_OFF;
    s->view.state = COOP_OFF;
    coop_sess_configure(s, p);
    apply_settings(s, coop_now_ms());   // nothing else runs yet: the first step need not wait for it
    publish(s);
    return s;
}

void coop_sess_free(CoopSess *s) {
    if (!s) return;
    paths_stop(s);
    portmap_end(s);
    if (!coop_relay_stop(&s->host_relay)) return; // still owned by its thread; never free a live relay
    close_socket(s);
    free(s->out);
    free(s);
}

void coop_sess_configure(CoopSess *s, const CoopParams *p) {
    coop_lock(&s->lock);
    copy_str(s->pending.server, sizeof s->pending.server, p->server);
    char clean[COOP_NAME_MAX + 1];
    coop_name_clean(clean, sizeof clean, (const uint8_t *)(p->name ? p->name : ""), p->name ? strlen(p->name) : 0);
    copy_str(s->pending.name, sizeof s->pending.name, clean);
    s->pending.client_id = p->client_id;
    s->pending.local_port = p->local_port;
    s->pending.drop_pct = p->drop_pct > 100 ? 100 : p->drop_pct;
    s->pending.retry = p->retry;
    s->pending.path_ops = p->path_ops;
    s->pending.path = p->path;
    copy_str(s->pending.stun, sizeof s->pending.stun, p->stun);
    s->pending.on = p->on;
    s->pending.why[0] = 0;
    if (!p->on) coop_event_reset(&s->off_done);
    s->cfg_pending = 1;
    coop_unlock(&s->lock);
    coop_event_set(&s->wake);
}

// A stop for why (the room's "left room (why)" line), as coop_sess_stop.
static void sess_stop_because(CoopSess *s, const char *why) {
    coop_lock(&s->lock);
    s->pending.on = 0;
    copy_str(s->pending.why, sizeof s->pending.why, why);
    coop_event_reset(&s->off_done);
    s->cfg_pending = 1;
    coop_unlock(&s->lock);
    coop_event_set(&s->wake);
}

void coop_sess_stop(CoopSess *s) { sess_stop_because(s, "co-op turned off"); }

int coop_sess_command(CoopSess *s, CoopCmd cmd, const char *secret) {
    char canon[COOP_SECRET_LEN + 1] = "";
    if (cmd != COOP_CMD_CREATE && cmd != COOP_CMD_JOIN && cmd != COOP_CMD_LEAVE) return 0;
    if (cmd == COOP_CMD_JOIN || (cmd == COOP_CMD_CREATE && secret && *secret)) {
        if (!secret || !coop_secret_normalize(secret, canon)) return 0;
    } else if (cmd == COOP_CMD_CREATE) {   // a new room: a new secret, which only this player knows until it passes it on
        uint8_t r[32];
        if (!coop_random(r, sizeof r) || !coop_secret_from_random(r, canon)) return 0;
    }
    coop_lock(&s->lock);
    s->cmd = (int)cmd;
    copy_str(s->cmd_secret, sizeof s->cmd_secret, canon);
    coop_unlock(&s->lock);
    coop_event_set(&s->wake);
    return 1;
}

int coop_sess_remove(CoopSess *s, int member) {
    if (member < 1 || member > COOP_MAX_MEMBERS || !__atomic_load_n(&s->pub_joined, __ATOMIC_ACQUIRE)) return 0;
    char why[sizeof s->cmd_note];
    coop_lock(&s->lock);
    const int refuse = removal_refusal(&s->view, member, why, sizeof why);
    if (refuse) {   // the relay would ignore it: not asked, and the next step shows why
        copy_str(s->cmd_note, sizeof s->cmd_note, why);
    } else {
        s->cmd_remove = member, s->cmd_remove_session = 0;
        for (int i = 0; i < s->view.n; i++)
            if (s->view.member[i].id == member) s->cmd_remove_session = s->view.member[i].session;
    }
    coop_unlock(&s->lock);
    coop_event_set(&s->wake);
    return !refuse;
}

int coop_sess_wait_off(CoopSess *s, uint32_t ms) { return coop_event_wait_ns(&s->off_done, (uint64_t)ms * 1000000u); }

int coop_sess_on_message(CoopSess *s, uint8_t kind, CoopMsgFn fn, void *user) {
    if (kind == COOP_K_EVENT || kind == COOP_K_EVENT_ACK || kind == COOP_K_PATH || kind == COOP_K_BUILD) return 0;
    s->msg[kind].user = user;
    __atomic_store_n(&s->msg[kind].fn, fn, __ATOMIC_RELEASE);
    return 1;
}

int coop_sess_on_view(CoopSess *s, CoopViewFn fn, void *user) {
    coop_lock(&s->lock);
    int ok = s->n_hooks < VIEW_HOOKS;
    if (ok) s->hooks[s->n_hooks++] = (ViewHook){fn, user};
    coop_unlock(&s->lock);
    return ok;
}

int coop_sess_on_tick(CoopSess *s, CoopTickFn fn, void *user) {
    coop_lock(&s->lock);
    int ok = s->n_ticks < TICK_HOOKS;
    if (ok) s->ticks[s->n_ticks++] = (TickHook){fn, user};
    coop_unlock(&s->lock);
    return ok;
}

void coop_sess_view(CoopSess *s, CoopView *out) {
    uint64_t now = coop_now_ms();
    coop_lock(&s->lock);
    *out = s->view;
    for (int i = 0; i < out->n; i++) {
        uint64_t at = s->heard_at[out->member[i].id];
        out->member[i].heard_ms = out->member[i].id == out->self ? 0 : at ? (uint32_t)(now - at) : UINT32_MAX;
    }
    out->tx = __atomic_load_n(&s->n_tx, __ATOMIC_RELAXED);   // counted by the stepping thread without the lock
    out->rx = __atomic_load_n(&s->n_rx, __ATOMIC_RELAXED);
    out->lost = __atomic_load_n(&s->n_lost, __ATOMIC_RELAXED);
    coop_unlock(&s->lock);
}

// ---- the process's session

static CoopSess *g_sess;
static CoopOnce g_once = COOP_ONCE_INIT;
static int g_on;        // co-op is switched on (coop_init, coop_configure): commands are taken

static void make_session(void *arg) {
    (void)arg;
    CoopParams p = {0};
    g_sess = coop_sess_new(&p);
    if (g_sess) g_sess->process_session = 1;
    if (!g_sess) hos_log("coop: out of memory");
}

static CoopSess *process_session(void) {
    coop_once(&g_once, make_session, NULL);
    return g_sess;
}

// The player's id towards the relay: random for each start of the game, so that nothing ties one session to another,
// and never sent to the other players. The default name's digits are random too, not taken from it. 0 when the system's
// random source failed: an id others could guess would let them take this player's place, so co-op stays off.
static uint64_t g_client_id;
static unsigned g_name_digits;
static CoopOnce g_client_once = COOP_ONCE_INIT;
static void make_client_id(void *arg) {
    (void)arg;
    uint64_t r[2] = {0, 0};
    if (!coop_random(r, sizeof r)) return;
    g_client_id = r[0] ? r[0] : 1;
    g_name_digits = (unsigned)(r[1] & 0xFFFF);
}

uint64_t coop_client_id(void) {
    coop_once(&g_client_once, make_client_id, NULL);
    return g_client_id;
}

// The settings of the process's session, read once at coop_init. longshot_options.ini (host/options_path.c says where it is): coop=1 switches
// co-op on, coop_name= is the player's name (empty: "Player-" and four random hex digits), coop_server= the relay
// ("host", "host:port" or "[v6]:port"; there is no default: the players run one), coop_port= the local UDP port (0:
// any). The environment wins over each: HOS_COOP, HOS_COOP_NAME, HOS_COOP_SERVER, HOS_COOP_PORT. Off, no thread is
// started and nothing else runs. For tests: HOS_COOP_AUTO=create|join with HOS_COOP_ROOM, a room at start (and LAN
// parties; a room the relay lost is made or waited for again), and HOS_COOP_DROP, a test's share of the received
// datagrams thrown away (percent). The relay's address reaches the log only with HOS_COOP_TRACE. No HOS_COOP name is
// taken from longshot_env.txt, a file players pass around (host/hos_main.c env_line_allowed): the environment itself only.
// Direct paths (docs/coop.md, "Direct connections"): coop_direct= is off (the default), probe (look for a direct path to each
// member this player accepted; every game message still goes through the relay) or on (and send the game's messages over the path
// to each member it is proven for, the relay otherwise), coop_stun= the STUN server as "host[:port]" (empty:
// the relay's own address and port), coop_direct_port= the first of ten local UDP ports the agents use (24690), coop_direct_lan=0
// keeps this PC's LAN addresses out of the offer, coop_stun_public= the public STUN servers asked when coop_stun's answer is a private
// address (off, or a list; empty: Google's and Cloudflare's). Environment: HOS_COOP_DIRECT, HOS_COOP_STUN, HOS_COOP_STUN_PUBLIC,
// HOS_COOP_DIRECT_PORT and HOS_COOP_DIRECT_LAN, over the file's. For tests: HOS_COOP_DIRECT_DROP, a share of the datagrams of a pair
// thrown away (percent).
int hos_ini_option(const char *key, int otherwise);          // host/nn_applet.c: longshot_options.ini
int hos_ini_text(const char *key, char *out, size_t size);

static const CoopPathOps *g_path_ops;   // the path layer and the ICE backend this build links (coop_set_direct)
static const CoopIceOps *g_ice_ops;
void coop_set_direct(const CoopPathOps *path, const CoopIceOps *ice) {
    g_path_ops = path, g_ice_ops = ice;
}

static struct {
    char name[COOP_NAME_MAX + 1], server[160], room[COOP_SECRET_LEN + 1];
    int on, automatic, join;
    uint16_t port;
    unsigned drop;
    CoopPathParams path;
    char stun[96];
} g_set;                        // what the process's session is to be: coop_init's settings, coop_configure's changes
static CoopLock g_set_lock;     // g_set, g_stop and g_ended; taken before the session's own lock, never after it

// The coop thread runs while co-op is switched on. Switching it off (coop_configure) or the game closing (coop_shutdown)
// queues the session's stop, asks the thread to end (g_stop) and waits for it, at most STOP_WAIT_MS. The thread ends
// once it has carried the stop out: goodbye said, the socket closed, the view that says "off" published. Held up for
// longer (a name lookup), it ends by itself when it gets there and is joined at the next switch, or goes on if co-op is
// switched on again first, which takes the request back. g_life makes coop_init, coop_configure and coop_shutdown take
// turns; the coop thread never takes it.
enum { STOP_WAIT_MS = 400 };
static CoopLock g_life;         // taken before g_set_lock
static CoopThread g_thread;
static int g_ready;             // g_set was read: coop_init, or the first coop_configure that switched co-op on (g_life)
static int g_live;              // g_thread was started and is not joined yet (g_life; read without it atomically)
static int g_stop;              // the thread is asked to end (g_set_lock; read without it atomically)
static int g_ended;             // the thread saw g_stop and is returning (g_set_lock)
static int g_auto_done;         // HOS_COOP_AUTO's room was asked for: at the first start only (g_life)
static CoopOnce g_set_once = COOP_ONCE_INIT;
static void make_locks(void *arg) {
    (void)arg;
    coop_lock_init(&g_set_lock);
    coop_lock_init(&g_life);
}

// The environment's value, else the options file's key's, else "", into out; where it came from (NULL: nowhere).
static const char *setting(const char *env, const char *key, char *out, size_t cap) {
    const char *v = getenv(env);
    if (v) {
        copy_str(out, cap, v);
        return env;
    }
    if (hos_ini_text(key, out, cap)) return "longshot_options.ini";
    out[0] = 0;
    return NULL;
}

static int numeric_host(const char *h) {   // a dotted IPv4 address, not a name
    for (; *h; h++)
        if ((*h < '0' || *h > '9') && *h != '.') return 0;
    return 1;
}

// coop_stun_public / HOS_COOP_STUN_PUBLIC into p, and the line that says what it is (the names of the servers when they are the built-in
// two, never an address): the public STUN servers the path layer asks, in this order, when coop_stun's answer is a private address (coop_path.h).
// "off" (0, false, no): none. Empty: stun.l.google.com:19302 and stun.cloudflare.com:3478. Else up to COOP_PATH_PUBLIC_STUN_MAX entries,
// "host" or "host:port" (port 3478 when none) separated by commas, semicolons or spaces: the servers are IPv4 ones, so an IPv6 address is not one.
static void read_public_stun(CoopPathParams *p) {
    static const char builtin[] = "stun.l.google.com:19302 stun.cloudflare.com:3478";
    char text[160];
    setting("HOS_COOP_STUN_PUBLIC", "coop_stun_public", text, sizeof text);
    p->n_public_stun = 0;
    if (text[0] && env_value_off(text)) {
        hos_log("coop: coop_stun_public is off: no public STUN server is asked, whatever the STUN server of the direct paths reports");
        return;
    }
    const int custom = text[0] != 0;
    if (!custom) copy_str(text, sizeof text, builtin);
    unsigned entry = 0, skipped = 0;
    for (const char *c = text; *c;) {
        while (*c == ',' || *c == ';' || *c == ' ') c++;
        const char *end = c;
        while (*end && *end != ',' && *end != ';' && *end != ' ') end++;
        if (end == c) break;
        char token[sizeof p->public_stun[0].host + 8], host[sizeof p->public_stun[0].host];
        uint16_t port = 0;
        const size_t n = (size_t)(end - c);
        int ok = n < sizeof token;
        if (ok) memcpy(token, c, n), token[n] = 0;
        ok = ok && coop_server_parse(token, host, sizeof host, &port) && !strchr(host, ':');
        c = end;
        entry++;
        if (!ok || p->n_public_stun >= COOP_PATH_PUBLIC_STUN_MAX) {
            skipped++;
            continue;
        }
        CoopPathStun *s = &p->public_stun[p->n_public_stun++];
        copy_str(s->host, sizeof s->host, host);
        s->port = has_port(token) ? port : 0;
        if (numeric_host(host)) snprintf(s->label, sizeof s->label, "number %u of coop_stun_public", entry);   // (no address in a log line)
        else copy_str(s->label, sizeof s->label, host);
    }
    if (skipped) hos_log("coop: coop_stun_public: %u entries are not a host or host:port of an IPv4 server, or come after the fourth, and are not used", skipped);
    if (!p->n_public_stun) {
        hos_log("coop: coop_stun_public: no usable server: no public STUN server is asked");
        return;
    }
    if (custom) hos_log("coop: coop_stun_public: when the STUN server of the direct paths reports a private address, the %u public STUN servers of coop_stun_public are asked, in order, until one answers", p->n_public_stun);
    else hos_log("coop: when the STUN server of the direct paths reports a private address, a public STUN server is asked (stun.l.google.com, then stun.cloudflare.com); coop_stun_public=off turns that off");
}

// coop_direct, coop_stun and the direct paths' ports into g_set, and the line that says what they are (never an address).
// menu: the Co-op tab's choice ("off", "probe", "on": coop_set_direct_mode) over the environment's and the options file's; NULL: those.
static void read_direct_settings(const char *menu) {
    char text[32];
    memset(&g_set.path, 0, sizeof g_set.path);
    setting("HOS_COOP_STUN", "coop_stun", g_set.stun, sizeof g_set.stun);
    const char *from = "the Co-op tab";
    if (menu) copy_str(text, sizeof text, menu);
    else from = setting("HOS_COOP_DIRECT", "coop_direct", text, sizeof text);
    if (!text[0] || !strcmp(text, "off") || !strcmp(text, "0")) return;   // (the default: nothing to say)
    const int on = !strcmp(text, "on");
    if (!on && strcmp(text, "probe")) {
        hos_log("coop: coop_direct=%s is not off, probe or on: direct paths stay off", text);
        return;
    }
    const char *port_text = getenv("HOS_COOP_DIRECT_PORT");
    const long port = port_text ? strtol(port_text, NULL, 10) : hos_ini_option("coop_direct_port", 24690);
    if (port < 1 || port > 65526) hos_log("coop: the first local port of the direct paths (HOS_COOP_DIRECT_PORT or coop_direct_port=) is not 1 to 65526: 24690 is used");
    const uint16_t first = port >= 1 && port <= 65526 ? (uint16_t)port : 24690;
    const char *lan_text = getenv("HOS_COOP_DIRECT_LAN");
    const char *drop_text = getenv("HOS_COOP_DIRECT_DROP");
    g_set.path.mode = on ? COOP_DIRECT_ON : COOP_DIRECT_PROBE;
    g_set.path.cfg.port_first = first, g_set.path.cfg.port_count = 10;
    g_set.path.no_lan = (lan_text ? strtol(lan_text, NULL, 10) : hos_ini_option("coop_direct_lan", 1)) == 0;
    g_set.path.drop_pct = drop_text ? (unsigned)strtoul(drop_text, NULL, 10) : 0;
    if (g_set.path.drop_pct > 100) g_set.path.drop_pct = 100;
    read_public_stun(&g_set.path);
    hos_log("coop: coop_direct=%s (from %s): a direct path is looked for to each member you accept, from local UDP ports %u to %u, with %s%s; %s",
            on ? "on" : "probe", from ? from : "the settings", first, first + 9,
            g_set.stun[0] ? "the STUN server of coop_stun" : "the relay's own address as the STUN server", g_set.path.no_lan ? ", without this PC's LAN addresses" : "",
            on ? "a message goes over a direct path to a member once one is proven, and through the relay otherwise"
               : "every message of the game still goes through the relay");
    if (g_set.path.drop_pct) hos_log("coop: HOS_COOP_DIRECT_DROP: %u%% of the datagrams of a direct path are thrown away (a test)", g_set.path.drop_pct);
}

// The settings into g_set, and the lines that say what they are (never the relay's address, nor the room's secret).
// menu: the name and relay the menu gives (coop_configure), over the environment's and the options file's; NULL: those.
static void read_settings(const char *const menu[2]) {
    char text[160];
    if (menu) copy_str(text, sizeof text, menu[0]);
    else setting("HOS_COOP_NAME", "coop_name", text, sizeof text);
    coop_name_clean(g_set.name, sizeof g_set.name, (const uint8_t *)text, strlen(text));
    if (!g_set.name[0]) snprintf(g_set.name, sizeof g_set.name, "Player-%04x", g_name_digits);
    const char *from = "the menu";
    if (menu) copy_str(g_set.server, sizeof g_set.server, menu[1]);
    else from = setting("HOS_COOP_SERVER", "coop_server", g_set.server, sizeof g_set.server);
    if (!g_set.server[0]) from = NULL;
    const char *port = getenv("HOS_COOP_PORT");
    const long p = port ? strtol(port, NULL, 10) : hos_ini_option("coop_port", 0);
    g_set.port = p > 0 && p <= 65535 ? (uint16_t)p : 0;
    if (p < 0 || p > 65535) hos_log("coop: the local port (HOS_COOP_PORT or coop_port=) is not 0 to 65535: any port is used");
    const char *drop = getenv("HOS_COOP_DROP");
    g_set.drop = drop ? (unsigned)strtoul(drop, NULL, 10) : 0;
    hos_log("coop: on, as %s; %s%s", g_set.name, from ? "the relay from " : "no relay given (coop_server= in longshot_options.ini or HOS_COOP_SERVER)",
            from ? from : "");
    if (g_set.drop) hos_log("coop: HOS_COOP_DROP: %u%% of the received datagrams are thrown away (a test)", g_set.drop > 100 ? 100 : g_set.drop);
    read_direct_settings(NULL);
    const char *mode = getenv("HOS_COOP_AUTO"), *room = getenv("HOS_COOP_ROOM");
    if (!mode || !*mode || !strcmp(mode, "off")) return;
    if (strcmp(mode, "create") && strcmp(mode, "join")) {
        hos_log("coop: HOS_COOP_AUTO must be off, create or join");
        return;
    }
    g_set.join = !strcmp(mode, "join");
    if (room && *room && !coop_secret_normalize(room, g_set.room)) {
        hos_log("coop: HOS_COOP_ROOM is not a room secret (18 characters, XXXXXX-XXXXXX-XXXXXX)");
        return;
    }
    if (g_set.join && !g_set.room[0]) {
        hos_log("coop: HOS_COOP_AUTO=join needs HOS_COOP_ROOM");
        return;
    }
    g_set.automatic = 1;
    char label[8] = "";
    if (g_set.room[0]) label_of(g_set.room, label);
    hos_log("coop: HOS_COOP_AUTO=%s: %s%s at start", mode, g_set.room[0] ? "room " : "a new room", label);
}

// g_set into the session's settings (g_set_lock held).
static void configure_locked(CoopSess *s) {
    CoopParams p = {.server = g_set.server, .name = g_set.name, .client_id = coop_client_id(), .on = g_set.on,
                    .retry = g_set.automatic, .local_port = g_set.port, .drop_pct = g_set.drop, .path = g_set.path, .path_ops = g_path_ops,
                    .stun = g_set.stun};
    p.path.ice = g_ice_ops;
    coop_sess_configure(s, &p);
}

static void coop_main(void *arg) {
    CoopSess *s = arg;
    for (;;) {
        coop_sess_step(s);
        if (!__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE) || s->state != COOP_OFF || s->host_relay || s->map_old) continue;   // (a mapping asked removed is stepped to its end first: at most 100 ms)
        coop_lock(&g_set_lock);
        coop_lock(&s->lock);
        const int end = g_stop && !s->cfg_pending;   // (not when co-op was switched on again meanwhile, or a later stop waits)
        coop_unlock(&s->lock);
        if (end) g_ended = 1;
        coop_unlock(&g_set_lock);
        if (end) return;   // (the stop was carried out: the socket is closed and the view says off)
    }
}

// The coop thread for g_set, which says on (g_life and g_set_lock held). 1 when it runs.
static int run_locked(CoopSess *s) {
    if (g_live && g_ended) {   // it carried an earlier stop out and has left its loop: gone in a moment
        if (!coop_thread_join(&g_thread, 2000)) return 0;
        __atomic_store_n(&g_live, 0, __ATOMIC_RELEASE);
    }
    g_ended = 0;
    __atomic_store_n(&g_stop, 0, __ATOMIC_RELEASE);
    configure_locked(s);
    if (g_live) return 1;   // (an earlier stop is still on its way, held up: taken back, the same thread goes on)
    if (g_set.automatic && !g_auto_done) {   // HOS_COOP_AUTO's room, queued behind the settings
        g_auto_done = 1;
        coop_sess_command(s, g_set.join ? COOP_CMD_JOIN : COOP_CMD_CREATE, g_set.room);
    }
    if (!coop_thread_start(&g_thread, coop_main, s)) {
        hos_log("coop: cannot start the co-op thread");
        return 0;
    }
    __atomic_store_n(&g_live, 1, __ATOMIC_RELEASE);
    return 1;
}

// Asks the coop thread to end (g_life and g_set_lock held). 1 when there is one: the caller then queues the session's
// stop, which wakes the thread, and waits with stop_wait once g_set_lock is released. In this order: a thread that had
// carried the stop out before it was asked to end would sit through one more idle wait first.
static int stop_locked(void) {
    g_set.on = 0;
    __atomic_store_n(&g_on, 0, __ATOMIC_RELEASE);
    if (g_live) __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    return g_live;
}

static void stop_wait(void) {   // (g_life held, g_set_lock not: the thread takes it on its way out)
    if (coop_thread_join(&g_thread, STOP_WAIT_MS)) __atomic_store_n(&g_live, 0, __ATOMIC_RELEASE);
}

void coop_init(void) {
    const char *on = getenv("HOS_COOP");   // (set, it wins over the file's line both ways: env_value_off, the switches' rule)
    if (on ? env_value_off(on) : hos_ini_option("coop", 0) == 0) return;   // (off: no socket, no thread)
    if (!coop_client_id()) {   // an id others could guess would let them take this player's place
        hos_log("coop: the system's random source failed; co-op stays off");
        return;
    }
    CoopSess *s = process_session();
    if (!s) return;
    coop_once(&g_set_once, make_locks, NULL);
    coop_lock(&g_life);
    coop_lock(&g_set_lock);
    if (!g_ready) {   // (once: a second call, or one after the menu switched co-op on, changes nothing)
        read_settings(NULL);
        g_ready = 1;
        g_set.on = 1;
        __atomic_store_n(&g_on, 1, __ATOMIC_RELEASE);
        if (!run_locked(s)) stop_locked();
    }
    coop_unlock(&g_set_lock);
    coop_unlock(&g_life);
}

int coop_configure(int on, const char *name, const char *server) {
    if (on && !coop_client_id()) {
        hos_log("coop: the system's random source failed; co-op stays off");
        return 0;
    }
    CoopSess *s = process_session();
    if (!s) return 0;
    coop_once(&g_set_once, make_locks, NULL);
    coop_lock(&g_life);
    coop_lock(&g_set_lock);
    int ok = 1, wait = 0;
    if (g_ready) {
        coop_name_clean(g_set.name, sizeof g_set.name, (const uint8_t *)(name ? name : ""), name ? strlen(name) : 0);
        if (!g_set.name[0]) snprintf(g_set.name, sizeof g_set.name, "Player-%04x", g_name_digits);
        copy_str(g_set.server, sizeof g_set.server, server);
    } else if (on) {   // (off at start: the settings are read now, with the menu's name and relay)
        const char *const menu[2] = {name ? name : "", server ? server : ""};
        read_settings(menu);
        g_ready = 1;
    }
    if (on) {
        g_set.on = 1;
        __atomic_store_n(&g_on, 1, __ATOMIC_RELEASE);
        ok = run_locked(s);
        if (!ok) stop_locked();
    } else {
        wait = stop_locked();
        if (wait) configure_locked(s);   // (the session's stop: BYE and LEAVE, the socket closed)
    }
    coop_unlock(&g_set_lock);
    if (wait) stop_wait();
    coop_unlock(&g_life);
    return ok;
}

// The Co-op tab's Direct connections row (mode COOP_DIRECT_OFF, _PROBE or _ON): the session in its room follows at once, with no
// restart: its path layer ends or starts, as coop_direct says, and the room is not left. HOS_COOP_DIRECT in the environment holds the
// setting for the run, as it does at the start; and the tab keeps longshot_options.ini's coop_direct= itself (the first start reads
// it: until then there is nothing to change). 1 when taken (the same mode again too), 0 for a number that is no mode or the environment's.
int coop_set_direct_mode(int mode) {
    if (mode < COOP_DIRECT_OFF || mode > COOP_DIRECT_ON || getenv("HOS_COOP_DIRECT")) return 0;
    CoopSess *s = process_session();
    if (!s) return 0;
    coop_once(&g_set_once, make_locks, NULL);
    coop_lock(&g_life);
    coop_lock(&g_set_lock);
    if (g_ready && g_set.path.mode != mode) {
        read_direct_settings(mode == COOP_DIRECT_ON ? "on" : mode == COOP_DIRECT_PROBE ? "probe" : "off");
        if (mode == COOP_DIRECT_OFF) hos_log("coop: coop_direct=off (from the Co-op tab): direct paths are closed; every message of the game goes through the relay");
        if (g_set.on) configure_locked(s);   // (the next run_locked takes the setting otherwise)
    }
    coop_unlock(&g_set_lock);
    coop_unlock(&g_life);
    return 1;
}

void coop_shutdown(void) {
    if (!__atomic_load_n(&g_live, __ATOMIC_ACQUIRE)) return;   // (no thread: co-op is off, or never was on)
    CoopSess *s = process_session();
    coop_lock(&g_life);
    coop_lock(&g_set_lock);
    const int wait = stop_locked();
    if (wait) sess_stop_because(s, "the game is closing");
    coop_unlock(&g_set_lock);
    if (wait) stop_wait();
    coop_unlock(&g_life);
}

int coop_command(CoopCmd cmd, const char *secret) {
    CoopSess *s = process_session();
    if (!s || !__atomic_load_n(&g_on, __ATOMIC_ACQUIRE)) return 0;   // (a command right after coop_configure(1) is queued)
    return coop_sess_command(s, cmd, secret);
}

static CoopRemoveFn g_remove_fn;
static void *g_remove_user;

int coop_on_remove(CoopRemoveFn fn, void *user) {
    g_remove_user = user;
    __atomic_store_n(&g_remove_fn, fn, __ATOMIC_RELEASE);
    return 1;
}

int coop_remove_member(int member) {
    CoopSess *s = process_session();
    if (!s) return 0;
    CoopRemoveFn fn = __atomic_load_n(&g_remove_fn, __ATOMIC_ACQUIRE);
    int signed_out = fn && fn(member, g_remove_user);
    int kicked = coop_sess_remove(s, member);   // the relay takes a removal only from the member it marks as the maker: refused here, with the reason in the status, from any other
    return signed_out || kicked;
}

void coop_view_get(CoopView *out) {
    CoopSess *s = process_session();
    if (s) coop_sess_view(s, out);
    else memset(out, 0, sizeof *out);
}

int coop_path_info(int member, CoopPathInfo *out) {
    CoopSess *s = process_session();
    return s && coop_sess_path_info(s, member, out);
}

int coop_send(uint8_t kind, const void *bytes, size_t n) {
    CoopSess *s = process_session();
    return s && coop_sess_send(s, 0, kind, bytes, n);
}

int coop_send_to(int member, uint8_t kind, const void *bytes, size_t n) {
    CoopSess *s = process_session();
    return s && member > 0 && coop_sess_send(s, member, kind, bytes, n);
}

int coop_on_message(uint8_t kind, CoopMsgFn fn, void *user) {
    CoopSess *s = process_session();
    return s && coop_sess_on_message(s, kind, fn, user);
}

int coop_on_view(CoopViewFn fn, void *user) {
    CoopSess *s = process_session();
    return s && coop_sess_on_view(s, fn, user);
}

int coop_on_tick(CoopTickFn fn, void *user) {
    CoopSess *s = process_session();
    return s && coop_sess_on_tick(s, fn, user);
}

int coop_send_event(int member, uint8_t kind, const void *bytes, size_t n) {
    CoopSess *s = process_session();
    return s ? coop_sess_send_event(s, member, kind, bytes, n) : COOP_EVENT_UNAVAILABLE;
}

int coop_on_event(uint8_t kind, CoopEventFn fn, void *user) {
    CoopSess *s = process_session();
    return s && coop_sess_on_event(s, kind, fn, user);
}

int coop_member_accepted(int member) {
    CoopSess *s = process_session();
    return s && coop_sess_member_accepted(s, member);
}

void coop_accept_members(const CoopView *view, uint32_t members) {
    CoopSess *s = process_session();
    if (s) coop_sess_accept_members(s, view, members);
}

int coop_member_present(int member) {
    CoopSess *s = process_session();
    return s && coop_sess_member_present(s, member);
}
void coop_presence_members(const CoopView *view, uint32_t members) {
    CoopSess *s = process_session();
    if (s) coop_sess_presence_members(s, view, members);
}

void coop_download_members(const CoopView *v, uint32_t members) {
    CoopSess *s = process_session(); if (s) coop_sess_download_members(s, v, members);
}
int coop_on_save_event(uint8_t kind, CoopEventFn fn, void *user) {
    CoopSess *s = process_session(); return s && coop_sess_on_save_event(s, kind, fn, user);
}
int coop_send_save_event(int member, uint8_t kind, const uint8_t transfer[16], uint64_t deadline, const void *bytes, size_t n) {
    CoopSess *s = process_session();
    return s ? coop_sess_send_save_event(s, member, kind, transfer, deadline, bytes, n) : COOP_EVENT_UNAVAILABLE;
}
void coop_cancel_save_events(const uint8_t transfer[16]) {
    CoopSess *s = process_session(); if (s) coop_sess_cancel_save_events(s, transfer);
}
