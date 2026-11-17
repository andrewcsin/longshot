/* (longshot) Game-free receiver-side duel observer and match driver. It reads no game memory, calls no game routine,
   writes no file and no health: a caller (host/oot_coop_pvp.c) hands it this frame's receiver-owned readings (this
   game's own Link, the remote body as shown, the native shield/invulnerability/power readings) and takes back the
   control messages to send and the log lines to print.

   What it decides, on this receiver only: a swing is one identity (the remote body's slot plays a slash node and its
   frame is inside the window; a frame that runs back or a new node is a new swing), offered to the duel engine's
   ledger once, at the first frame the geometry says contact. The engine then applies its own consent, context, replay,
   age, rate and grace rules and calls coop_pvp_observe, which establishes the kit, range, facing, height, the native
   shield and the native invulnerability, and takes the native quarter hearts from the receiver's own reading. Nothing
   here comes from a packet but the remote pose (cosmetic data the receiver already trusts for drawing) and the engine's
   own control messages. An unknown native reading refuses (it never guesses). The numbers in CoopPvpTune are authored,
   not measured native sensor extents. Solid cover is not evaluated: the arena must be open (docs/coop.md). */
#ifndef COOP_PVP_H
#define COOP_PVP_H
#include <stddef.h>
#include <stdint.h>
#include "coop_duel.h"
#include "coop_proto.h"

enum { COOP_PVP_IN = 16, COOP_PVP_OUT = 8, COOP_PVP_NOTES = 16, COOP_PVP_NOTE = 224 };

typedef struct {
    float reach[2];            /* metres, horizontal, attacker to victim origin: [child, adult] */
    float cone_deg;            /* half angle: the remote body must face Link within it */
    float height;              /* largest height difference */
    float overlap;             /* metres: bodies closer than this stand inside each other, so the line between them has no direction to test: the facing test passes */
    float shield_deg;          /* half angle of the front Link's guard covers */
    float window_lo, window_hi;/* frames of a slash in which the blade can hit */
    unsigned fresh_ms;         /* oldest remote pose the caller may call fresh (the caller's capability) */
} CoopPvpTune;
void coop_pvp_tune_default(CoopPvpTune *tune);
/* "key=value,key=value": reach_child, reach_adult, cone, height, overlap, shield, window_lo, window_hi, fresh. 1 and applied, or 0 and
   nothing changed (unknown key, non-finite, out of range, empty item). */
int coop_pvp_tune_parse(CoopPvpTune *tune, const char *text);

typedef struct {
    float dist, dy, facing_err_deg, shield_err_deg;
    int in_reach, in_cone, in_height;
} CoopPvpGeometry;
/* Attacker at a facing a_yaw, victim at v facing v_yaw (radians, 0 faces +z). facing_err: the angle between the attacker's
   facing and the line to the victim; in_cone also holds when the bodies are closer than the tune's overlap (no line to speak of).
   shield_err: the angle between the victim's facing and the line to the attacker. */
void coop_pvp_geometry(const CoopPvpTune *tune, int attacker_adult, const float a[3], float a_yaw, const float v[3], float v_yaw,
                       CoopPvpGeometry *out);

typedef struct {
    char node[COOP_POS_TEXT + 1];
    float frame;
    uint64_t counter, id;      /* swings seen; the current swing (0 none) */
    int resolved;              /* the current swing was offered to the ledger or its window passed */
    uint64_t started_ms;       /* when this game first saw the current swing (its receipt time): a swing under way when the round began settling is still judged */
} CoopPvpSwing;
typedef struct {
    int started, in_window, passed, ended;   /* passed: still slashing, past the window; ended: the slash node is gone */
    uint64_t id;
    float frame;
} CoopPvpSwingState;
CoopPvpSwingState coop_pvp_swing_update(CoopPvpSwing *swing, const CoopPos *peer, const CoopPvpTune *tune);

