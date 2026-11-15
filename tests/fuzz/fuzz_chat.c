// Fuzz harness: co-op chat and notices (host/coop_chat.c and the thread-safe adapter host/coop_chat_runtime.c): the chat packet a
// member sends as a reliable event, the text cleaning shared with the menu's editor, the room's view and offer that decide who may
// speak, the item and song notices that follow a shared flag, the rate limit and history, and the feed the renderer draws.
//
// Input: a settings byte, then operations until the input ends or 200 are done:
//    0 room      the consent owner publishes a view of the room and an offer (members, sessions, names, keys, whether each was
//                heard, removed or accepted under another name, the signed rules with or without chat, the epoch) and a mask of
//                the members accepted
//    1 receive   a chat event reaches the adapter's handler: a packet made from fields (version, epoch, sequence, length, text) or
//                bytes as they are, from a member and session the input names
//    2 send      the player types a line (the text is bytes, cut at a NUL) and sends it; what was queued then comes back as a packet
//                of a member (a round trip through the other side's receiver)
//    3 command   mute a member, set the notices mode
//    4 shared    a shared flag raised by a member: an item or song, with a hash that names an item or not
//    5 scene     the game says whether a scene is safe for the feed
//    6 clock     the clock goes on
//    7 feed      the renderer asks for the feed
//    8 text      bytes into the text cleaner: the result is clean UTF-8, within the cap, with no control character
// Checked: the cleaned text has no control, bidirectional or private-use-end code point, is strict UTF-8 and fits; a feed has at most
// 4 lines, each with a NUL-terminated name and text of clean UTF-8, from a member 1..8 that is not muted; a packet the sender made
// is one the receiver reads back to the text the sender cleaned; and AddressSanitizer and UBSan watch every access.
#include <string.h>

#include "../../host/coop_chat.c"
#include "../../host/coop_chat_runtime.c"
#include "fuzz_common.h"

// what coop.c would be asked (the chat adapter registers a handler, asks who is present and queues an event)
static CoopEventFn event_fn;
static uint32_t present_mask;
static int send_result = COOP_EVENT_QUEUED;
static uint8_t queued[COOP_CHAT_PACKET + 8];
static size_t queued_n;
int coop_on_event(uint8_t kind, CoopEventFn fn, void *user) {
    (void)user;
    FZ_REQUIRE(kind == COOP_K_CHAT, "the adapter handles chat only");
    event_fn = fn;
    return 1;
}
int coop_member_present(int member) { return member >= 1 && member <= COOP_MAX_MEMBERS && (present_mask >> member & 1); }
int coop_send_event(int member, uint8_t kind, const void *bytes, size_t n) {
    FZ_REQUIRE(member == 0 && kind == COOP_K_CHAT && n <= COOP_CHAT_PACKET, "a chat event goes to everyone, at most one packet (%zu)", n);
    if (send_result != COOP_EVENT_QUEUED) return send_result;
    memcpy(queued, bytes, n), queued_n = n;
    return COOP_EVENT_QUEUED;
}

// strict UTF-8 without the code points the cleaner removes; written here again, apart from coop_chat_text.h's
static int clean_text(const uint8_t *s, size_t n) {
    for (size_t i = 0; i < n;) {
        uint32_t c = s[i], len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (!len || i + len > n) return 0;
        uint32_t v = len == 1 ? c : c & (0xFFu >> (len + 1));
        for (uint32_t k = 1; k < len; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return 0;
            v = v << 6 | (s[i + k] & 0x3F);
        }
        static const uint32_t least[5] = {0, 0, 0x80, 0x800, 0x10000};
        if (len > 1 && v < least[len]) return 0;
        if ((v >= 0xD800 && v <= 0xDFFF) || v > 0x10FFFF || v < 0x20 || (v >= 0x7F && v <= 0x9F)) return 0;
        if ((v >= 0x200B && v <= 0x200F) || (v >= 0x2028 && v <= 0x202E) || (v >= 0x2060 && v <= 0x206F) || v == 0x61C || v == 0xFEFF) return 0;
        if ((v >= 0xFDD0 && v <= 0xFDEF) || (v & 0xFFFF) == 0xFFFE || (v & 0xFFFF) == 0xFFFF) return 0;
        i += len;
    }
    return 1;
}

static uint64_t now_ms_local;
static CoopView view;
static CoopOffer offer;
static uint32_t accepted_mask;

static void check_clean(const uint8_t *in, size_t n) {
    char out[HOS_COOP_CHAT_BYTES + 1];
    size_t k = coop_text_clean(out, sizeof out, in, n);
    FZ_REQUIRE(k <= HOS_COOP_CHAT_BYTES && out[k] == 0 && strlen(out) == k, "cleaned text of %zu bytes", k);
    FZ_REQUIRE(clean_text((const uint8_t *)out, k), "cleaned text is clean: ");
    if (k) FZ_REQUIRE(out[0] != ' ' && out[k - 1] != ' ', "cleaned text has no space at its ends");
    char again[HOS_COOP_CHAT_BYTES + 1];
    FZ_REQUIRE(coop_text_clean(again, sizeof again, (const uint8_t *)out, k) == k && !memcmp(again, out, k + 1), "cleaning twice is cleaning once");
    char small[8];
    k = coop_text_clean(small, sizeof small, in, n);
    FZ_REQUIRE(k < sizeof small && small[k] == 0, "text cleaned into 8 bytes fits");
}

