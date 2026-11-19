// The co-op wire format, as pure functions on bytes: no sockets, no threads, no game state. docs/coop.md ("The room's
// secret and the wire") is the description a reviewer checks this file against.
//
// A room is named by a secret the players share out of band: 18 characters of a 27-symbol alphabet (85 bits), shown
// XXXXXX-XXXXXX-XXXXXX. The relay never sees it. Two values are derived from it with keyed BLAKE2b (the key is the
// secret's 18 canonical characters): the room's locator (16 bytes), which the relay knows the room by and which keys
// the tag of every datagram between a client and the relay, and the message key (32 bytes), which seals every message
// between the players (XChaCha20-Poly1305), so that the relay and anyone on the path can neither read nor change nor
// make one.
//
// A datagram is a 24-byte header (little-endian) and a payload; the header carries an 8-byte tag, BLAKE2b-64 over the
// first 16 header bytes and the payload, keyed with the locator. The client and relay messages are CONNECT .. LEAVE and
// KICK (scripts/coop_relay.py, the same format in Python); DATA carries a sealed player message: the envelope (sender's
// session, counter) and, sealed, one kind byte and the message bytes the layers above the session define.
// tests/coop_vectors.txt holds byte vectors that this file and the relay's Python are checked against
// (tests/test_coop_proto.py, tests/test_coop_relay.py). Every parser checks every length against the bytes it was given
// and fails closed.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum {
    COOP_MAGIC = 0x434E,         // bytes 4E 43
    COOP_PROTO = 2,              // protocol major: a relay and a client talk only when it is equal
    COOP_HDR_LEN = 24,
    COOP_MAX_DGRAM = 1200,       // the largest datagram a game or a relay takes in (a build that sends up to this still arrives)
    COOP_MAX_PAYLOAD = COOP_MAX_DGRAM - COOP_HDR_LEN,
    COOP_TAG_LEN = 8,
    COOP_KEY_LEN = 16,           // the locator, which keys the tags
    COOP_MSG_KEY_LEN = 32,
    COOP_DST_ALL = 0xFF,         // dst: every other member of the room
    COOP_SECRET_LEN = 18,        // characters of a room secret
    COOP_SECRET_TEXT = COOP_SECRET_LEN + 2,   // shown with two '-'
    COOP_MAX_MEMBERS = 8,
    COOP_NAME_MAX = 24,          // a player's name in bytes of UTF-8
    COOP_COOKIE_LEN = 16,
    COOP_CONNECT_MIN = 64,       // a CONNECT datagram's smallest size, so that no answer to it is larger
    COOP_ENV_V1 = 1,             // the envelope of a player message
    COOP_ENV_HDR = 13,           // u8 envelope version, u64 session, u32 counter
    COOP_ENV_MAC = 16,
    COOP_ENV_OVERHEAD = COOP_ENV_HDR + COOP_ENV_MAC,
    COOP_MAX_MESSAGE = COOP_MAX_PAYLOAD - COOP_ENV_OVERHEAD - 1,   // a player message's bytes after its kind, at most taken in
    // What this game sends: no datagram above COOP_SEND_DGRAM bytes, 1128 bytes as an IPv4 packet and 1148 as an IPv6 one. A
    // 1200-byte datagram (1228 bytes as a packet) is lost on the paths that carry no more than 1200: a tunnel under a home line
    // (DS-Lite, PPPoE), a VPN inside a VPN. Small messages cross such a path and the full flag sections of a join do not, so
    // the room never completes there. The largest datagram any layer makes is a reliable event's part (COOP_EVENT_HEAD +
    // COOP_EVENT_PART bytes of message, 1099 of datagram); a flag section is cut to the same size.
    COOP_SEND_DGRAM = 1100,
    COOP_SEND_MESSAGE = COOP_SEND_DGRAM - COOP_HDR_LEN - COOP_ENV_OVERHEAD - 1,   // 1046 bytes after the kind
};

// Datagram types. CONNECT .. LEAVE and KICK are between a client and the relay, DATA carries the players' messages.
enum { COOP_T_CONNECT = 1, COOP_T_CHALLENGE = 2, COOP_T_JOINED = 3, COOP_T_ERROR = 5, COOP_T_ROSTER = 6, COOP_T_PING = 7,
       COOP_T_PONG = 8, COOP_T_LEAVE = 9, COOP_T_KICK = 11, COOP_T_DATA = 0x10 };
