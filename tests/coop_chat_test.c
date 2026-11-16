/* Authored packets, identities and progress flags; no game, files or socket. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "coop_chat.c"
#include "coop_net.h"

static CoopView view;
static CoopOffer offer;
static uint64_t clock_ms = 10000;
static uint8_t packet[COOP_CHAT_PACKET];
static size_t packet_n;
static CoopEventFn event_fn;
static int accepted = 1, present = 1, queued = 1, sends;
uint64_t coop_now_ns(void) { return clock_ms * 1000000; }
void coop_once(CoopOnce *o, void (*fn)(void *), void *arg) { static int done; (void)o; if (!done) { done = 1; fn(arg); } }
void coop_lock_init(CoopLock *l) { (void)l; }
void coop_lock(CoopLock *l) { (void)l; }
void coop_unlock(CoopLock *l) { (void)l; }
int hos_ini_option(const char *key, int otherwise) { assert(!strcmp(key, "coop_notices")); return otherwise; }
int coop_on_event(uint8_t kind, CoopEventFn fn, void *user) { assert(kind == COOP_K_CHAT && !user); event_fn = fn; return 1; }
int coop_member_accepted(int member) { return accepted && member == 2; }
int coop_member_present(int member) { return present && member == 2; }
int coop_send_event(int member, uint8_t kind, const void *bytes, size_t n) {
    assert(member == 0 && kind == COOP_K_CHAT && n <= sizeof packet);
    if (!queued) return COOP_EVENT_FULL;
    memcpy(packet, bytes, n); packet_n = n; sends++;
    return COOP_EVENT_QUEUED;
}
static void setup(CoopChat *s) {
    coop_chat_init(s);
    memset(&view, 0, sizeof view); memset(&offer, 0, sizeof offer);
    view.state = COOP_JOINED; view.self = 1; view.session = 101; view.n = 2;
    strcpy(view.name, "Alice");
    view.member[0].id = 1; view.member[0].session = 101;
    view.member[1].id = 2; view.member[1].session = 202;
    offer.accepted = 1; offer.token = 3; offer.rules.epoch = 4; offer.n = 1;
    assert(coop_feature_set(&offer.rules, COOP_RULE_SOCIAL, COOP_SOCIAL_CHAT));
    offer.member[0].id = 2; offer.member[0].heard = 1;
    strcpy(offer.member[0].name, "Bob"); strcpy(offer.member[0].key, "1111-2222-3333-4444");
    coop_chat_room(s, &view, &offer, 4, clock_ms);
    assert(s->enabled && s->permission && s->members == 4);
}
static size_t message(uint64_t sequence, const void *text, size_t n) {
    assert(n <= HOS_COOP_CHAT_BYTES);
    packet[0] = 1; write_le(packet + 1, 4, 4); write_le(packet + 5, sequence, 8); write_le(packet + 13, n, 2);
    memcpy(packet + COOP_CHAT_HEAD, text, n);
    return packet_n = n + COOP_CHAT_HEAD;
}
static void text_cases(void) {
    char out[HOS_COOP_CHAT_BYTES + 1];
    const char *good = "héllo 世界";
    assert(coop_text_clean(out, sizeof out, (const uint8_t *)good, strlen(good)) == strlen(good));
    assert(!strcmp(good, out));
    const uint8_t bad[][4] = {{0x80}, {0xc0, 0xaf}, {0xe0, 0x80, 0xaf}, {0xed, 0xa0, 0x80}, {0xf4, 0x90, 0x80, 0x80}, {0xf5, 0x80, 0x80, 0x80}, {0xe2, 0x82}};
    const unsigned lengths[] = {1,2,3,3,4,4,2};
    for (unsigned i = 0; i < sizeof lengths / sizeof *lengths; i++) assert(!coop_text_clean(out, sizeof out, bad[i], lengths[i]));
    const char controls[] = " \nA\t\177\302\205\342\200\256B\342\201\246\357\273\277 ";
    assert(coop_text_clean(out, sizeof out, (const uint8_t *)controls, sizeof controls - 1) == 2 && !strcmp(out, "AB"));
    char big[HOS_COOP_CHAT_BYTES + 2]; memset(big, 'x', sizeof big);
    assert(coop_text_clean(out, sizeof out, (uint8_t *)big, HOS_COOP_CHAT_BYTES) == HOS_COOP_CHAT_BYTES);
    assert(!coop_text_clean(out, sizeof out, (uint8_t *)big, HOS_COOP_CHAT_BYTES + 1));
    assert(!out[0]);   /* a refusal for size leaves an empty string, not the text the buffer held before */
    char small[4]; memset(small, 'x', sizeof small);
    assert(!coop_text_clean(small, sizeof small, (const uint8_t *)"abcd", 4) && !small[0]);
    assert(!coop_text_clean(small, sizeof small, NULL, 0) && !small[0]);
    assert(!coop_text_clean(out, sizeof out, (const uint8_t *)" \n ", 3));
    puts("PASS chat-text: UTF-8, malformed encodings, controls/bidi, exact byte cap, empty refusal");
}
static void wire_cases(void) {
    CoopChat s; setup(&s); MkwVkCoopFeed feed;
    message(1, "valid", 5);
    assert(!coop_chat_receive(&s, 2, 202, packet, COOP_CHAT_HEAD, 12000));
    assert(!coop_chat_receive(&s, 2, 202, packet, COOP_CHAT_PACKET + 1, 12000));
    packet[0] = 2; assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 12000));
    packet[0] = 1; packet[1] = 5; assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 12000));
    message(0, "valid", 5); assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 12000));
    message(1, "valid", 5); packet[13] = 6;
    assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 12000));
    packet[13] = 5; assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 14000)); /* malformed stays consumed */
    const uint8_t malformed[] = {0xed, 0xa0, 0x80};
    message(2, malformed, sizeof malformed);
    assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 15000));
    const char cleanable[] = "hé\n\t\342\200\256llo";
    message(3, cleanable, sizeof cleanable - 1);
    assert(coop_chat_receive(&s, 2, 202, packet, packet_n, 17000));
    assert(coop_chat_snapshot(&s, &feed, 17000, 1) && !strcmp(feed.line[0].text, "héllo"));
    char boundary[HOS_COOP_CHAT_BYTES]; memset(boundary, 'x', sizeof boundary);
    message(4, boundary, sizeof boundary);
    assert(coop_chat_receive(&s, 2, 202, packet, packet_n, 19000));
    assert(coop_chat_snapshot(&s, &feed, 19000, 1) && strlen(feed.line[0].text) == sizeof boundary);
    assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 100000)); /* no silence reset */
    puts("PASS chat-wire: version/epoch/sequence/length refusals, malformed UTF-8 consumed, controls cleaned, exact maximum and delayed replay");
}