static void op_room(FzIn *f) {
    uint8_t sel = fz_u8(f);
    memset(&view, 0, sizeof view), memset(&offer, 0, sizeof offer);
    view.state = (CoopState)(sel & 3 ? (sel & 3) + 1 : COOP_LEFT);   // joined (3), reconnecting (4), connecting (2) or left (1)
    view.self = 1 + fz_u8(f) % COOP_MAX_MEMBERS;
    view.session = sel & 4 ? fz_u64(f) : 0x100 + (uint64_t)view.self;
    size_t nl = fz_blob(f, view.name, COOP_NAME_MAX);
    view.name[nl] = 0;
    view.n = 1 + (int)(fz_u8(f) % COOP_MAX_MEMBERS);
    for (int i = 0; i < view.n; i++) {
        uint8_t m = fz_u8(f);
        view.member[i].id = i == 0 ? (uint8_t)view.self : (uint8_t)(1 + (m >> 4) % COOP_MAX_MEMBERS);
        view.member[i].session = m & 1 ? 0x200 + (uint64_t)i : 0x100 + (uint64_t)view.member[i].id;
        if (i == 0) view.member[i].session = view.session;
        view.member[i].away = m >> 1 & 1;
        size_t k = fz_blob(f, view.member[i].name, COOP_NAME_MAX);
        view.member[i].name[k] = 0;
    }
    offer.accepted = sel >> 3 & 1, offer.disagree = sel >> 4 & 1, offer.unidentified = sel >> 5 & 1;
    offer.token = 1, offer.rules.epoch = fz_u8(f) & 7;
    if (!(sel & 0x40)) coop_feature_set(&offer.rules, COOP_RULE_SOCIAL, sel & 0x80 ? COOP_SOCIAL_CHAT : 0);
    offer.n = (int)(fz_u8(f) % (COOP_MAX_MEMBERS + 1));
    for (int i = 0; i < offer.n; i++) {
        uint8_t m = fz_u8(f);
        offer.member[i].id = (m >> 4) % 9 ? (int)((m >> 4) % 9) : 1 + i;
        offer.member[i].heard = m & 1, offer.member[i].removed = m >> 1 & 1;
        snprintf(offer.member[i].key, sizeof offer.member[i].key, "%s", m & 4 ? "1111-2222-3333-4444" : "");
        if (m & 8) snprintf(offer.member[i].accepted_as, sizeof offer.member[i].accepted_as, "%s", "Other");
        size_t k = fz_blob(f, offer.member[i].name, COOP_NAME_MAX);
        offer.member[i].name[k] = 0;
    }
    accepted_mask = fz_u16(f) & 0x1FF;
    present_mask = fz_u16(f) & 0x1FF;
    if (sel & 0x10 && sel & 0x20 && sel & 0x40) hos_coop_chat_room(NULL, NULL, 0);
    else hos_coop_chat_room(&view, sel & 0x40 && sel & 8 ? NULL : &offer, accepted_mask);
}

static void op_receive(FzIn *f) {
    uint8_t sel = fz_u8(f);
    int from = sel & 8 ? (int)(fz_u8(f) % 10) : 1 + (view.self % COOP_MAX_MEMBERS);
    uint64_t session = sel & 16 ? fz_u64(f) : 0x100 + (uint64_t)from;
    uint8_t packet[COOP_CHAT_PACKET + 64];
    size_t n;
    if (sel & 1) {
        n = fz_blob(f, packet, sizeof packet);
    } else {
        uint8_t text[HOS_COOP_CHAT_BYTES + 16];
        size_t tl = fz_blob(f, text, sizeof text);
        if (sel & 2) tl = tl % (HOS_COOP_CHAT_BYTES + 1);
        packet[0] = sel & 4 ? fz_u8(f) : 1;
        uint32_t epoch = sel & 32 ? fz_u32(f) : offer.rules.epoch;
        uint64_t seq = sel & 64 ? fz_u64(f) : 1 + (fz_u8(f) & 31);
        for (int i = 0; i < 4; i++) packet[1 + i] = (uint8_t)(epoch >> 8 * i);
        for (int i = 0; i < 8; i++) packet[5 + i] = (uint8_t)(seq >> 8 * i);
        size_t declared = sel & 128 ? fz_u16(f) : tl;
        packet[13] = (uint8_t)declared, packet[14] = (uint8_t)(declared >> 8);
        memcpy(packet + COOP_CHAT_HEAD, text, tl);
        n = COOP_CHAT_HEAD + tl;
    }
    if (event_fn) event_fn(from, session, 1, packet, n, NULL);
}