enum { COOP_INTENT_CREATE = 1, COOP_INTENT_JOIN = 2 };   // CONNECT: make the room of a locator or join it
enum { COOP_E_NO_ROOM = 1, COOP_E_ROOM_FULL = 2, COOP_E_PROTO = 3, COOP_E_RATE = 4, COOP_E_BAD_TAG = 5, COOP_E_SERVER_FULL = 6,
       COOP_E_ROOM_EXISTS = 7, COOP_E_REMOVED = 8, COOP_E_SESSION_USED = 9 };   // 9: a session used in the room before
enum { COOP_FLAG_AWAY = 1, COOP_FLAG_MAKER = 2 };   // roster flags: not heard from for a while; made the room

// The kinds of player messages (the first byte of a sealed message). The session carries application kinds and owns
// EVENT / EVENT_ACK for reliable delivery. A kind of 0xF0 and above is free for tests, not production layers.
enum { COOP_K_HELLO = 1, COOP_K_POS = 2, COOP_K_DIGEST = 3, COOP_K_SECTION = 4, COOP_K_SYNC_NEED = 5, COOP_K_NOTICE = 6,
       COOP_K_BYE = 7, COOP_K_HIT = 8, COOP_K_COMBAT_CONTROL = 9, COOP_K_ATTACK = 10, COOP_K_WORLD = 11, COOP_K_WORLD_EVENT = 12, COOP_K_CHAT = 15,
       COOP_K_EVENT = 16, COOP_K_EVENT_ACK = 17,
       COOP_K_SAVE_OFFER = 18, COOP_K_SAVE_CONTROL = 19, COOP_K_SAVE_CHUNK = 20, COOP_K_TEST = 0xF0 };
// 21: PATH, the candidate exchange of the optional direct connections (docs/coop.md, "Direct connections"), below.
// 22: BUILD, the co-op version a game speaks (docs/coop.md, "Co-op version"), below.
enum { COOP_K_PATH = 21, COOP_K_BUILD = 22 };
// 13: CLOCK, the shared day and night (docs/coop.md, "Shared day and night"): host/coop_clock.h has the message.
enum { COOP_K_CLOCK = 13 };
// 23: DOWNED, down but not out (docs/coop.md, "Down but not out"): a player's state (down, watching, out), a revive hold, a threat; host/coop_downed.h has the bytes.
enum { COOP_K_DOWNED = 23 };

typedef struct {
    uint8_t ver, type;
    uint8_t src, dst;       // member ids 1..8; src 0 is the relay; dst COOP_DST_ALL: every other member
    uint16_t len;           // payload bytes
    uint32_t room, seq;     // room 0 until joined; seq counts the sender's datagrams
} CoopHdr;

// ---- room secrets: 18 characters of "23456789BCDFGHJKMNPRSTVWXYZ" (27 symbols, 85.6 bits; no vowels, 0/1/O/I/L, Q or
// E, so a secret spoken or typed does not read as a word), shown as XXXXXX-XXXXXX-XXXXXX. Any ASCII case, '-' and spaces
// ignored. 1 and the canonical 18 characters plus a NUL in out when text is a secret.
int coop_secret_normalize(const char *text, char out[COOP_SECRET_LEN + 1]);
void coop_secret_format(const char secret[COOP_SECRET_LEN], char out[COOP_SECRET_TEXT + 1]);
// A new secret from 32 random bytes (each symbol from one byte below 243, the rest skipped); 0 when they ran out.
int coop_secret_from_random(const uint8_t random[32], char out[COOP_SECRET_LEN + 1]);
// The secret's first characters and an ellipsis, for logs: "XXX…".
void coop_secret_short(const char secret[COOP_SECRET_LEN], char out[8]);

// ---- keys. BLAKE2b keyed with the secret's canonical characters: locator = BLAKE2b-128("longshot-coop/2 room"),
// message key = BLAKE2b-256("longshot-coop/2 messages"). The tag of a datagram: BLAKE2b-64 keyed with the locator over
// header[0:16] + payload.
void coop_room_keys(const char secret[COOP_SECRET_LEN], uint8_t locator[COOP_KEY_LEN], uint8_t msg_key[COOP_MSG_KEY_LEN]);

// ---- datagrams
// The datagram of hdr (its len is ignored: n is the payload length) and payload into out. key NULL: a zero tag (what a
// relay of another protocol version answers). Bytes written, 0 when it does not fit cap or n is too long.
size_t coop_dgram_pack(uint8_t *out, size_t cap, const CoopHdr *hdr, const void *payload, size_t n,
                       const uint8_t key[COOP_KEY_LEN]);