static void receive_cases(void) {
    CoopChat s; setup(&s);
    MkwVkCoopFeed feed;
    size_t n = message(1, "hello", 5);
    assert(!coop_chat_receive(&s, 0, 202, packet, n, 12000));
    assert(!coop_chat_receive(&s, 2, 999, packet, n, 12000));
    assert(!coop_chat_receive(&s, 3, 303, packet, n, 12000));
    assert(coop_chat_receive(&s, 2, 202, packet, n, 12000));
    assert(!coop_chat_receive(&s, 2, 202, packet, n, 15000));
    message(2, "fast", 4); assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 12001));
    assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 15000)); /* rate rejection consumed */
    assert(coop_chat_mute(&s, 2));
    message(3, "muted", 5); assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 18000));
    assert(coop_chat_snapshot(&s, &feed, 18000, 1) && !feed.count && feed.muted == 4);
    assert(coop_chat_mute(&s, 2));
    assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 20000));
    assert(!coop_chat_mute(&s, 1) && !coop_chat_mute(&s, 9));
    offer.accepted = 0; coop_chat_room(&s, &view, &offer, 0, 21000);
    message(4, "declined", 8); assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 22000));
    assert(!coop_chat_snapshot(&s, &feed, 22000, 1) && !feed.count && !feed.can_chat);
    offer.accepted = 1; coop_chat_room(&s, &view, &offer, 4, 23000);
    message(1, "replay", 6); assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 24000));
    message(5, "fresh", 5); assert(coop_chat_receive(&s, 2, 202, packet, packet_n, 24000));
    offer.rules.epoch++; assert(coop_feature_set(&offer.rules, COOP_RULE_NAMES, 1)); coop_chat_room(&s, &view, &offer, 4, 25000);
    message(6, "old rules", 9); assert(!coop_chat_receive(&s, 2, 202, packet, packet_n, 26000));
    assert(coop_chat_snapshot(&s, &feed, 26000, 1) && !feed.count);   /* other rules: the lines of the old ones go */
    offer.rules.features.count = 0; coop_chat_room(&s, &view, &offer, 4, 27000);
    assert(!s.permission && !coop_chat_prepare(&s, "no permission", packet, 28000));
    assert(!coop_feature_set(&offer.rules, COOP_RULE_SOCIAL, 2));
    puts("PASS chat-admission: unaccepted/declined/session/rule refusal, mute, duplicate/replay and consumed rate refusals");
}
/* The user's decision of 15 November: friends already accepted stay chat partners while the room's members change. The host gives the chat
   the room's terms and the members this player accepted; a newcomer is in the view and the offer but not in that mask. */