typedef struct {
    CoopPvpTune tune;
    CoopPos peer;                          /* the remote body as shown this frame */
    float self_pos[3], self_yaw;           /* this game's own Link */
    int self_adult;
    int guard, invulnerable;               /* native readings of this Link: 1, 0, or -1 unknown (refuses) */
    unsigned native_units;                 /* this game's own sword's native quarter hearts per hit, 0 unknown */
    unsigned kit_sword;                    /* the signed kit's sword: COOP_SWORD_KOKIRI (child) or COOP_SWORD_MASTER (adult) */
    CoopPvpGeometry geo;                   /* out */
    const char *why;                       /* out: hit, shielded, invulnerable, kit, range, facing, height or capability */
} CoopPvpLocal;
/* CoopDuelObserve for coop_duel_hit: local is a CoopPvpLocal. Returns 0 only when a native proof is missing. */
int coop_pvp_observe(const CoopDuelAttack *attack, CoopDuelContact *out, void *local);

typedef struct { uint8_t bytes[COOP_DUEL_CONTROL_BYTES]; } CoopPvpMsg;
typedef struct {
    uint64_t now_ms;
    int peer_valid;                        /* a fresh remote pose was available this frame */
    CoopPvpLocal local;
} CoopPvpFrame;

typedef struct {
    CoopDuel duel;
    int has;                               /* a match exists */
    CoopDuelTerms base;                    /* the signed terms every match of this room is derived from (any id) */
    int base_ok;
    CoopPvpTune tune;
    CoopPvpSwing swing;
    CoopPvpGeometry best;
    int best_valid;
    uint64_t serial;                       /* highest match serial begun or adopted (the id's high word) */
    uint32_t sent_sequence;
    int cancel_sent;
    uint64_t note_ms;
    unsigned note_key[10];
    int note_any;
    uint64_t drop_ms;                      /* the last line about a control message that changed nothing */
    unsigned drop_more;                    /* messages of that kind kept back since */
    int drop_any;
    unsigned in_n;
    struct { int from; uint64_t session, rx_ms; uint8_t bytes[COOP_DUEL_CONTROL_BYTES]; } in[COOP_PVP_IN];
    unsigned out_n;
    CoopPvpMsg out[COOP_PVP_OUT];
    unsigned note_n;
    char note[COOP_PVP_NOTES][COOP_PVP_NOTE];
} CoopPvp;

void coop_pvp_init(CoopPvp *pvp, const CoopPvpTune *tune);
/* The room's signed duel terms (built with coop_duel_terms, any id); each match is derived from them with its own id. */
void coop_pvp_prepare(CoopPvp *pvp, const CoopDuelTerms *base);
/* The id a new match takes: one serial above the last, with the rules epoch in the low word. */
uint64_t coop_pvp_match_id(const CoopPvp *pvp, uint32_t epoch);
/* The player's Ready: begins a match (none, finished or interrupted), the next round (round ended) or readies the current
   preview. COOP_DUEL_OK, or the engine's refusal (nothing is sent then). */
int coop_pvp_ready(CoopPvp *pvp, const CoopDuelContext *context, uint64_t now_ms);
/* The player's cancel: interrupts and tells the other game. */
void coop_pvp_cancel(CoopPvp *pvp, const CoopDuelContext *context, uint64_t now_ms);
/* From the session thread: queue a COMBAT_CONTROL message of member from (its session as the roster lists it). Nothing
   is decided here; the next frame does. 1 when queued. */
int coop_pvp_push(CoopPvp *pvp, int from, uint64_t session, const uint8_t *bytes, size_t n);
/* One receiver step: the queued messages, the engine's clock, the swing, the messages and lines this made. */
void coop_pvp_frame(CoopPvp *pvp, const CoopDuelContext *context, const CoopPvpFrame *frame);
unsigned coop_pvp_take_out(CoopPvp *pvp, CoopPvpMsg *out, unsigned cap);
unsigned coop_pvp_take_notes(CoopPvp *pvp, char (*out)[COOP_PVP_NOTE], unsigned cap);
/* The receiver's own display line: state, round, hearts and score from this player's side ("you" first). */
void coop_pvp_hud(const CoopPvp *pvp, char *out, size_t cap);
#endif