// 1 when d is exactly one datagram of this format (magic, a length that matches); *payload points into d. The version
// and the tag are not checked here.
int coop_dgram_parse(const uint8_t *d, size_t n, CoopHdr *hdr, const uint8_t **payload);
// 1 when the tag of the parsed datagram d (n bytes) is the one key makes; time independent of where they differ.
int coop_dgram_verify(const uint8_t *d, size_t n, const uint8_t key[COOP_KEY_LEN]);
int coop_dgram_tag_zero(const uint8_t *d);

// ---- names: a player's name from untrusted bytes. At most COOP_NAME_MAX bytes of valid UTF-8; a control character
// (C0, DEL, C1) and each byte that is not valid UTF-8 become '?', and so do the characters that reorder text (bidi
// controls). out is NUL-terminated (cap at least COOP_NAME_MAX + 1); the length.
size_t coop_name_clean(char *out, size_t cap, const uint8_t *raw, size_t n);

// ---- client and relay messages
// CONNECT: u8 intent, u8 flags, u8[16] locator, u64 client id, u64 session, u64 nonce, u8 name length, name,
// u8[16] cookie (zero, or the CHALLENGE's), u8[16] rejoin token (zero, or the JOINED's of this room).
typedef struct {
    uint8_t intent, flags;
    uint8_t locator[COOP_KEY_LEN];
    uint64_t client_id;     // random for each start of the game; the relay knows a rejoin of the same member by it
    uint64_t session;       // random for each join: the others take messages only of the session the roster names
    uint64_t nonce;         // random for each attempt: every answer carries it
    char name[COOP_NAME_MAX + 1];
    uint8_t cookie[COOP_COOKIE_LEN], token[COOP_COOKIE_LEN];
} CoopConnect;
size_t coop_connect_pack(uint8_t *out, size_t cap, const CoopConnect *c);   // zero-padded to COOP_CONNECT_MIN as a datagram
int coop_connect_parse(const uint8_t *p, size_t n, CoopConnect *c);

// CHALLENGE: u64 nonce, u8[16] cookie.
size_t coop_challenge_pack(uint8_t *out, size_t cap, uint64_t nonce, const uint8_t cookie[COOP_COOKIE_LEN]);
int coop_challenge_parse(const uint8_t *p, size_t n, uint64_t *nonce, uint8_t cookie[COOP_COOKIE_LEN]);

// ROSTER: u8 n, n x (u8 id, u8 flags, u64 session, u8 name length, name).
typedef struct { uint8_t id, flags; uint64_t session; char name[COOP_NAME_MAX + 1]; } CoopMemberInfo;
typedef struct { uint8_t n; CoopMemberInfo m[COOP_MAX_MEMBERS]; } CoopRoster;
size_t coop_roster_pack(uint8_t *out, size_t cap, const CoopRoster *r);
// used (may be NULL): the bytes the roster took.
int coop_roster_parse(const uint8_t *p, size_t n, CoopRoster *r, size_t *used);

// JOINED: u8 member, u64 nonce, u8[16] rejoin token, roster.
typedef struct { uint8_t member; uint64_t nonce; uint8_t token[COOP_COOKIE_LEN]; CoopRoster roster; } CoopJoined;
size_t coop_joined_pack(uint8_t *out, size_t cap, const CoopJoined *j);
int coop_joined_parse(const uint8_t *p, size_t n, CoopJoined *j);

// ERROR: u8 reason, u64 nonce (of the CONNECT it answers, 0 else), u8 text length, text.
typedef struct { uint8_t reason; uint64_t nonce; char text[61]; } CoopError;   // text for the log, at most 60 bytes
size_t coop_error_pack(uint8_t *out, size_t cap, const CoopError *e);
int coop_error_parse(const uint8_t *p, size_t n, CoopError *e);

// KICK (the room's maker to the relay): u8 member, u64 its session.
size_t coop_kick_pack(uint8_t *out, size_t cap, uint8_t member, uint64_t session);
int coop_kick_parse(const uint8_t *p, size_t n, uint8_t *member, uint64_t *session);

size_t coop_u32_pack(uint8_t *out, size_t cap, uint32_t v);   // PING and PONG: the token
int coop_u32_parse(const uint8_t *p, size_t n, uint32_t *v);