static void keep_cases(void) {
    CoopChat s; setup(&s); MkwVkCoopFeed feed;
    size_t n = message(1, "hello", 5);
    assert(coop_chat_receive(&s, 2, 202, packet, n, 12000));
    assert(coop_chat_snapshot(&s, &feed, 12000, 1) && feed.count == 2 && feed.line[0].kind == HOS_COOP_FEED_CHAT);
    /* C appears and has not said who it is: in the view, in the offer, in no mask; nothing is said of it, nothing of B's is lost */
    view.n = 3; view.member[2].id = 3; view.member[2].session = 303;
    offer.n = 2; offer.member[1].id = 3;
    coop_chat_room(&s, &view, &offer, 4, 13000);
    assert(s.enabled && s.permission && s.members == 4 && s.peer[2].accepted && !s.peer[3].accepted);
    assert(coop_chat_snapshot(&s, &feed, 13000, 1) && feed.count == 2 && feed.members == 4 && feed.can_chat);
    message(2, "from C", 6); assert(!coop_chat_receive(&s, 3, 303, packet, packet_n, 15000));
    n = message(2, "still here", 10); assert(coop_chat_receive(&s, 2, 202, packet, n, 15000));
    /* C says who it is: pending, still no partner */
    offer.member[1].heard = 1; strcpy(offer.member[1].name, "Carol"); strcpy(offer.member[1].key, "5555-6666-7777-8888");
    coop_chat_room(&s, &view, &offer, 4, 16000);
    assert(s.members == 4 && !s.peer[3].accepted);
    message(3, "from C again", 12); assert(!coop_chat_receive(&s, 3, 303, packet, packet_n, 18000));
    assert(coop_chat_snapshot(&s, &feed, 16000, 1) && feed.count == 3);
    /* the maker admits C to the pools: the charter's epoch moves and the rules do not. The lines stay, and B's messages carry the new tag */
    offer.rules.epoch++; coop_chat_room(&s, &view, &offer, 4, 17000);
    assert(s.enabled && s.permission && coop_chat_snapshot(&s, &feed, 17000, 1) && feed.count == 3);
    n = message(4, "after the admission", 19); write_le(packet + 1, offer.rules.epoch, 4);
    assert(coop_chat_receive(&s, 2, 202, packet, n, 20000));
    n = message(5, "old tag", 7);   /* (the tag of the epoch before the admission) */
    assert(!coop_chat_receive(&s, 2, 202, packet, n, 22000));
    /* this player accepts C: it joins the chat, once, and B is not announced again */
    const int before = s.count;
    coop_chat_room(&s, &view, &offer, 4 | 8, 23000);
    assert(s.members == (4 | 8) && s.peer[3].accepted && s.peer[2].accepted && s.count == before + 1);
    assert(coop_chat_snapshot(&s, &feed, 23000, 1) && feed.line[0].kind == HOS_COOP_FEED_JOIN && feed.line[0].member == 3);
    n = message(6, "hi from C", 9); write_le(packet + 1, offer.rules.epoch, 4); write_le(packet + 5, 1, 8);
    assert(coop_chat_receive(&s, 3, 303, packet, n, 25000));
    /* B leaves: the others see it, and C stays a partner */
    view.n = 2, view.member[1] = view.member[2], offer.n = 1, offer.member[0] = offer.member[1];
    coop_chat_room(&s, &view, &offer, 8, 27000);
    assert(s.enabled && s.permission && s.members == 8 && s.peer[3].accepted && !s.peer[2].present);
    assert(coop_chat_snapshot(&s, &feed, 27000, 1) && feed.line[0].kind == HOS_COOP_FEED_LEFT && feed.line[0].member == 2);
    /* a change of the rules or of a permission still takes it all: the lines, the partners */
    assert(coop_feature_set(&offer.rules, COOP_RULE_SOCIAL, 0));
    coop_chat_room(&s, &view, &offer, 8, 28000);
    assert(!s.permission && !coop_chat_prepare(&s, "no permission", packet, 29000));
    assert(coop_chat_snapshot(&s, &feed, 29000, 1) && !feed.count);
    puts("PASS chat-keep: a newcomer (silent, identified, admitted, accepted) and a leave leave the other partners and the lines alone; other rules take them");
}
static void history_notices(void) {
    CoopChat s; setup(&s); MkwVkCoopFeed feed;
    assert(coop_chat_snapshot(&s, &feed, clock_ms, 1) && feed.count == 1 && feed.line[0].kind == HOS_COOP_FEED_JOIN);
    view.member[1].away = 1; coop_chat_room(&s, &view, &offer, 4, 12000);
    assert(coop_chat_snapshot(&s, &feed, 12000, 1) && feed.line[0].kind == HOS_COOP_FEED_LOST);
    view.member[1].away = 0; coop_chat_room(&s, &view, &offer, 4, 14000);
    assert(coop_chat_snapshot(&s, &feed, 14000, 1) && feed.line[0].kind == HOS_COOP_FEED_BACK);
    const uint32_t item = first_get_hash("Weapon_Range_SlingShot");
    assert(!strcmp(coop_chat_item_label(item), "Fairy Slingshot"));
    coop_chat_shared(&s, 2, 202, COOP_CAT_ITEMS, item, 1, 16000);
    assert(coop_chat_snapshot(&s, &feed, 16000, 1) && feed.line[0].kind == HOS_COOP_FEED_ITEM && !strcmp(feed.line[0].text, "Fairy Slingshot"));
    coop_chat_shared(&s, 2, 202, COOP_CAT_SONGS, first_get_hash("Item_Melody_TimeSong"), 1, 18000);
    assert(coop_chat_snapshot(&s, &feed, 18000, 1) && !strcmp(feed.line[0].text, "Song of Time"));
    assert(coop_chat_notices(&s, 1) && !coop_chat_notices(&s, 3));
    coop_chat_shared(&s, 2, 202, COOP_CAT_ITEMS, item, 1, 20000);
    assert(coop_chat_snapshot(&s, &feed, 20000, 1) && !feed.count);
    view.n = 1; offer.n = 0; coop_chat_room(&s, &view, &offer, 0, 22000);
    assert(coop_chat_snapshot(&s, &feed, 22000, 1) && feed.line[0].kind == HOS_COOP_FEED_LEFT);
    setup(&s); assert(coop_chat_notices(&s, 0));
    for (unsigned i = 0; i < 30; i++) {
        size_t n = message(i + 1, "latest", 6);
        assert(coop_chat_receive(&s, 2, 202, packet, n, 30000 + i * 1500));
    }
    assert(s.count == COOP_CHAT_HISTORY);
    assert(coop_chat_snapshot(&s, &feed, 73500, 1) && feed.count == HOS_COOP_FEED_LINES);
    assert(coop_chat_snapshot(&s, &feed, 73500, 0) && !feed.count && !feed.visible && !feed.can_chat);
    assert(coop_chat_snapshot(&s, &feed, 90000, 1) && !feed.count);
    coop_chat_room(&s, NULL, NULL, 0, 91000);
    assert(!coop_chat_snapshot(&s, &feed, 91000, 1) && !s.count);
    puts("PASS chat-feed: join/left/lost/back/item/song notices, local modes, history/expiry caps, unsafe scene and off");
}
static void version_notices(void) {
    CoopChat s; MkwVkCoopFeed feed;
    coop_chat_init(&s);
    memset(&view, 0, sizeof view); memset(&offer, 0, sizeof offer);
    view.state = COOP_JOINED; view.self = 1; view.session = 101; view.n = 2;
    strcpy(view.name, "Alice");
    view.member[0].id = 1; view.member[0].session = 101;
    view.member[1].id = 2; view.member[1].session = 202; strcpy(view.member[1].name, "Bob");
    /* a pair that matches, or has no verdict yet: no word */
    view.member[1].compat = COOP_COMPAT_PENDING; coop_chat_room(&s, &view, &offer, 0, 10000);
    assert(!coop_chat_snapshot(&s, &feed, 10000, 1));
    view.member[1].compat = COOP_COMPAT_SAME; coop_chat_room(&s, &view, &offer, 0, 10100);
    assert(!coop_chat_snapshot(&s, &feed, 10100, 1) && !feed.count);
    /* the other game is older: two lines, the same words as the tab, though no room was accepted and Bob has no key */
    view.member[1].compat = COOP_COMPAT_OLDER; view.member[1].build_version = 1; strcpy(view.member[1].build, "r18");
    coop_chat_room(&s, &view, &offer, 0, 11000);
    assert(coop_chat_snapshot(&s, &feed, 11000, 1) && feed.count == 2 && feed.visible && !feed.can_chat && !feed.members);
    assert(feed.line[1].kind == HOS_COOP_FEED_VERSION && feed.line[1].member == 2 && !strcmp(feed.line[1].text, "Bob uses an older co-op version (r18)."));
    assert(feed.line[0].kind == HOS_COOP_FEED_VERSION && !strcmp(feed.line[0].text, "Both players need the same Longshot test build; ask them to update."));
    /* said once for a member's session and verdict, whatever the roster does meanwhile; hidden while a scene hides the feed */
    view.version++; coop_chat_room(&s, &view, &offer, 0, 12000); coop_chat_room(&s, &view, &offer, 0, 13000);
    assert(coop_chat_snapshot(&s, &feed, 13000, 1) && feed.count == 2);
    assert(coop_chat_snapshot(&s, &feed, 13000, 0) && !feed.count && !feed.visible);
    /* gone after the life of a notice; then it is not said again for the same session and verdict */
    assert(!coop_chat_snapshot(&s, &feed, 11000 + COOP_CHAT_LIFE_MS, 1) && !feed.count);
    coop_chat_room(&s, &view, &offer, 0, 21000);
    assert(!coop_chat_snapshot(&s, &feed, 21000, 1));
    /* the member's game is replaced by a newer one (another session, another verdict): said again, in the other direction */
    view.member[1].session = 303; view.member[1].compat = COOP_COMPAT_NEWER; strcpy(view.member[1].build, "r19");
    coop_chat_room(&s, &view, &offer, 0, 22000);
    assert(coop_chat_snapshot(&s, &feed, 22000, 1) && feed.count == 2 && !strcmp(feed.line[1].text, "Bob uses a newer co-op version (r19)."));
    assert(!strcmp(feed.line[0].text, "Both players need the same Longshot test build; update your game."));
    /* a verdict that changes for the same session is said again (a late number); one that goes back to matching says nothing */
    view.member[1].compat = COOP_COMPAT_SAME; coop_chat_room(&s, &view, &offer, 0, 40000);
    assert(!coop_chat_snapshot(&s, &feed, 40000, 1));
    view.member[1].compat = COOP_COMPAT_NONE; view.member[1].build[0] = 0; view.member[1].build_version = 0;
    coop_chat_room(&s, &view, &offer, 0, 41000);
    assert(coop_chat_snapshot(&s, &feed, 41000, 1) && !strcmp(feed.line[1].text, "Bob uses an older co-op version (r17 or earlier)."));
    /* Notices Off says nothing, Joins only and Everything say it; a muted member is not a reason to hide a refusal */
    assert(coop_chat_notices(&s, 0));
    assert(!coop_chat_snapshot(&s, &feed, 41000, 1));
    view.member[1].session = 404; coop_chat_room(&s, &view, &offer, 0, 60000);
    assert(!coop_chat_snapshot(&s, &feed, 60000, 1));
    assert(coop_chat_notices(&s, 1));
    view.member[1].session = 505; coop_chat_room(&s, &view, &offer, 0, 61000);
    assert(coop_chat_snapshot(&s, &feed, 61000, 1) && feed.count == 2);
    /* in an accepted room the lines come with the others: the refused member is not one of the room's */
    setup(&s);
    view.member[1].compat = COOP_COMPAT_SAME;
    view.n = 3; view.member[2].id = 3; view.member[2].session = 303; strcpy(view.member[2].name, "Cy");
    view.member[2].compat = COOP_COMPAT_OLDER; strcpy(view.member[2].build, "r18");
    coop_chat_room(&s, &view, &offer, 4, clock_ms + 1000);
    assert(coop_chat_snapshot(&s, &feed, clock_ms + 1000, 1) && feed.count == 3 && feed.can_chat && s.members == 4);
    assert(feed.line[1].kind == HOS_COOP_FEED_VERSION && !strcmp(feed.line[1].text, "Cy uses an older co-op version (r18)."));
    assert(feed.line[2].kind == HOS_COOP_FEED_JOIN);
    /* a room that is left takes them with it */
    coop_chat_room(&s, NULL, NULL, 0, 91000);
    assert(!coop_chat_snapshot(&s, &feed, 91000, 1) && !s.count);
    puts("PASS chat-version: the version gate's two lines, once a session and verdict, without acceptance, hidden by a scene, Notices Off, gone with the room");
}
/* A member that plays with other mods (host/coop.c's gate: COOP_COMPAT_MODS, docs/coop.md "Mods"): the words of the view say who has which, the two lines come
   with no accepted room, once for a session and the words; other words (the member changed its mods and is still refused) are said again. */