static void op_send(FzIn *f) {
    uint8_t sel = fz_u8(f);
    char text[HOS_COOP_CHAT_BYTES + 32];
    size_t n = fz_blob(f, text, sizeof text - 1);
    text[n] = 0;
    send_result = sel & 1 ? COOP_EVENT_FULL : COOP_EVENT_QUEUED;
    queued_n = 0;
    int ok = hos_coop_chat_command(HOS_COOP_CHAT_SEND, text, 0);
    if (ok && queued_n) {
        FZ_REQUIRE(queued_n > COOP_CHAT_HEAD && queued_n <= COOP_CHAT_PACKET && queued[0] == 1, "the packet sent is a chat packet of %zu bytes", queued_n);
        FZ_REQUIRE(clean_text(queued + COOP_CHAT_HEAD, queued_n - COOP_CHAT_HEAD), "and carries clean text");
        FZ_REQUIRE(queued[13] + (queued[14] << 8) == (int)(queued_n - COOP_CHAT_HEAD), "and says its own length");
        if (sel & 2 && event_fn) {   // the packet as another member's (its sequence is above the last, its epoch the same)
            int from = 1 + (view.self % COOP_MAX_MEMBERS);
            event_fn(from, 0x100 + (uint64_t)from, 2, queued, queued_n, NULL);
        }
    }
}

static void op_feed(void) {
    MkwVkCoopFeed feed;
    memset(&feed, 0xAA, sizeof feed);
    int on = hos_coop_feed(&feed);
    if (!on) return;
    FZ_REQUIRE(feed.count >= 0 && feed.count <= HOS_COOP_FEED_LINES, "a feed of %d lines", feed.count);
    for (int i = 0; i < feed.count; i++) {
        const MkwVkCoopFeedLine *l = &feed.line[i];
        FZ_REQUIRE(l->kind <= HOS_COOP_FEED_ITEM && l->member >= 1 && l->member <= COOP_MAX_MEMBERS, "a line of kind %u from member %u", l->kind, l->member);
        size_t nl = strnlen(l->name, sizeof l->name), tl = strnlen(l->text, sizeof l->text);
        FZ_REQUIRE(nl < sizeof l->name && tl < sizeof l->text, "a feed line's name and text end with a NUL");
        if (l->kind == HOS_COOP_FEED_CHAT) FZ_REQUIRE(clean_text((const uint8_t *)l->text, tl), "a chat line is clean text");
        FZ_REQUIRE(!(feed.muted >> l->member & 1), "a line of muted member %u is shown", l->member);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FzIn f = fz_in(data, size);
    uint8_t cfg = fz_u8(&f);
    fz_now_ns = 5000ull * 1000000u;
    hos_coop_chat_start();
    coop_chat_init(&chat);
    chat.notices = cfg % 3;
    memset(&view, 0, sizeof view), memset(&offer, 0, sizeof offer);
    present_mask = 0x1FF, accepted_mask = 0, send_result = COOP_EVENT_QUEUED;
    __atomic_store_n(&active, 0, __ATOMIC_RELEASE);
    hos_coop_chat_scene(cfg >> 2 & 1);
    hos_coop_chat_room(NULL, NULL, 0);
    for (int ops = 0; ops < 200 && fz_left(&f); ops++) {
        switch (fz_u8(&f) % 9) {
        case 0: op_room(&f); break;
        case 1: op_receive(&f); break;
        case 2: op_send(&f); break;
        case 3: {
            uint8_t a = fz_u8(&f);
            hos_coop_chat_command(a & 1 ? HOS_COOP_CHAT_MUTE : HOS_COOP_CHAT_NOTICES, NULL, (uint32_t)fz_u8(&f) % 11);
            break;
        }
        case 4: {
            uint8_t a = fz_u8(&f);
            uint32_t hash = a & 1 ? fz_u32(&f) : 0;
            if (!(a & 1)) {   // an item the notices name: its label's hash is known to the chat's own table
                uint32_t pick = fz_u8(&f);
                for (size_t i = 0; i < sizeof items / sizeof *items; i++)
                    if (i == pick % (sizeof items / sizeof *items)) hash = items[i].hash;
            }
            hos_coop_chat_shared((int)(fz_u8(&f) % 10), a & 2 ? fz_u64(&f) : 0x100 + (uint64_t)(a >> 4), a >> 2 & 3, hash, a & 0x40 ? 1u : fz_u8(&f) % 3, NULL);
            break;
        }
        case 5: hos_coop_chat_scene(fz_u8(&f) & 1); break;
        case 6: {
            uint8_t a = fz_u8(&f);
            fz_advance_ms((uint64_t)(a & 0x7F) * (a & 0x80 ? 100u : 10u));
            break;
        }
        case 7: op_feed(); break;
        default: {
            uint8_t raw[HOS_COOP_CHAT_BYTES + 40];
            size_t n = fz_blob(&f, raw, sizeof raw);
            check_clean(raw, n);
            break;
        }
        }
        op_feed();
    }
    (void)now_ms_local;
    return 0;
}