// ---- player messages: the payload of a DATA datagram, sealed with the message key.
//   u8 envelope version (COOP_ENV_V1), u64 sender's session, u32 counter, ciphertext of (u8 kind, bytes), u8[16] tag
// XChaCha20-Poly1305: nonce = session (8 bytes LE), counter (4 LE), src (1), 11 zero bytes; associated data = dst and
// the envelope version. A session and counter are used once (a new session for every join, the counter from 1), so a
// nonce never repeats under the room's key. A later envelope version can carry other fields; the kind byte and the
// message inside stay as they are, so a new kind (a pose, say) only needs a number.
// Seal: the payload into out (cap); its length, 0 when n is above COOP_MAX_MESSAGE or it does not fit.
size_t coop_seal(uint8_t *out, size_t cap, const uint8_t key[COOP_MSG_KEY_LEN], uint8_t src, uint8_t dst, uint64_t session,
                 uint32_t counter, uint8_t kind, const void *bytes, size_t n);
// The envelope's clear fields; 0 when p is not an envelope of a version this build reads.
int coop_envelope_peek(const uint8_t *p, size_t n, uint64_t *session, uint32_t *counter);
// Open: 1 and the kind and bytes (into out, cap at least n) when the tag is right for this key, src and dst.
int coop_open(const uint8_t *p, size_t n, const uint8_t key[COOP_MSG_KEY_LEN], uint8_t src, uint8_t dst, uint8_t *kind,
              uint8_t *out, size_t cap, size_t *nout);

// ---- reliable events (session-owned kinds; layers register their inner kind with coop_on_event).
// EVENT: u8 version=1, u8 inner kind, u64 recipient session, u64 event id, u16 total bytes, u8 part,
// then exactly that part's bytes. Its id is also the sender's lowest live id for this recipient; lower unfinished
// ids are abandoned. EVENT_ACK: u8 version=2, u64 event sender session, u64 event id, u16 parts received, u64 epoch.
// epoch changes whenever the receiver discards a partial assembly; ACK masks from different epochs never combine.
// Parts are 1024 bytes except the last; an empty event has one empty part. All integers are little endian.
enum { COOP_EVENT_MAX = 16384, COOP_EVENT_PART = 1024, COOP_EVENT_HEAD = 21, COOP_EVENT_ACK_SIZE = 27 };
typedef struct {
    uint64_t recipient_session, id;
    uint16_t total;
    uint8_t kind, part;
    const uint8_t *bytes;
} CoopEventPart;
typedef struct { uint64_t sender_session, id; uint16_t parts; uint64_t epoch; } CoopEventAck;
int coop_event_kind(uint8_t kind);
uint16_t coop_event_parts(size_t total);   // full mask, 0 when too large
size_t coop_event_part_pack(uint8_t *out, size_t cap, const CoopEventPart *p);
int coop_event_part_parse(const uint8_t *bytes, size_t n, CoopEventPart *out);
size_t coop_event_ack_pack(uint8_t *out, size_t cap, const CoopEventAck *a);
int coop_event_ack_parse(const uint8_t *bytes, size_t n, CoopEventAck *out);

// ---- signatures: EdDSA over Curve25519 with BLAKE2b (the library's crypto_eddsa). The room's message key cannot tell
// one member from another, and the sync layer's state travels through every member, so what only one member may make
// is signed with that member's key: its identity in the room, the maker's rules, and each pool contributor's counts
// (coop_state.c). Every member can then pass them on, and nobody but the key's holder can make or change them.
enum { COOP_PK_LEN = 32, COOP_SK_LEN = 64, COOP_SIG_LEN = 64 };
void coop_sign_keypair(const uint8_t seed[32], uint8_t sk[COOP_SK_LEN], uint8_t pk[COOP_PK_LEN]);
void coop_sign(uint8_t sig[COOP_SIG_LEN], const uint8_t sk[COOP_SK_LEN], const void *msg, size_t n);
int coop_sign_check(const uint8_t sig[COOP_SIG_LEN], const uint8_t pk[COOP_PK_LEN], const void *msg, size_t n);   // 1: valid
// BLAKE2b of msg keyed with key (klen at most 64, 0 for none), outlen bytes (1 to 64): the sync layer's derivations.
void coop_blake2b(uint8_t *out, size_t outlen, const void *key, size_t klen, const void *msg, size_t n);