static void mods_notices(void) {
    CoopChat s; MkwVkCoopFeed feed;
    coop_chat_init(&s);
    memset(&view, 0, sizeof view); memset(&offer, 0, sizeof offer);
    view.state = COOP_JOINED; view.self = 1; view.session = 101; view.n = 2;
    strcpy(view.name, "Alice");
    view.member[0].id = 1; view.member[0].session = 101;
    view.member[1].id = 2; view.member[1].session = 202; strcpy(view.member[1].name, "Bob");
    view.member[1].compat = COOP_COMPAT_MODS; view.member[1].build_version = 2; strcpy(view.member[1].build, "r19");
    strcpy(view.member[1].mods_line1, "Bob has \"Clawshot-seed-17\"; you have \"Clawshot-seed-16\".");
    strcpy(view.member[1].mods_line2, "Both players need exactly the same mods, files included.");
    coop_chat_room(&s, &view, &offer, 0, 11000);
    assert(coop_chat_snapshot(&s, &feed, 11000, 1) && feed.count == 2 && feed.visible && !feed.can_chat && !feed.members);
    assert(feed.line[1].kind == HOS_COOP_FEED_VERSION && feed.line[1].member == 2 && !strcmp(feed.line[1].text, "Bob has \"Clawshot-seed-17\"; you have \"Clawshot-seed-16\"."));
    assert(feed.line[0].kind == HOS_COOP_FEED_VERSION && !strcmp(feed.line[0].text, "Both players need exactly the same mods, files included."));
    /* once: the roster changing meanwhile says nothing more */
    view.version++; coop_chat_room(&s, &view, &offer, 0, 12000); coop_chat_room(&s, &view, &offer, 0, 13000);
    assert(coop_chat_snapshot(&s, &feed, 13000, 1) && feed.count == 2);
    /* the member's mods change and are still not this game's: the new words are said (the old ones are over or not: the newest two come first) */
    strcpy(view.member[1].mods_line1, "Bob has \"Zeta\", which you do not have.");
    coop_chat_room(&s, &view, &offer, 0, 14000);
    assert(coop_chat_snapshot(&s, &feed, 14000, 1) && feed.count == 4 && !strcmp(feed.line[1].text, "Bob has \"Zeta\", which you do not have."));
    /* the mods match again: nothing is said; then another difference is told again */
    view.member[1].compat = COOP_COMPAT_SAME; view.member[1].mods_line1[0] = view.member[1].mods_line2[0] = 0;
    coop_chat_room(&s, &view, &offer, 0, 40000);
    assert(!coop_chat_snapshot(&s, &feed, 40000, 1));
    view.member[1].compat = COOP_COMPAT_MODS; strcpy(view.member[1].mods_line1, "Bob does not have your mod \"A\".");
    coop_chat_room(&s, &view, &offer, 0, 41000);
    assert(coop_chat_snapshot(&s, &feed, 41000, 1) && feed.count == 2 && !strcmp(feed.line[1].text, "Bob does not have your mod \"A\"."));
    /* a view that has a refusal and no words made (a view from another build of this code) says the plain ones: never an empty line */
    view.member[1].mods_line1[0] = view.member[1].mods_line2[0] = 0; view.member[1].session = 303;
    coop_chat_room(&s, &view, &offer, 0, 60000);
    assert(coop_chat_snapshot(&s, &feed, 60000, 1) && feed.count == 2 && feed.line[1].text[0] && feed.line[0].text[0]);
    puts("PASS chat-mods: two lines of who has which mods, once for the words, with no accepted room, again for other words, none when they match");
}
static void runtime(void) {
    CoopChat tmp; setup(&tmp); MkwVkCoopFeed feed;
    assert(!hos_coop_feed(&feed));
    hos_coop_chat_start(); assert(event_fn);
    hos_coop_chat_room(&view, &offer, 4); hos_coop_chat_scene(1);
    assert(hos_coop_feed(&feed) && feed.can_chat);
    queued = 0; assert(!hos_coop_chat_command(HOS_COOP_CHAT_SEND, "hi", 0) && !sends);
    queued = 1; assert(hos_coop_chat_command(HOS_COOP_CHAT_SEND, "hi", 0) && sends == 1);
    assert(!hos_coop_chat_command(HOS_COOP_CHAT_SEND, "fast", 0) && sends == 1);
    assert(hos_coop_feed(&feed) && !strcmp(feed.line[0].text, "hi"));
    clock_ms += 2000; message(20, "remote", 6); present = 0;
    event_fn(2, 202, 20, packet, packet_n, NULL);
    assert(hos_coop_feed(&feed) && strcmp(feed.line[0].text, "remote"));
    accepted = 0; present = 1;
    assert(!coop_member_accepted(2) && coop_member_present(2)); /* a copy's see/talk consent is not durable acceptance */
    event_fn(2, 202, 21, packet, packet_n, NULL);
    assert(hos_coop_feed(&feed) && !strcmp(feed.line[0].text, "remote"));
    hos_coop_chat_scene(0); assert(hos_coop_feed(&feed) && !feed.visible && !feed.can_chat);
    assert(!hos_coop_chat_command(HOS_COOP_CHAT_SEND, "cutscene", 0));
    hos_coop_chat_room(NULL, NULL, 0); assert(!hos_coop_feed(&feed));
    assert(!hos_coop_chat_command(HOS_COOP_CHAT_SEND, "off", 0));
    puts("PASS chat-runtime: real callbacks, queue failure/no echo, presentation-only EVENT receive, scene cancellation, off");
}
/* What the renderer polls (hos_coop_feed), not coop_chat_snapshot: the two lines a refused co-op version is told need no accepted room, so
   the feed must be live without one (a real game found it dark: the lines were in the tab and the log, and never on the screen). */