// ---- POS (COOP_K_POS): where a player is and what Link plays, for showing the other players in the world, sent about 15
// times a second as a sealed player message (above). The bytes after the kind, little endian: u8 version
// (COOP_POS_VERSION), u32 pseq (the sender's counter: one more for each POS it sends), u32 t_ms (the sender's clock), u8
// flags, u8 area length (<= COOP_POS_TEXT) and the area's name (the game's current-area text), f32 x y z, f32 yaw
// (radians, 0 facing +z), u8 slot count (<= COOP_POS_SLOTS), per AS slot u8 node name length (<= COOP_POS_TEXT), the
// node's name, f32 frame; then u8 sword, u8 shield, u8 hands (bit0 sword drawn, bit1 shield drawn).
// A parser takes exactly its version (v1 had a u16 pseq; v2 had no equipment). Names must be printable ASCII;
// numbers must be finite. Unknown equipment IDs remain bounded bytes and resolve to nothing locally, never a path.
// Then u16 health_q, u16 max_health_q in quarter hearts; max0 is unknown and requires health0.
// Version 4 ends with the outfit, u8 tunic, boots and mask (the COOP_TUNIC_*, COOP_BOOTS_* and COOP_MASK_* numbers; 0 is none or
// the ordinary one). Like the gear bytes they are only numbers: one this build does not know draws nothing, and no name, pointer
// or file ever comes from the wire. A parser takes exactly its version: v3 and v4 refuse each other.
#define COOP_POS_VERSION 4
#define COOP_POS_TEXT 47
#define COOP_POS_SLOTS 4
#define COOP_POS_HEALTH_MAX 160 // quarter hearts; protocol bound, not a native capacity claim
// flags: ADULT, Link is the adult; IN_WORLD, he stands in the map named, at the place given (a game shows him only
// then); LOADED, a save is in play (since the title screen), also while it loads, changes map or pauses, when IN_WORLD
// is clear and the area is the last map; neither, no save in play (the title screen; area ""); SLOW, the sender shows
// nobody and sends only every COOP_PLAYERS_SLOW_MS and at each change of map or state (host/coop_players.h), with no
// place: never shown. A message without IN_WORLD, or with SLOW, carries no place (zeros) and no animation.
// EVENT (co-op version 5, docs/coop.md "While a player is in a cutscene"): the sender's game is playing an event (a cutscene or a
// conversation), and the place and the animation in the message are where it started and hold: the last sample before the event,
// sent again every COOP_PLAYERS_EVENT_MS with the counter and the clock moving on. It carries a place, so a message with EVENT needs
// IN_WORLD and not SLOW, and a game that discloses no place (host/oot_coop_players.c place_hidden) sends no EVENT either. Both the
// packer and the parser refuse a message that breaks that, and a flag bit above EVENT: no other bit is read.
enum { COOP_POS_ADULT = 1, COOP_POS_IN_WORLD = 2, COOP_POS_LOADED = 4, COOP_POS_SLOW = 8, COOP_POS_EVENT = 16 };
enum { COOP_SWORD_NONE, COOP_SWORD_KOKIRI, COOP_SWORD_MASTER, COOP_SWORD_BIGGORON, COOP_SWORD_KNIFE, COOP_SWORD_COUNT };
enum { COOP_SHIELD_NONE, COOP_SHIELD_DEKU, COOP_SHIELD_HYLIAN, COOP_SHIELD_MIRROR, COOP_SHIELD_COUNT };
enum { COOP_HAND_SWORD = 1, COOP_HAND_SHIELD = 2, COOP_HAND_MASK = 3 };
// The outfit (v4): the worn tunic, boots and child mask. The ordinary tunic (the Kokiri tunic, also the child's) is 1 and what a
// game with nothing named worn sends is 0; the ordinary boots are 0.
enum { COOP_TUNIC_NONE, COOP_TUNIC_KOKIRI, COOP_TUNIC_GORON, COOP_TUNIC_ZORA, COOP_TUNIC_COUNT };
enum { COOP_BOOTS_NONE, COOP_BOOTS_IRON, COOP_BOOTS_HOVER, COOP_BOOTS_COUNT };
enum { COOP_MASK_NONE, COOP_MASK_KEATON, COOP_MASK_SKULL, COOP_MASK_SPOOKY, COOP_MASK_BUNNY, COOP_MASK_GORON, COOP_MASK_ZORA,
       COOP_MASK_GERUDO, COOP_MASK_TRUTH, COOP_MASK_COUNT };
typedef struct {
    uint32_t pseq;
    uint32_t t_ms;
    uint8_t flags, nslots;
    uint8_t sword, shield, hands;
    uint8_t tunic, boots, mask;
    char area[COOP_POS_TEXT + 1];
    float pos[3], yaw;
    struct { char node[COOP_POS_TEXT + 1]; float frame; } slot[COOP_POS_SLOTS];
    uint16_t health_q, max_health_q; // quarter hearts; max=0 means unknown and requires health=0
} CoopPos;
size_t coop_pos_pack(uint8_t *out, size_t cap, const CoopPos *p);   // 0 when it does not fit cap
int coop_pos_parse(const uint8_t *p, size_t n, CoopPos *out);

// The receiver's counter of one POS sender (a sealed message can arrive more than once: docs/coop.md, "Replay"). A pose is taken only above the
// last one taken from the same member id in the same session, so neither a pose sent again nor one recorded earlier
// in the session moves the puppet back while that sender's poses keep being taken; the first pose of another session
// (another player given the id, the member back in a new session, or a roster that lists an earlier session) starts the
// counter again. After COOP_POS_QUIET_MS with none taken (below), whoever holds the sender's datagrams back that long can
// send its recorded poses of the session again (no secret needed), and they are taken: only the puppet moves. Someone
// with the room's secret can seal a POS in a member's name with a counter far ahead: it becomes the newest pose, so the
// puppet stands where it says (or is hidden, if it names another area) and the member's own poses are kept out until
// nothing was taken from the sender for COOP_POS_QUIET_MS; then the next pose is taken whatever its counter and starts
// the counter again. One forged pose every COOP_POS_QUIET_MS keeps the member's own out while the forger goes on.
// session: the one the roster lists for the member (CoopView). Returns 0 to drop the pose, 1 to take it, 2 to take it
// and drop what was kept of the sender's earlier poses.
#define COOP_POS_QUIET_MS 3000
typedef struct {
    uint64_t session, at_ms;    // the session of the last pose taken, and when it was taken
    uint32_t last;              // its counter
    int any;                    // a pose was taken
} CoopPosSeen;
int coop_pos_fresh(CoopPosSeen *s, uint64_t session, uint32_t pseq, uint64_t now_ms);

// ---- PATH (COOP_K_PATH): what two players say to each other, through the relay, to find a direct UDP path between their
// games, and over that path once it is up. A sealed player message like the others (the relay forwards it and cannot read
// it); the bytes after the kind, little endian:
//   u8 version (COOP_PATH_V1), u8 op, u64 the sender's session, u64 the receiver's session, then by op:
//   HELLO       u8 flags (COOP_PATH_F_*), u8 attempt: "I can do direct paths", sent to a member this player accepted
//   CANDIDATES  u8 attempt, u8[4] ufrag, u8[22] pwd, u8 done, u8 n (at most 8), n x { u8 type, u8 family (4 or 6), u8[16] ip
//               (an IPv4 address in the first four, the rest zero), u16 port, u32 priority }: the ICE credentials of the
//               sender's agent for this pair and every candidate it has gathered, sent again whenever they change; done: the
//               list is complete
//   PROBE, ECHO u32 token, u8 attempt: sent only over the direct path, an ECHO answers the PROBE of its token
//   CLOSE       u8 attempt: the sender gave this attempt up and closed its agent
// Candidates are fields, not SDP text: the game checks each one before it formats the line it hands the ICE library. The
// session and attempt in every message bind it to this pair of joins; a message of another session or attempt is ignored.
enum { COOP_PATH_V1 = 1, COOP_PATH_UFRAG = 4, COOP_PATH_PWD = 22, COOP_PATH_MAX_CANDS = 8 };
enum { COOP_PATH_HELLO = 1, COOP_PATH_CANDIDATES, COOP_PATH_PROBE, COOP_PATH_ECHO, COOP_PATH_CLOSE };
enum { COOP_PATH_F_DIRECT = 1, COOP_PATH_F_HOSTS_RELAY = 2 };   // HELLO flags: can do direct paths; its relay runs on its PC
enum { COOP_CAND_HOST = 1, COOP_CAND_SRFLX = 2 };
typedef struct {
    uint8_t type, family, ip[16];
    uint16_t port;
    uint32_t priority;
} CoopCand;
typedef struct {
    uint8_t op, flags, attempt, done, n;
    uint64_t sender, receiver;   // the sessions of the sender and the receiver, as the relay's roster lists them
    uint32_t token;
    char ufrag[COOP_PATH_UFRAG + 1], pwd[COOP_PATH_PWD + 1];
    CoopCand cand[COOP_PATH_MAX_CANDS];
} CoopPathMsg;
size_t coop_path_pack(uint8_t *out, size_t cap, const CoopPathMsg *m);   // 0 when it does not fit cap or m is not a message
int coop_path_parse(const uint8_t *p, size_t n, CoopPathMsg *m);        // 1 when p is exactly one message of a known op