static void version_runtime(void) {
    MkwVkCoopFeed feed;
    memset(&view, 0, sizeof view); memset(&offer, 0, sizeof offer);
    view.state = COOP_JOINED; view.self = 1; view.session = 801; view.n = 2;
    strcpy(view.name, "Alice");
    view.member[0].id = 1; view.member[0].session = 801;
    view.member[1].id = 2; view.member[1].session = 802; strcpy(view.member[1].name, "Bob");
    view.member[1].compat = COOP_COMPAT_NONE;
    hos_coop_chat_scene(1);
    hos_coop_chat_room(&view, &offer, 0);
    assert(hos_coop_feed(&feed) && feed.count == 2 && feed.visible && !feed.can_chat && !feed.members);
    assert(feed.line[1].kind == HOS_COOP_FEED_VERSION && !strcmp(feed.line[1].text, "Bob uses an older co-op version (r17 or earlier)."));
    assert(feed.line[0].kind == HOS_COOP_FEED_VERSION && !strcmp(feed.line[0].text, "Both players need the same Longshot test build; ask them to update."));
    hos_coop_chat_scene(0); assert(hos_coop_feed(&feed) && !feed.visible && !feed.count);
    hos_coop_chat_scene(1);
    clock_ms += COOP_CHAT_LIFE_MS; assert(!hos_coop_feed(&feed) && !feed.count);
    hos_coop_chat_room(NULL, NULL, 0); assert(!hos_coop_feed(&feed));
    puts("PASS chat-runtime-version: the refused version's two lines reach the renderer's feed with no accepted room, hidden by a scene, gone after their life and with the room");
}
int main(void) {
    text_cases(); wire_cases(); receive_cases(); keep_cases(); history_notices(); version_notices(); mods_notices(); runtime(); version_runtime();
    return 0;
}