// ---- BUILD (COOP_K_BUILD): which co-op version a game speaks, so that two players on builds that do not match are told so in words
// and who has to update, and no message crosses between them (docs/coop.md, "Co-op version"). A sealed player message like the others,
// owned by the session (host/coop.c): no layer sends or takes it. The relay forwards it and cannot read it, and never needs to know it.
// The bytes after the kind, little endian:
//   u8 format (COOP_BUILD_V1), u16 the co-op version, u8 label length (<= COOP_BUILD_LABEL_MAX), the label: the name of the test build
//   players know this game by ("r25"), letters, digits and . - _ + only: it is shown to the other player, and nothing else of it is.
//   then, from version 2 on, the digest of the RomFS mods this game plays with (below): u8 format (COOP_MODS_V1), u8 count, u8 shown, u64 whole,
//   and for each of the first `shown` mods u8 name length, the name, u32 hash. A BUILD that ends after the label says nothing of mods: a game that is
//   still hashing its mods sends it that way, and a game before version 2 never sent more.
// A later build only appends fields after the label (and after the mods block); a parser takes the fields it knows and ignores the rest, and any
// format byte from 1 up, so that a game of this build can always read what a newer one says about itself. A message with no number (0), a label
// longer than the limit or cut short is refused; a label with another character keeps its number and loses its text; a mods block that is cut
// short or does not hold what it says is none (the number and the label stand).
// A game sends it to every member when it joins or a member joins and again every two seconds; the receiver judges the number against its
// own (coop_build_judge), and until a member's number has matched its own nothing crosses between the two games but BUILD (and BYE).
// Every build before the gate sends none: what a game that has been heard and sends no number is, is COOP_COMPAT_NONE (an older build), after a
// wait (host/coop.c). COOP_VERSION is not COOP_PROTO: that is the datagram's and the relay's
// (a relay and a client talk only when it is equal), this is what two players' games speak between them.
// COOP_VERSION goes up by one whenever a message of any layer or the way a layer reads one changes, in the commit that changes it, with
// a row in docs/coop.md's table and a new COOP_BUILD_LABEL: tests/test_coop_version.py checks the table ends with the pair below.
enum { COOP_VERSION = 9, COOP_BUILD_V1 = 1, COOP_BUILD_LABEL_MAX = 15, COOP_VERSION_LINE = 72 };
#define COOP_BUILD_LABEL "r26"
#define COOP_BUILD_LAST_UNVERSIONED "r17"   // the newest build that sends no number: how an older one is named in words
// What two numbers say of a pair of games, as the receiver sees it. SAME is 0: a view that nobody judged (a test's, a layer's own) refuses nobody.
// PENDING: the other game's number has not come, and the wait for it is not over; NONE: it sends no number (an older build than the gate).
// MODS: the co-op version is the same and the two games play with other RomFS mods (below).
enum { COOP_COMPAT_SAME, COOP_COMPAT_PENDING, COOP_COMPAT_OLDER, COOP_COMPAT_NEWER, COOP_COMPAT_NONE, COOP_COMPAT_MODS };

// ---- the mods digest (docs/coop.md, "Mods"): what a game says, in BUILD, of the RomFS mods it plays with, so that two players with other mods
// are told so, in words, and who has which. It holds names and hashes of the mods and nothing of their files: a name is the folder's name (letters,
// digits and what a screen may be given; the others are changed to ?), a hash covers a mod's files (their paths, sizes and bytes) and no path of this PC.
// `whole` is the 64 bits of BLAKE2b-128 over COOP_MODS_DOMAIN and, for each mod by its full name in lower case, the name and the mod's 128-bit hash:
// two games play with the same mods when it is the same, whatever the digests' lists say; the first COOP_MODS_MAX mods (by name) are listed with a
// 32-bit hash each for the words (`count` is how many mods there are, at most 255, `shown` how many are listed).
enum { COOP_MODS_V1 = 1, COOP_MODS_MAX = 12, COOP_MODS_NAME_MAX = 23, COOP_MODS_BLOCK_MAX = 11 + COOP_MODS_MAX * (1 + COOP_MODS_NAME_MAX + 4),
       COOP_BUILD_BYTES = 4 + COOP_BUILD_LABEL_MAX + COOP_MODS_BLOCK_MAX };
#define COOP_MODS_DOMAIN "longshot co-op mods 1"
typedef struct {
    char name[COOP_MODS_NAME_MAX + 1];
    uint32_t hash;
} CoopModEntry;
typedef struct {
    uint8_t known;     // 0: this game has not said (it is still hashing, or the message holds none)
    uint8_t count, shown;
    uint64_t whole;
    CoopModEntry mod[COOP_MODS_MAX];
} CoopMods;
// One mod as the producer (host/coop_mods.c) has it: its full name as the loader has it (folders below the mods folder joined with '/') and its hash.
typedef struct {
    char name[256];
    uint8_t hash[16];
} CoopModSum;
// The digest of n mods (sorted here by name, in place); n 0 is the digest of a game with no mods.
void coop_mods_finish(CoopMods *out, CoopModSum *sums, size_t n);
void coop_mods_empty(CoopMods *out);
// A mod's name as the wire says it: the last folder of its name, at most COOP_MODS_NAME_MAX characters, a control character or a byte above 0x7E as ?, a
// double quote as '. The length (at least 1: "?" for an empty name).
size_t coop_mods_name(char *out, size_t cap, const char *name);
// SAME when both digests are known and equal, MODS when they differ, PENDING when either is not known.
int coop_mods_judge(const CoopMods *mine, const CoopMods *theirs);
typedef struct {
    uint16_t version;
    char label[COOP_BUILD_LABEL_MAX + 1];
    CoopMods mods;
} CoopBuild;
// 0 when the message is not sendable (no number, a label longer than the limit or with a character the receiver would drop, a digest that lists more mods than
// it counts or than the limit or names one the receiver would change) or does not fit cap. A digest that is not known is left out.
size_t coop_build_pack(uint8_t *out, size_t cap, const CoopBuild *b);
// 1 when p is a BUILD (see above): *b has the number and the label ("" when it holds anything else than the allowed characters) and the digest (known 0 when
// there is none or it is malformed; a name is changed as coop_mods_name does).
int coop_build_parse(const uint8_t *p, size_t n, CoopBuild *b);
// SAME, OLDER (theirs is lower than mine) or NEWER; NONE when theirs is 0.
int coop_build_judge(unsigned mine, unsigned theirs);
// 1 for the verdicts that refuse a pair (OLDER, NEWER, NONE): what a notice and the words are for. Until the verdict is SAME the layers above the
// session are given nothing of the member and send it nothing (PENDING included).
static inline int coop_compat_refused(int compat) { return compat == COOP_COMPAT_OLDER || compat == COOP_COMPAT_NEWER || compat == COOP_COMPAT_NONE || compat == COOP_COMPAT_MODS; }
// The words for a refused pair, as one player reads them: line1 and line2 are what the Co-op tab shows (each at most COOP_VERSION_LINE characters
// for any name a game can have and any label), full is both sentences, for the log. name: the other player's (COOP_NAME_MAX bytes at most
// are taken); label: its build's (NULL or "" for none; ignored for COOP_COMPAT_NONE, which is COOP_BUILD_LAST_UNVERSIONED and "or earlier").
// 1, or 0 for a verdict that refuses nothing or is not about the version (COOP_COMPAT_MODS: coop_mods_words).
typedef struct {
    char line1[COOP_VERSION_LINE + 8], line2[COOP_VERSION_LINE + 8], full[224];
} CoopVersionWords;
int coop_version_words(int compat, const char *name, const char *label, CoopVersionWords *out);
// The words for two games that play with other mods, as the player of `mine` reads them: line1 says what the other player (name) has that this one has not or
// has otherwise ("Bob has "Clawshot-seed-17"; you have "Clawshot-seed-16"."), line2 what to do ("Both players need exactly the same mods, files included."),
// each at most COOP_VERSION_LINE characters for any names (a mod's name is cut to fit, with two dots). 1 when both digests are known and differ, else 0.
// A mod is named as missing only when the digest of the game it is missing from lists all its mods.
int coop_mods_words(const CoopMods *mine, const CoopMods *theirs, const char *name, CoopVersionWords *out);
