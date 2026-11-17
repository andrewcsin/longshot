/* Co-op's other players without the game. Part 1: host/coop_players.c as it is (which position messages are taken, who
   is shown where). Part 2: host/oot_coop_players.c from its first constant to its end, included by
   tests/test_coop_players.py (OOT_COOP_PLAYERS_BODY), run on a fake guest memory with a made-up Link, map flag, event
   manager and actor system: stand-ins for the game's create, take, cancel, delete and transform routines record what
   they are given. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
static int setenv(const char *name, const char *value, int overwrite) {
    return !overwrite && getenv(name) ? 0 : _putenv_s(name, value);
}
static int unsetenv(const char *name) { return _putenv_s(name, ""); }
#endif

#include "coop.h"
#include "coop_players.h"
#include "coop_gameplay.h"
#include "coop_state.h"
#include "coop_pose_trace.h"
#include "../gpu/vk/vk_api.h"
#include "../gpu/vk/compat/longshot_env.h"   /* the runtime's shared environment parser */

/* Only for compiling this current fixture against the pre-grace production headers. */
#ifndef COOP_PLAYERS_GRACE_MS
#define COOP_PLAYERS_GRACE_MS 10000
#define COOP_PLAYERS_FRESH_MS COOP_PLAYERS_SILENT_MS
enum { COOP_PRESENCE_CLOSED, COOP_PRESENCE_ACTIVE, COOP_PRESENCE_HELD, COOP_PRESENCE_EXPIRED };
enum { COOP_PLAYER_HELD = COOP_PLAYER_OTHER_MAP + 1, COOP_PLAYER_TIMED_OUT };
#endif

/* Only for compiling this fixture against the head before the cutscene label (COOP_POS_EVENT): it fails there, check by check. */
#ifndef COOP_POS_EVENT
#define COOP_POS_EVENT 16
#endif
#ifndef COOP_PLAYERS_EVENT_MS
#define COOP_PLAYERS_EVENT_MS 500
#endif
#ifndef COOP_PLAYERS_EVENT_LABEL_MS
#define COOP_PLAYERS_EVENT_LABEL_MS 2000
#endif
#ifndef COOP_PLAYERS_EVENT_START_MS
#define COOP_PLAYERS_EVENT_START_MS 500
#endif
#define MARK_EVENT 4   /* HOS_COOP_MARK_EVENT (vk_api.h); tests/test_menu_coop_tab.py pins that name to this value */

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); failures++; } } while (0)

/* ---- part 1: the position messages */

static size_t pos_bytes(uint8_t *out, uint32_t pseq, uint32_t t_ms, const char *map, float x, float y, float z, float yaw, uint8_t flags) {
    CoopPos p = {.pseq = pseq, .t_ms = t_ms, .flags = flags, .pos = {x, y, z}, .yaw = yaw};
    snprintf(p.area, sizeof p.area, "%s", map);
    return coop_pos_pack(out, COOP_MAX_MESSAGE, &p);
}

static void messages(void) {
    static CoopPlayers s;
    uint8_t b[COOP_MAX_MESSAGE];
    CoopPos at, me = {.flags = COOP_POS_IN_WORLD, .area = "Forest", .pos = {1, 2, 3}, .yaw = 0.5f};
    const uint32_t both = 1u << 2 | 1u << 3;
    uint64_t now = 500000;
    size_t n = pos_bytes(b, 1, 100, "Forest", 10, 0, 20, 1, COOP_POS_IN_WORLD);

    /* outside a room: nothing is sent, nothing is taken, nobody is shown */
    CHECK(!coop_players_send(&s, b, sizeof b, &me, now));
    CHECK(!coop_players_receive(&s, 2, b, n, now));
    CHECK(coop_players_show(&s, 2, both, "Forest", now, &at) == COOP_PLAYER_ABSENT);

    /* alone in a room: nothing is sent */
    const int alone[1] = {1};
    const uint64_t alone_s[1] = {11};
    coop_players_roster(&s, 1, alone, alone_s, 1);
    CHECK(!coop_players_send(&s, b, sizeof b, &me, now));

    /* a room of three: this player is 1 */
    const int ids[3] = {1, 2, 3};
    const uint64_t sessions[3] = {11, 22, 33};
    coop_players_roster(&s, 1, ids, sessions, 3);
    CHECK(s.others == 2 && s.self == 1);

    /* sending: at most one in COOP_PLAYERS_SEND_MS, the counter one higher each time, the place as given */
    uint8_t out[COOP_MAX_MESSAGE];
    CoopPos back;
    size_t k = coop_players_send(&s, out, sizeof out, &me, now);
    CHECK(k && coop_pos_parse(out, k, &back) && back.pseq == 1 && back.t_ms == (uint32_t)now && !strcmp(back.area, "Forest") &&
          back.pos[0] == 1 && back.pos[2] == 3 && back.yaw == 0.5f && back.flags == COOP_POS_IN_WORLD);
    CHECK(!coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS - 1));
    k = coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS);
    CHECK(k && coop_pos_parse(out, k, &back) && back.pseq == 2);
    CHECK(!coop_players_send(&s, out, 4, &me, now + 1000) && s.pseq == 2);   /* (no room for it: the counter stays) */

    /* taking: not from this player's own id, not from an id the roster does not list, not what does not parse */
    n = pos_bytes(b, 1, 100, "Forest", 10, 0, 20, 1, COOP_POS_IN_WORLD);
    CHECK(!coop_players_receive(&s, 1, b, n, now));
    CHECK(!coop_players_receive(&s, 4, b, n, now));
    CHECK(!coop_players_receive(&s, 0, b, n, now) && !coop_players_receive(&s, 9, b, n, now) && !coop_players_receive(&s, -1, b, n, now));
    CHECK(!coop_players_receive(&s, 2, b, n - 1, now));
    CHECK(!coop_players_receive(&s, 2, b, 0, now));
    uint8_t bad[COOP_MAX_MESSAGE];
    memcpy(bad, b, n), bad[0] ^= 1;                                   /* another version */
    CHECK(!coop_players_receive(&s, 2, bad, n, now));
    size_t m = pos_bytes(bad, 1, 100, "Forest", NAN, 0, 20, 1, COOP_POS_IN_WORLD);
    CHECK(!m || !coop_players_receive(&s, 2, bad, m, now));           /* a number that is not finite */
    m = pos_bytes(bad, 1, 100, "Forest", 10, INFINITY, 20, 1, COOP_POS_IN_WORLD);
    CHECK(!m || !coop_players_receive(&s, 2, bad, m, now));
    m = pos_bytes(bad, 1, 100, "Forest", 10, 0, 20, NAN, COOP_POS_IN_WORLD);
    CHECK(!m || !coop_players_receive(&s, 2, bad, m, now));
    m = pos_bytes(bad, 1, 100, "Forest", 10, 0, COOP_PLAYERS_FAR * 2, 1, COOP_POS_IN_WORLD);
    CHECK(m && !coop_players_receive(&s, 2, bad, m, now));            /* a place no map has */
    m = pos_bytes(bad, 1, 100, "For\x01st", 10, 0, 20, 1, COOP_POS_IN_WORLD);
    CHECK(!m || !coop_players_receive(&s, 2, bad, m, now));           /* a name that is not printable */
    CHECK(coop_players_show(&s, 2, both, "Forest", now, &at) == COOP_PLAYER_NOT_HEARD && !s.taken && s.refused >= 9);

    /* a good one is taken; the same again and an older one are not */
    CHECK(coop_players_receive(&s, 2, b, n, now) && s.taken == 1);
    CHECK(!coop_players_receive(&s, 2, b, n, now + 1));
    n = pos_bytes(b, 5, 500, "Forest", 14, 0, 20, 1, COOP_POS_IN_WORLD);
    CHECK(coop_players_receive(&s, 2, b, n, now + 400));
    n = pos_bytes(b, 4, 400, "Forest", 99, 0, 99, 1, COOP_POS_IN_WORLD);
    CHECK(!coop_players_receive(&s, 2, b, n, now + 401) && s.taken == 2);

    /* shown: only a member the player accepted, only in this game's map, only while its Link is in a map */
    CHECK(coop_players_show(&s, 2, 0, "Forest", now + 600, &at) == COOP_PLAYER_NOT_ACCEPTED);
    CHECK(coop_players_show(&s, 2, 1u << 3, "Forest", now + 600, &at) == COOP_PLAYER_NOT_ACCEPTED);
    CHECK(coop_players_show(&s, 2, both, "Forest", now + 600, &at) == COOP_PLAYER_SHOWN && at.pos[0] == 14 && at.pos[2] == 20 && at.yaw == 1);
    CHECK(coop_players_show(&s, 2, both, "Field", now + 600, &at) == COOP_PLAYER_OTHER_MAP && !strcmp(at.area, "Forest"));
    CHECK(coop_players_show(&s, 2, both, "", now + 600, NULL) == COOP_PLAYER_OTHER_MAP);
    CHECK(coop_players_show(&s, 3, both, "Forest", now + 600, &at) == COOP_PLAYER_NOT_HEARD);
    CHECK(coop_players_show(&s, 1, both | 2, "Forest", now + 600, &at) == COOP_PLAYER_ABSENT);   /* this player itself */
    CHECK(coop_players_show(&s, 0, ~0u, "Forest", now + 600, &at) == COOP_PLAYER_ABSENT && coop_players_show(&s, 9, ~0u, "Forest", now, &at) == COOP_PLAYER_ABSENT);
    n = pos_bytes(b, 6, 700, "Forest", 14, 0, 20, 1, 0);              /* its Link in no map (not COOP_POS_IN_WORLD) */
    CHECK(coop_players_receive(&s, 2, b, n, now + 600));
    CHECK(coop_players_show(&s, 2, both, "Forest", now + 800, &at) == COOP_PLAYER_NOT_IN_MAP);
    n = pos_bytes(b, 7, 900, "Field", 1, 0, 2, 1, COOP_POS_IN_WORLD | COOP_POS_ADULT);   /* it changed map, as an adult */
    CHECK(coop_players_receive(&s, 2, b, n, now + 800));
    CHECK(coop_players_show(&s, 2, both, "Forest", now + 1000, &at) == COOP_PLAYER_OTHER_MAP && !strcmp(at.area, "Field"));
    CHECK(coop_players_show(&s, 2, both, "Field", now + 1000, &at) == COOP_PLAYER_SHOWN && (at.flags & COOP_POS_ADULT) && at.pos[0] == 1);

    /* Fresh poses become retain-only, then retire exactly at the shared grace boundary. */
    CHECK(coop_players_show(&s, 2, both, "Field", now + 800 + COOP_PLAYERS_FRESH_MS - 1, &at) == COOP_PLAYER_SHOWN);
    CHECK(coop_players_show(&s, 2, both, "Field", now + 800 + COOP_PLAYERS_FRESH_MS, &at) == COOP_PLAYER_HELD);
    CHECK(coop_players_show(&s, 2, both, "Field", now + 800 + COOP_PLAYERS_GRACE_MS - 1, &at) == COOP_PLAYER_HELD);
    CHECK(coop_players_show(&s, 2, both, "Field", now + 800 + COOP_PLAYERS_GRACE_MS, &at) == COOP_PLAYER_TIMED_OUT);

    /* between two places: shown where it was COOP_PLAYERS_BEHIND_MS ago, the short way round for the facing */
    now += 10000;
    n = pos_bytes(b, 20, 5000, "Field", 0, 0, 0, 3.0f, COOP_POS_IN_WORLD);
    CHECK(coop_players_receive(&s, 3, b, n, now));
    n = pos_bytes(b, 21, 5200, "Field", 2, 0, 4, -3.0f, COOP_POS_IN_WORLD);
    CHECK(coop_players_receive(&s, 3, b, n, now + 200));
    /* (the sender's clock is taken 1 ms later with each message that brings no smaller delay: 5099 here, half way) */
    CHECK(coop_players_show(&s, 3, both, "Field", now + 200, &at) == COOP_PLAYER_SHOWN);
    CHECK(fabsf(at.pos[0] - 1) < 0.05f && fabsf(at.pos[2] - 2) < 0.05f);
    CHECK(fabsf(fabsf(at.yaw) - 3.1416f) < 0.15f);                      /* through pi, not through 0 */
    /* past the newest (the delay was raised by the 200 ms between the two poses: 145 ms here, so 4 ms past it): carried on at the speed of the
       last two (0.01 m and 0.02 m a millisecond), and held 100 ms along */
    CoopPlaceInfo info;
    CHECK(coop_players_show_info(&s, 3, both, "Field", now + 350, &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && info.behind_ms == 145);
    CHECK(info.target_t_ms == 5204 && fabsf(at.pos[0] - 2.04f) < 1e-3f && fabsf(at.pos[2] - 4.08f) < 1e-3f);
    CHECK(coop_players_show(&s, 3, both, "Field", now + 800, &at) == COOP_PLAYER_SHOWN && fabsf(at.pos[0] - 3) < 1e-3f && fabsf(at.pos[2] - 6) < 1e-3f);
    n = pos_bytes(b, 22, 5400, "Forest", 50, 0, 50, 0, COOP_POS_IN_WORLD);   /* no place between two maps */
    CHECK(coop_players_receive(&s, 3, b, n, now + 400));
    /* (the sender's 5300, half way between the two: one of them as it is, never a place between them) */
    CHECK(coop_players_show(&s, 3, both, "Field", now + 400, &at) == COOP_PLAYER_OTHER_MAP && at.pos[0] == 50 && at.pos[2] == 50);
    CHECK(coop_players_show(&s, 3, both, "Field", now + 550, &at) == COOP_PLAYER_OTHER_MAP && at.pos[0] == 50);

    /* many: the newest is kept */
    for (uint32_t i = 0; i < 40; i++) {
        n = pos_bytes(b, 100 + i, 6000 + 66 * i, "Forest", (float)i, 0, 0, 0, COOP_POS_IN_WORLD);
        CHECK(coop_players_receive(&s, 3, b, n, now + 1000 + 66 * i));
    }
    CHECK(coop_players_show_info(&s, 3, both, "Forest", now + 1000 + 66 * 39 + 500, &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED &&
          fabsf(at.pos[0] - (39 + 100.0f / 66)) < 1e-3f);   /* the newest carried on 100 ms (one pose, 66 ms) */

    /* a member that left: what was kept of it is dropped, and stays dropped when the id is given again */
    const int two[2] = {1, 2};
    coop_players_roster(&s, 1, two, sessions, 2);
    CHECK(coop_players_show(&s, 3, both, "Forest", now + 1000 + 66 * 39 + 500, &at) == COOP_PLAYER_ABSENT);
    coop_players_roster(&s, 1, ids, sessions, 3);
    CHECK(coop_players_show(&s, 3, both, "Forest", now + 1000 + 66 * 39 + 500, &at) == COOP_PLAYER_NOT_HEARD);
    /* another session under a member's id: the same */
    n = pos_bytes(b, 300, 9000, "Forest", 5, 0, 5, 0, COOP_POS_IN_WORLD);
    CHECK(coop_players_receive(&s, 2, b, n, now + 20000));
    const uint64_t other[3] = {11, 99, 33};
    coop_players_roster(&s, 1, ids, other, 3);
    CHECK(coop_players_show(&s, 2, both, "Forest", now + 20001, &at) == COOP_PLAYER_NOT_HEARD);
    n = pos_bytes(b, 1, 9100, "Forest", 6, 0, 6, 0, COOP_POS_IN_WORLD);   /* its counter starts again */
    CHECK(coop_players_receive(&s, 2, b, n, now + 20100) && coop_players_show(&s, 2, both, "Forest", now + 20101, &at) == COOP_PLAYER_SHOWN);

    /* out of the room: everything is dropped */
    coop_players_roster(&s, 0, NULL, NULL, 0);
    CHECK(coop_players_show(&s, 2, both, "Forest", now + 20101, &at) == COOP_PLAYER_ABSENT && !s.others && !s.taken);
    CHECK(!coop_players_send(&s, out, sizeof out, &me, now + 30000));
    CHECK(!strcmp(coop_players_why(COOP_PLAYER_OTHER_MAP), "in another map") && !strcmp(coop_players_why(COOP_PLAYER_NOT_HEARD), "not heard"));
    printf("coop players: the position messages: taken only from a listed member, well formed, in order; shown only accepted, heard, in this map\n");
}

/* the low rate (COOP_POS_SLOW, or Link in no map): one in COOP_PLAYERS_SLOW_MS and at once at a change of map or flags; a
   receiver shows no member whose game shows nobody, and keeps each member's last message for the Co-op tab */
static void slow(void) {
    static CoopPlayers s;
    uint8_t out[COOP_MAX_MESSAGE], b[COOP_MAX_MESSAGE];
    CoopPos back, at, me = {.flags = COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_SLOW, .area = "Forest"};
    const int ids[3] = {1, 2, 3};
    const uint64_t sessions[3] = {11, 22, 33};
    const uint32_t two = 1u << 2 | 1u << 3;
    uint64_t now = 900000;
    coop_players_roster(&s, 1, ids, sessions, 3);

    /* sending: a game that shows nobody, in the world: the first at once, then one in 2 s, not one more */
    CHECK(coop_players_send(&s, out, sizeof out, &me, now));
    CHECK(!coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS));
    CHECK(!coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SLOW_MS - 1));
    CHECK(coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SLOW_MS));
    now += COOP_PLAYERS_SLOW_MS;
    snprintf(me.area, sizeof me.area, "%s", "Field");                                       /* another map: at once, */
    CHECK(!coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS - 1));    /* (not within 66 ms) */
    size_t k = coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS);
    CHECK(k && coop_pos_parse(out, k, &back) && !strcmp(back.area, "Field") && back.pseq == 3 && back.flags == me.flags);
    now += COOP_PLAYERS_SEND_MS;
    me.flags = COOP_POS_LOADED | COOP_POS_SLOW;                                             /* a load (in no map): at once */
    CHECK(coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS));
    now += COOP_PLAYERS_SEND_MS;
    me.flags = COOP_POS_LOADED;                       /* a game that shows the others, its Link in no map: at once, then slow */
    CHECK(coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS));
    now += COOP_PLAYERS_SEND_MS;
    CHECK(!coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SLOW_MS - 1));
    CHECK(coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SLOW_MS));
    now += COOP_PLAYERS_SLOW_MS;
    me.flags = 0, me.area[0] = 0;                                                           /* the title screen: at once */
    CHECK(coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS));
    now += COOP_PLAYERS_SEND_MS;
    snprintf(me.area, sizeof me.area, "%s", "Field");
    me.flags = COOP_POS_IN_WORLD | COOP_POS_LOADED;                                         /* in the world, shown: the full rate */
    CHECK(coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS));
    CHECK(coop_players_send(&s, out, sizeof out, &me, now + 2 * COOP_PLAYERS_SEND_MS));
    now += 1000;

    /* the receiver: a member whose game shows nobody is not shown, in this game's map too; what it said is kept */
    CHECK(!coop_players_last(&s, 2, now, &at, NULL));                                       /* nothing heard yet */
    size_t n = pos_bytes(b, 1, 100, "Forest", 0, 0, 0, 0, COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_SLOW);
    CHECK(coop_players_receive(&s, 2, b, n, now));
    CHECK(coop_players_show(&s, 2, two, "Forest", now + 10, &at) == COOP_PLAYER_SLOW && !strcmp(at.area, "Forest"));
    CHECK(!strcmp(coop_players_why(COOP_PLAYER_SLOW), "its game shows nobody"));
    uint64_t age = 0;
    CHECK(coop_players_last(&s, 2, now + 1500, &at, &age) == 1 && age == 1500 && !strcmp(at.area, "Forest") &&
          at.flags == (COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_SLOW));
    CHECK(coop_players_last(&s, 2, now + 1500, NULL, NULL) == 1);
    CHECK(!coop_players_last(&s, 1, now, &at, &age) && !coop_players_last(&s, 3, now, &at, &age) && !coop_players_last(&s, 0, now, NULL, NULL) &&
          !coop_players_last(&s, 9, now, NULL, NULL));                                    /* itself, not heard, no member */
    /* its next one 2 s later keeps it heard: never "not heard" at the low rate */
    n = pos_bytes(b, 2, 100 + COOP_PLAYERS_SLOW_MS, "Forest", 0, 0, 0, 0, COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_SLOW);
    CHECK(coop_players_receive(&s, 2, b, n, now + COOP_PLAYERS_SLOW_MS));
    now += COOP_PLAYERS_SLOW_MS;
    CHECK(coop_players_show(&s, 2, two, "Forest", now + COOP_PLAYERS_SLOW_MS + 1, &at) == COOP_PLAYER_SLOW);
    /* it switches showing on: its places start anew, not between the slow ones (which carry none) and its own */
    n = pos_bytes(b, 3, 200 + COOP_PLAYERS_SLOW_MS, "Forest", 8, 0, 8, 0, COOP_POS_IN_WORLD | COOP_POS_LOADED);
    CHECK(coop_players_receive(&s, 2, b, n, now + 100) && s.r[2].n == 1);
    CHECK(coop_players_show(&s, 2, two, "Forest", now + 101, &at) == COOP_PLAYER_SHOWN && at.pos[0] == 8 && at.pos[2] == 8);
    /* a member that shows the others loads (in no map, no place) and is back: no place between the two */
    n = pos_bytes(b, 1, 1000, "Forest", 10, 0, 10, 0, COOP_POS_IN_WORLD | COOP_POS_LOADED);
    CHECK(coop_players_receive(&s, 3, b, n, now));
    n = pos_bytes(b, 2, 1500, "Forest", 0, 0, 0, 0, COOP_POS_LOADED);
    CHECK(coop_players_receive(&s, 3, b, n, now + 500));
    CHECK(coop_players_show(&s, 3, two, "Forest", now + 600, &at) == COOP_PLAYER_NOT_IN_MAP);
    n = pos_bytes(b, 3, 1600, "Forest", 20, 0, 20, 0, COOP_POS_IN_WORLD | COOP_POS_LOADED);
    CHECK(coop_players_receive(&s, 3, b, n, now + 600));
    /* (shown 128 ms behind: the sender's 1572, over half way from the one in no map: its own place, not 15) */
    CHECK(coop_players_show(&s, 3, two, "Forest", now + 700, &at) == COOP_PLAYER_SHOWN && at.pos[0] == 20 && at.pos[2] == 20);   /* (the 500 ms gap raised the delay to 128 ms) */
    /* the member leaves: nothing kept for the tab */
    coop_players_roster(&s, 1, ids, sessions, 2);
    CHECK(!coop_players_last(&s, 3, now + 700, &at, &age) && coop_players_last(&s, 2, now + 700, &at, &age));
    printf("coop players: the low rate: every 2 s and at once at a change of map or state; a game that shows nobody is never shown; the "
           "last message kept for the Co-op tab\n");
}

/* a game whose every other member stands in another map sends one position in COOP_PLAYERS_APART_MS: nobody there can show it (the
   receiver says OTHER_MAP), so the full rate would be sent for nothing; the full rate is back as soon as one member could show it
   (the same map, or no place known, or one older than COOP_PLAYERS_FRESH_MS) */
#ifndef COOP_PLAYERS_APART_MS
#define COOP_PLAYERS_APART_MS 116   /* (the fixture runs against the head without the constant too, and fails there) */
#endif
static int sends_for(CoopPlayers *s, CoopPos *me, uint64_t from, uint64_t ms, uint64_t step) {   /* the sends in [from, from + ms), Link moving */
    uint8_t out[COOP_MAX_MESSAGE];
    int n = 0;
    for (uint64_t t = 0; t < ms; t += step) {
        me->pos[0] += 0.1f;                                                                       /* (a body on the move: the pose differs each time) */
        n += coop_players_send(s, out, sizeof out, me, from + t) != 0;
    }
    return n;
}

static void apart(void) {
    static CoopPlayers s;
    uint8_t b[COOP_MAX_MESSAGE], out[COOP_MAX_MESSAGE];
    CoopPos me = {.flags = COOP_POS_IN_WORLD | COOP_POS_LOADED, .area = "Forest", .pos = {1, 2, 3}, .yaw = 0.5f};
    const int ids[3] = {1, 2, 3};
    const uint64_t sessions[3] = {11, 22, 33};
    const uint16_t both = COOP_POS_IN_WORLD | COOP_POS_LOADED;
    uint64_t now = 3000000;
    coop_players_roster(&s, 1, ids, sessions, 3);

    /* nobody heard yet: nothing says they could not show this player, so the full rate (15 a second) */
    int n = sends_for(&s, &me, now, 1000, 6);
    CHECK(n >= 14 && n <= 16);
    now += 1000;

    /* one member in another map, the other not heard: still the full rate */
    uint32_t seq = 1, sender_ms = 1000;
    size_t k = pos_bytes(b, seq++, sender_ms, "Field", 1, 0, 1, 0, both);
    CHECK(coop_players_receive(&s, 2, b, k, now));
    n = sends_for(&s, &me, now, 1000, 6);
    CHECK(n >= 14 && n <= 16);
    now += 1000;

    /* both in other maps, heard within 3 s: one in COOP_PLAYERS_APART_MS. Their poses keep coming (a fresh one every half second) */
    int sent = 0;
    for (int half = 0; half < 6; half++) {
        k = pos_bytes(b, seq++, sender_ms += 500, "Field", 1, 0, 1, 0, both);
        CHECK(coop_players_receive(&s, 2, b, k, now));
        k = pos_bytes(b, seq++, sender_ms, "Castle", 5, 0, 5, 0, both);
        CHECK(coop_players_receive(&s, 3, b, k, now));
        sent += sends_for(&s, &me, now, 500, 6);
        now += 500;
    }
    CHECK(sent >= 3000 / COOP_PLAYERS_APART_MS - 1 && sent <= 3000 / COOP_PLAYERS_APART_MS + 1);   /* 25 in 3 s (6 ms steps: 120 ms apart), not 45 */

    /* the gap is under COOP_PLAYERS_FRESH_MS, and the next one goes when its time is up, not before */
    CHECK(COOP_PLAYERS_APART_MS * 3 < COOP_PLAYERS_FRESH_MS);
    me.pos[0] += 0.1f;
    const uint64_t last = s.sent_ms;
    CHECK(!coop_players_send(&s, out, sizeof out, &me, last + COOP_PLAYERS_APART_MS - 1));
    CHECK(coop_players_send(&s, out, sizeof out, &me, last + COOP_PLAYERS_APART_MS));
    now = last + COOP_PLAYERS_APART_MS;

    /* a member comes into this player's map: the full rate at once (one send COOP_PLAYERS_SEND_MS after the last) */
    k = pos_bytes(b, seq++, sender_ms += 100, "Forest", 4, 0, 4, 0, both);
    CHECK(coop_players_receive(&s, 3, b, k, now + 10));
    me.pos[0] += 0.1f;
    CHECK(!coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS - 1));
    CHECK(coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS));
    CHECK(sends_for(&s, &me, now + 1000, 1000, 6) >= 14);
    now += 2000;

    /* it goes away again: the reduced rate returns once that member's newest place is in another map */
    k = pos_bytes(b, seq++, sender_ms += 2000, "Castle", 5, 0, 5, 0, both);
    CHECK(coop_players_receive(&s, 3, b, k, now));
    k = pos_bytes(b, seq++, sender_ms, "Field", 1, 0, 1, 0, both);
    CHECK(coop_players_receive(&s, 2, b, k, now));
    n = sends_for(&s, &me, now, 2000, 6);
    CHECK(n >= 2000 / COOP_PLAYERS_APART_MS - 1 && n <= 2000 / COOP_PLAYERS_APART_MS + 1);
    now += 2000;

    /* a member last heard more than COOP_PLAYERS_FRESH_MS ago is not known to be elsewhere: the full rate */
    now += COOP_PLAYERS_FRESH_MS;
    n = sends_for(&s, &me, now, 1000, 6);
    CHECK(n >= 14 && n <= 16);
    now += 1000;

    /* a change of this player's own map or flags goes at once (not within COOP_PLAYERS_SEND_MS of the last one), at the reduced rate too */
    k = pos_bytes(b, seq++, sender_ms += 5000, "Field", 1, 0, 1, 0, both);
    CHECK(coop_players_receive(&s, 2, b, k, now));
    k = pos_bytes(b, seq++, sender_ms, "Castle", 5, 0, 5, 0, both);
    CHECK(coop_players_receive(&s, 3, b, k, now));
    CHECK(sends_for(&s, &me, now, 600, 6) >= 1);
    now += 600;
    snprintf(me.area, sizeof me.area, "%s", "Hall");
    CHECK(coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS));
    now += COOP_PLAYERS_SEND_MS;
    me.flags |= COOP_POS_ADULT;
    CHECK(coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SEND_MS));
    now += COOP_PLAYERS_SEND_MS;

    /* a member in no map (the title screen, no area) is not known to be elsewhere either: the full rate */
    k = pos_bytes(b, seq++, sender_ms += 100, "", 0, 0, 0, 0, COOP_POS_LOADED);
    CHECK(coop_players_receive(&s, 2, b, k, now));
    n = sends_for(&s, &me, now, 1000, 6);
    CHECK(n >= 14 && n <= 16);
    now += 1000;

    /* a game that shows nobody keeps its own low rate, whoever is where */
    const int one[2] = {1, 2};
    coop_players_roster(&s, 1, one, sessions, 2);
    k = pos_bytes(b, seq++, sender_ms += 100, "Field", 1, 0, 1, 0, both);
    CHECK(coop_players_receive(&s, 2, b, k, now));
    snprintf(me.area, sizeof me.area, "%s", "Forest");
    me.flags = both | COOP_POS_SLOW;
    now += COOP_PLAYERS_SEND_MS;
    CHECK(coop_players_send(&s, out, sizeof out, &me, now));                                      /* (a change of flags: at once) */
    CHECK(!coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SLOW_MS - 1));
    CHECK(coop_players_send(&s, out, sizeof out, &me, now + COOP_PLAYERS_SLOW_MS));
    printf("coop players: every member in another map: one position in %d ms; the full rate at once when one could show it\n", COOP_PLAYERS_APART_MS);
}

/* the delay a member is shown behind (the follower of coop_players.h) counts the gap between two stamps into what the arrivals ask for, and
   remembers 32 positions: while every member was elsewhere, positions 250 ms apart raised a member's delay to 220 ms and held it there for about
   8 s after the member came into the map, on a clean link, though the stream was back at the full rate at once. The reduced rate asks for
   no more than the least delay. The sender is called once a frame (60 a second); the viewer is the member that is elsewhere for 10 s and then
   comes into the sender's map; the link is clean (20 to 30 ms, in order). The delay is read at every frame as if the viewer stood in that map. */
static void arrival(void) {
    static CoopPlayers sender, viewer;
    uint8_t out[COOP_MAX_MESSAGE], b[COOP_MAX_MESSAGE];
    CoopPos me = {.flags = COOP_POS_IN_WORLD | COOP_POS_LOADED, .area = "Forest", .pos = {1, 2, 3}, .yaw = 0.5f}, at;
    CoopPlaceInfo info;
    const int ids[2] = {1, 2};
    const uint64_t sessions[2] = {11, 22};
    const uint32_t both = 1u << 1 | 1u << 2;
    const uint64_t base = 9000000, arrive = 10000;   /* ms: the viewer comes into the sender's map after 10 s */
    uint32_t seq = 1, lcg = 12345;
    int sent_apart = 0, sent_after = 0, max_behind = 0, max_apart = 0, max_after = 0, shown = 0;
    coop_players_roster(&sender, 1, ids, sessions, 2);
    coop_players_roster(&viewer, 2, ids, sessions, 2);
    for (int k = 0; k < 60 * 30; k++) {   /* 30 s, a frame at a time */
        const uint64_t t = (uint64_t)k * 1000 / 60, now = base + t;
        if (k % 6 == 0) {                 /* the viewer's own place as the sender hears it, every 100 ms: elsewhere, then in the sender's map */
            const size_t n = pos_bytes(b, seq++, (uint32_t)now, t < arrive ? "Field" : "Forest", 5, 0, 5, 0, COOP_POS_IN_WORLD | COOP_POS_LOADED);
            CHECK(coop_players_receive(&sender, 2, b, n, now));
        }
        me.pos[0] += 0.1f;
        const size_t n = coop_players_send(&sender, out, sizeof out, &me, now);
        if (n) {
            lcg = lcg * 1103515245u + 12345u;
            CHECK(coop_players_receive(&viewer, 1, out, n, now + 20 + (lcg >> 16) % 11));   /* in order: a frame is 16.7 ms apart */
            sent_apart += t >= 2000 && t < arrive - 500;
            sent_after += t >= arrive + 500 && t < arrive + 5500;
        }
        if (coop_players_show_info(&viewer, 1, both, "Forest", now + 30, &at, &info) == COOP_PLAYER_SHOWN) {
            shown++;
            max_behind = info.behind_ms > max_behind ? info.behind_ms : max_behind;
            if (t < arrive) max_apart = info.behind_ms > max_apart ? info.behind_ms : max_apart;
            else max_after = info.behind_ms > max_after ? info.behind_ms : max_after;
        }
    }
    CHECK(shown > 60 * 29);
    CHECK(sent_apart >= 60 && sent_apart <= 68);   /* 7.5 s at 8.6 a second (116 ms, seven frames): 64, not 112 */
    CHECK(sent_after >= 70 && sent_after <= 76);   /* 5 s at the full rate: 75 */
    CHECK(max_apart <= COOP_PLAYERS_BEHIND_MS + 10 && max_after <= COOP_PLAYERS_BEHIND_MS + 10);   /* 100, not 220 */
    printf("coop players: %d positions in 7.5 s while apart, %d in 5 s after; the delay never above %d ms (apart %d, after the arrival %d)\n",
           sent_apart, sent_after, max_behind, max_apart, max_after);
}

/* the animation slots Link does not use (no node) are not sent past the last one that has a node: a receiver skips a slot with no node, so
   only the count changes (five bytes for each: 15 bytes of a message with three of them). Empty slots between named ones stay. */
static void trimmed(void) {
    static CoopPlayers s;
    uint8_t out[COOP_MAX_MESSAGE], full[COOP_MAX_MESSAGE];
    CoopPos me = {.flags = COOP_POS_IN_WORLD | COOP_POS_LOADED, .area = "Forest", .pos = {1, 2, 3}, .yaw = 0.5f, .nslots = 4}, back;
    const int ids[2] = {1, 2};
    const uint64_t sessions[2] = {11, 22};
    uint64_t now = 7000000;
    coop_players_roster(&s, 1, ids, sessions, 2);
    snprintf(me.slot[0].node, sizeof me.slot[0].node, "%s", "Wait"), me.slot[0].frame = 3.5f;
    const size_t with_all_four = coop_pos_pack(full, sizeof full, &me);
    size_t k = coop_players_send(&s, out, sizeof out, &me, now);
    CHECK(k && coop_pos_parse(out, k, &back) && back.nslots == 1 && !strcmp(back.slot[0].node, "Wait") && back.slot[0].frame == 3.5f);
    CHECK(k + 15 == with_all_four);                                                                /* three empty slots of five bytes */
    now += COOP_PLAYERS_SEND_MS;
    me.nslots = 4, snprintf(me.slot[2].node, sizeof me.slot[2].node, "%s", "Move"), me.slot[2].frame = 7;
    k = coop_players_send(&s, out, sizeof out, &me, now);                                           /* an empty slot between two named ones stays */
    CHECK(k && coop_pos_parse(out, k, &back) && back.nslots == 3 && !back.slot[1].node[0] && !strcmp(back.slot[2].node, "Move") && back.slot[2].frame == 7);
    now += COOP_PLAYERS_SEND_MS;
    me.nslots = 4, memset(me.slot, 0, sizeof me.slot);
    k = coop_players_send(&s, out, sizeof out, &me, now);                                           /* no node at all: no slot */
    CHECK(k && coop_pos_parse(out, k, &back) && back.nslots == 0);
    printf("coop players: animation slots with no node are not sent past the last one with a node\n");
}

/* what a viewer shows is the same whether the unused slots come or not: the same poses at the same times, one viewer given the message with
   all four slots and the other the trimmed one (the poses carry a second named slot now and then, and a changing first one) */
static void trimmed_same(void) {
    static CoopPlayers sender, whole_view, cut_view;
    const int ids[2] = {1, 2};
    const uint64_t sessions[2] = {11, 22};
    const uint32_t both = 1u << 1 | 1u << 2;
    uint64_t t = 8000000;
    int compared = 0, shorter = 0;
    coop_players_roster(&sender, 1, ids, sessions, 2);
    coop_players_roster(&whole_view, 2, ids, sessions, 2);
    coop_players_roster(&cut_view, 2, ids, sessions, 2);
    for (int i = 0; i < 150; i++, t += COOP_PLAYERS_SEND_MS + 1) {
        CoopPos pose = {.flags = COOP_POS_IN_WORLD | COOP_POS_LOADED, .area = "Forest", .pos = {1 + 0.05f * (float)i, 2, 3 - 0.02f * (float)i},
                        .yaw = 0.01f * (float)i, .nslots = 4}, echo, a, b;
        uint8_t cut[COOP_MAX_MESSAGE], whole[COOP_MAX_MESSAGE];
        snprintf(pose.slot[0].node, sizeof pose.slot[0].node, "%s", i % 40 < 20 ? "Move" : "Wait"), pose.slot[0].frame = (float)(i % 20);
        if (i % 50 >= 25) snprintf(pose.slot[1].node, sizeof pose.slot[1].node, "%s", "Hold"), pose.slot[1].frame = 2.5f;
        const size_t kc = coop_players_send(&sender, cut, sizeof cut, &pose, t);   /* (pose now carries the counter, the time and the trimmed count) */
        CHECK(kc && coop_pos_parse(cut, kc, &echo));
        shorter += echo.nslots < 4;
        echo.nslots = 4;                                                           /* the same pose with the slots that have no node */
        const size_t kw = coop_pos_pack(whole, sizeof whole, &echo);
        CHECK(kw > kc && coop_players_receive(&whole_view, 1, whole, kw, t + 10) && coop_players_receive(&cut_view, 1, cut, kc, t + 10));
        const int ra = coop_players_show(&whole_view, 1, both, "Forest", t + 60, &a), rb = coop_players_show(&cut_view, 1, both, "Forest", t + 60, &b);
        CHECK(ra == rb);
        if (ra == COOP_PLAYER_SHOWN && rb == COOP_PLAYER_SHOWN) {
            CHECK(a.pos[0] == b.pos[0] && a.pos[1] == b.pos[1] && a.pos[2] == b.pos[2] && a.yaw == b.yaw && a.flags == b.flags);
            CHECK(!memcmp(a.slot, b.slot, sizeof a.slot));
            compared++;
        }
    }
    CHECK(compared >= 140 && shorter == 150);
    printf("coop players: %d placements the same with the unused slots sent or not\n", compared);
}

static void clock_bounds(void) {
    CoopPlayers p = {0};
    const int ids[] = {1, 2};
    const uint64_t sessions[] = {11, 22};
    coop_players_roster(&p, 1, ids, sessions, 2);
    uint8_t bytes[COOP_MAX_MESSAGE];
    for (uint32_t seq = 1; seq <= 2; seq++) {
        const size_t n = pos_bytes(bytes, seq, 1000u - (uint32_t)INT32_MAX, "Clock", 1, 2, 3, 0, COOP_POS_IN_WORLD);
        CHECK(coop_players_receive(&p, 2, bytes, n, 1000));
        CHECK(p.r[2].offset == INT32_MAX);
    }
    const size_t n = pos_bytes(bytes, 3, 1000u - (uint32_t)(INT32_MAX - 1), "Clock", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    CHECK(coop_players_receive(&p, 2, bytes, n, 1000) && p.r[2].offset == INT32_MAX - 1);
}

static void interpolation_bounds(void) {
    CoopPlayers p = {0};
    const int ids[] = {1, 2};
    const uint64_t sessions[] = {11, 22};
    coop_players_roster(&p, 1, ids, sessions, 2);
    uint8_t bytes[COOP_MAX_MESSAGE];
    CoopPos a = {.pseq = 1, .t_ms = 1000, .flags = COOP_POS_IN_WORLD, .nslots = 1, .area = "Bounds",
                 .pos = {-100000, 0, 0}, .yaw = -FLT_MAX, .slot = {{"Pose", -FLT_MAX}}}, b = a, shown;
    CHECK(coop_players_receive(&p, 2, bytes, coop_pos_pack(bytes, sizeof bytes, &a), 2000));
    b.pseq = 2, b.t_ms = 1200, b.pos[0] = 100000, b.yaw = FLT_MAX, b.slot[0].frame = FLT_MAX;
    CHECK(coop_players_receive(&p, 2, bytes, coop_pos_pack(bytes, sizeof bytes, &b), 2200));
    CHECK(coop_players_show(&p, 2, 1u << 2, "Bounds", 2200, &shown) == COOP_PLAYER_SHOWN);
    CHECK(isfinite(shown.yaw) && fabsf(shown.yaw) < 7 && isfinite(shown.slot[0].frame));
    CHECK(fabsf(shown.pos[0]) <= COOP_PLAYERS_FAR);
    memset(&p, 0, sizeof p);
    coop_players_roster(&p, 1, ids, sessions, 2);
    const uint32_t times[] = {0x70000000u, 0, 0xe0000000u};
    const float positions[] = {0, -100000, 100000};
    for (unsigned i = 0; i < 3; i++) {
        const size_t n = pos_bytes(bytes, i + 1, times[i], "Bounds", positions[i], 0, 0, 0, COOP_POS_IN_WORLD);
        CHECK(coop_players_receive(&p, 2, bytes, n, 2000 + 10 * i));
    }
    CHECK(coop_players_show(&p, 2, 1u << 2, "Bounds", 2120, &shown) == COOP_PLAYER_SHOWN);
    CHECK(isfinite(shown.pos[0]) && fabsf(shown.pos[0]) <= COOP_PLAYERS_FAR);
}

/* ---- an event (a cutscene, a conversation): the place a game that plays one holds, and what a receiver does with it. The sender says
   where its Link stood when the event began, with COOP_POS_EVENT, every COOP_PLAYERS_EVENT_MS and at once when the flag changes. */
static size_t held_bytes(uint8_t *out, uint32_t pseq, uint32_t t_ms, uint8_t flags, float x, float frame_no) {   /* a member's pose, one animation slot */
    CoopPos p = {.pseq = pseq, .t_ms = t_ms, .flags = flags, .pos = {x, 0, 0}, .yaw = 0.25f, .nslots = 1};
    snprintf(p.area, sizeof p.area, "Forest"), snprintf(p.slot[0].node, sizeof p.slot[0].node, "Walk"), p.slot[0].frame = frame_no;
    return coop_pos_pack(out, COOP_MAX_MESSAGE, &p);
}

static void event_send(void) {
    static CoopPlayers s, apart_s;
    uint8_t out[COOP_MAX_MESSAGE], b[COOP_MAX_MESSAGE];
    CoopPos me = {.flags = COOP_POS_IN_WORLD | COOP_POS_LOADED, .area = "Forest", .pos = {1, 2, 3}, .yaw = 0.5f, .nslots = 1, .slot = {{"Walk", 4.5f}}}, back;
    const int ids[3] = {1, 2, 3};
    const uint64_t sessions[3] = {11, 22, 33};
    const uint8_t walking = COOP_POS_IN_WORLD | COOP_POS_LOADED, held = walking | COOP_POS_EVENT;
    uint64_t now = 4000000;
    coop_players_roster(&s, 1, ids, sessions, 3);
    for (int i = 0; i < 5; i++, now += COOP_PLAYERS_SEND_MS) {   /* walking: the full rate */
        me.pos[0] += 0.1f;
        CHECK(coop_players_send(&s, out, sizeof out, &me, now));
    }
    /* the event begins: the last place and animation go out with EVENT at once (66 ms after the last message here), the counter and clock on */
    me.flags |= COOP_POS_EVENT;
    const uint32_t seq = s.pseq;
    size_t k = coop_players_send(&s, out, sizeof out, &me, now);
    CHECK(k && coop_pos_parse(out, k, &back) && back.flags == held && back.pseq == seq + 1 && back.t_ms == (uint32_t)now && !strcmp(back.area, "Forest") &&
          back.pos[0] == me.pos[0] && back.pos[1] == 2 && back.pos[2] == 3 && back.yaw == 0.5f && back.nslots == 1 && !strcmp(back.slot[0].node, "Walk") &&
          back.slot[0].frame == 4.5f);
    /* then one in COOP_PLAYERS_EVENT_MS, not at the full rate, whatever the full rate would allow */
    const uint64_t began = now;
    for (uint64_t t = 1; t < COOP_PLAYERS_EVENT_MS; t++) CHECK(!coop_players_send(&s, out, sizeof out, &me, began + t));
    int sent = 0;
    uint64_t last = began;
    uint32_t counter = seq + 1;
    for (uint64_t t = COOP_PLAYERS_EVENT_MS; t <= 5000; t++) {   /* five seconds on: the same place and animation, the counter and clock moving */
        k = coop_players_send(&s, out, sizeof out, &me, began + t);
        if (!k) continue;
        sent++;
        CHECK(coop_pos_parse(out, k, &back) && back.flags == held && back.pseq == ++counter && back.t_ms == (uint32_t)(began + t) && !strcmp(back.area, "Forest") &&
              back.pos[0] == me.pos[0] && back.pos[1] == 2 && back.pos[2] == 3 && back.yaw == 0.5f && back.nslots == 1 && back.slot[0].frame == 4.5f);
        CHECK(began + t - last == COOP_PLAYERS_EVENT_MS);
        last = began + t;
    }
    CHECK(sent == 10);
    /* the event ends: the first ordinary message has EVENT clear and goes at once (66 ms after the last, not 500), then the usual rate */
    me.flags &= (uint8_t)~COOP_POS_EVENT, me.pos[0] += 7;
    CHECK(!coop_players_send(&s, out, sizeof out, &me, last + COOP_PLAYERS_SEND_MS - 1));
    k = coop_players_send(&s, out, sizeof out, &me, last + COOP_PLAYERS_SEND_MS);
    CHECK(k && coop_pos_parse(out, k, &back) && back.flags == walking && back.pos[0] == me.pos[0] && back.pseq == counter + 1);
    CHECK(!coop_players_send(&s, out, sizeof out, &me, last + 2 * COOP_PLAYERS_SEND_MS - 1) && coop_players_send(&s, out, sizeof out, &me, last + 2 * COOP_PLAYERS_SEND_MS));
    /* every other member in another map, heard lately: the rate is still COOP_PLAYERS_EVENT_MS, not COOP_PLAYERS_APART_MS */
    coop_players_roster(&apart_s, 1, ids, sessions, 3);
    now = last + 100000;
    me.flags = held;
    CHECK(coop_players_send(&apart_s, out, sizeof out, &me, now));   /* (the first one ever) */
    uint32_t their = 1, stamp = 1000;
    sent = 0;
    for (uint64_t t = 1; t <= 5000; t++) {
        if (t % 500 == 1) {   /* both are in other maps, and say so every half second */
            k = pos_bytes(b, their, stamp, "Field", 1, 0, 1, 0, walking);
            CHECK(coop_players_receive(&apart_s, 2, b, k, now + t));
            k = pos_bytes(b, their, stamp, "Castle", 5, 0, 5, 0, walking);
            CHECK(coop_players_receive(&apart_s, 3, b, k, now + t));
            their++, stamp += 500;
        }
        sent += coop_players_send(&apart_s, out, sizeof out, &me, now + t) != 0;
    }
    CHECK(sent == 10);
    /* an EVENT needs a place: with no map, or SLOW (no place), it is never sent, and costs no counter */
    now += 200000;
    const uint32_t counted = apart_s.pseq;
    me.flags = COOP_POS_LOADED | COOP_POS_EVENT;
    CHECK(!coop_players_send(&apart_s, out, sizeof out, &me, now) && apart_s.pseq == counted);
    me.flags = walking | COOP_POS_SLOW | COOP_POS_EVENT;
    CHECK(!coop_players_send(&apart_s, out, sizeof out, &me, now + 1000) && apart_s.pseq == counted);
    printf("coop players: an event: the last place goes out with EVENT at once and every %d ms, held; the ordinary message at its end goes at once\n", COOP_PLAYERS_EVENT_MS);
}

/* a member's game plays an event: its pose holds. Not carried on at the speed of the last two poses, not moved between two that are the same,
   its animation frame unchanged; its poses 500 ms apart do not raise the delay (they say nothing of the link); at the end, a pose that is not held
   resumes the usual follow with no overshoot beyond a normal gap, and no delay left raised */
static void event_receive(void) {
    static CoopPlayers s;
    uint8_t b[COOP_MAX_MESSAGE];
    CoopPos at;
    CoopPlaceInfo info;
    const int ids[2] = {1, 2};
    const uint64_t sessions[2] = {11, 22};
    const uint32_t both = 1u << 1 | 1u << 2;
    const uint8_t walking = COOP_POS_IN_WORLD | COOP_POS_LOADED, held = walking | COOP_POS_EVENT;
    uint64_t now = 6000000;
    uint32_t seq = 1, stamp = 1000;
    float x = 0, frame_no = 0;
    size_t n;
    coop_players_roster(&s, 1, ids, sessions, 2);
    for (int i = 0; i < 20; i++, now += COOP_PLAYERS_SEND_MS, stamp += COOP_PLAYERS_SEND_MS) {   /* it walks: 0.1 m and a frame on every 66 ms */
        x += 0.1f, frame_no += 1;
        n = held_bytes(b, seq++, stamp, walking, x, frame_no);
        CHECK(coop_players_receive(&s, 2, b, n, now));
    }
    /* its event begins: the place of its last sample, a little past its last pose, and the animation frame then. The body settles there: it is not
       carried on at the speed of its last two poses (0.3 m in 100 ms) */
    const float ex = x + 0.1f, ef = frame_no + 1;
    const uint64_t began = now;
    n = held_bytes(b, seq++, stamp, held, ex, ef);
    CHECK(coop_players_receive(&s, 2, b, n, now));
    CHECK(coop_players_show_info(&s, 2, both, "Forest", began + 300, &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_NEWEST &&
          at.pos[0] == ex && at.pos[1] == 0 && at.pos[2] == 0 && at.slot[0].frame == ef);
    /* a pose every 500 ms with the same place and frame: the same place, yaw and frame at every instant, never carried on, the delay still the least */
    int checked = 0, carried = 0, behind = 0;
    for (uint64_t t = 1; t <= 5000; t++) {
        if (t % COOP_PLAYERS_EVENT_MS == 0) {
            n = held_bytes(b, seq++, stamp + (uint32_t)t, held, ex, ef);
            CHECK(coop_players_receive(&s, 2, b, n, began + t));
        }
        if (t < 400 || t % 7) continue;
        CHECK(coop_players_show_info(&s, 2, both, "Forest", began + t, &at, &info) == COOP_PLAYER_SHOWN);
        checked++, carried += info.at == COOP_PLACE_EXTRAPOLATED, behind = info.behind_ms > behind ? info.behind_ms : behind;
        CHECK(at.pos[0] == ex && at.pos[1] == 0 && at.pos[2] == 0 && at.yaw == 0.25f && at.nslots == 1 && at.slot[0].frame == ef && (at.flags & COOP_POS_EVENT));
    }
    CHECK(checked > 600 && !carried && behind <= COOP_PLAYERS_BEHIND_MS + 10);
    /* the event ends 150 ms after its last pose, far away (as a scene that moved it would): the usual poses again. The body goes to the new place and
       stays there until the next pose, 250 ms on: it never goes past it (the held place and the new one are not a speed to carry on at) */
    const uint64_t ended = began + 5000 + 150;
    n = held_bytes(b, seq++, stamp + 5150, walking, 50.0f, 9.0f);
    CHECK(coop_players_receive(&s, 2, b, n, ended));
    float last_x = ex;
    int past = 0, back = 0;
    for (uint64_t t = 0; t <= 250; t += 5) {
        CHECK(coop_players_show_info(&s, 2, both, "Forest", ended + t, &at, &info) == COOP_PLAYER_SHOWN);
        past += at.pos[0] > 50.0f + 1e-3f || at.pos[0] < ex - 1e-3f;
        back += at.pos[0] < last_x - 1e-4f;
        last_x = at.pos[0];
    }
    CHECK(!past && !back && fabsf(at.pos[0] - 50.0f) < 1e-3f);
    /* its ordinary poses go on: nothing of the event is left in the delay */
    for (int i = 0; i < 12; i++) {
        n = held_bytes(b, seq++, stamp + 5400 + (uint32_t)(66 * i), walking, 50.0f + 0.1f * (float)i, 9.0f + (float)i);
        CHECK(coop_players_receive(&s, 2, b, n, ended + 250 + (uint64_t)(66 * i)));
    }
    CHECK(coop_players_show_info(&s, 2, both, "Forest", ended + 250 + 66 * 11 + 100, &at, &info) == COOP_PLAYER_SHOWN && info.behind_ms <= COOP_PLAYERS_BEHIND_MS + 10 &&
          !(at.flags & COOP_POS_EVENT));
    printf("coop players: a member's event: its body holds the place and frame, is not carried on or moved, leaves the delay at %d ms, and resumes without overshoot\n", COOP_PLAYERS_BEHIND_MS);
}

/* ---- part 2: the fake guest */
typedef struct { uint64_t x[32]; uint64_t pc; uint64_t vreg[32][2]; } Ctx;
typedef void (*A64Fn)(Ctx *);
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static int store_busy;   /* the co-op thread "holds" the store's lock */
static int locks_taken;
static int TryAcquireSRWLockExclusive(SRWLOCK *l) { if (*l == 7 && store_busy) return 0; locks_taken++; return 1; }
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; }

static struct { uint64_t base, size; uint8_t *mem; } regions[2] = {{0x83f00000ull, 0x1000000, NULL}, {0x10000000ull, 4u << 20, NULL}};
static unsigned reads;   /* guest reads and writes of any kind */
static uint8_t *host_ptr(uint64_t a, uint64_t n) {
    for (int i = 0; i < 2; i++)
        if (a >= regions[i].base && n <= regions[i].size && a - regions[i].base <= regions[i].size - n) return regions[i].mem + (a - regions[i].base);
    return NULL;
}
static void *hos_guest_range(uint64_t a, uint64_t n) { reads++; return host_ptr(a, n); }
static void *gp(uint64_t a) {
    void *p = host_ptr(a, 1);
    if (!p) { fprintf(stderr, "FAIL: an access outside the fake guest at %#llx\n", (unsigned long long)a); exit(1); }
    return p;
}
#define GP(a) gp(a)
static uint64_t ld(uint64_t a, unsigned n) {
    uint64_t v = 0;
    const uint8_t *p = host_ptr(a, n);
    if (!p) { fprintf(stderr, "FAIL: a load outside the fake guest at %#llx\n", (unsigned long long)a); exit(1); }
    memcpy(&v, p, n);
    return v;
}
static void st(uint64_t a, uint64_t v, unsigned n) {
    uint8_t *p = host_ptr(a, n);
    if (!p) { fprintf(stderr, "FAIL: a store outside the fake guest at %#llx\n", (unsigned long long)a); exit(1); }
    memcpy(p, &v, n);
}
static uint64_t recomp_load32(Ctx *c, uint64_t a) { (void)c; reads++; return ld(a, 4); }
static uint64_t recomp_load64(Ctx *c, uint64_t a) { (void)c; reads++; return ld(a, 8); }
static void recomp_store8(Ctx *c, uint64_t a, uint64_t v) { (void)c; st(a, v, 1); }
static void recomp_store32(Ctx *c, uint64_t a, uint64_t v) { (void)c; st(a, v, 4); }
static void recomp_store64(Ctx *c, uint64_t a, uint64_t v) { (void)c; st(a, v, 8); }
static void recomp_store64_sp(Ctx *c, uint64_t a, uint64_t v) { (void)c; st(a, v, 8); }
static float ldf(uint64_t a) { float f; uint32_t v = (uint32_t)ld(a, 4); memcpy(&f, &v, 4); return f; }
static void stf(uint64_t a, float f) { uint32_t v; memcpy(&v, &f, 4); st(a, v, 4); }

static uint64_t heap_at = 0x10000000ull;
static uint64_t galloc(uint64_t n) {
    const uint64_t a = heap_at;
    heap_at += (n + 15) & ~15ull;
    if (!host_ptr(a, n)) { fprintf(stderr, "FAIL: the fake heap is full\n"); exit(1); }
    return a;
}
static uint64_t gtext(const char *s) {
    const uint64_t a = galloc(strlen(s) + 1);
    memcpy(gp(a), s, strlen(s) + 1);
    return a;
}
static int allocations, refuse_alloc;
static uint64_t hos_sys_alloc(uint64_t size, uint64_t align) {
    (void)align; allocations++; return refuse_alloc ? 0 : galloc(size);
}

static char logbuf[1 << 16];
static size_t logat;
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (logat < sizeof logbuf) logat += (size_t)vsnprintf(logbuf + logat, sizeof logbuf - logat, fmt, ap);
    va_end(ap);
    if (logat < sizeof logbuf - 1) logbuf[logat++] = '\n', logbuf[logat] = 0;
}
static int logged(const char *text) { return strstr(logbuf, text) != NULL; }
static void log_clear(void) { logat = 0, logbuf[0] = 0; }

static uint64_t now_ms = 2000000;
static uint64_t coop_now_ms(void) { return now_ms; }
static char hos_main_build_id[64] = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
static int ini_players = -1;   /* coop_players in the options file: 0 or 1, or -1 for no such line (the default decides) */
int hos_ini_option(const char *key, int otherwise) { return !strcmp(key, "coop_players") && ini_players >= 0 ? ini_players : otherwise; }
static int assets_ready = 1;
int hos_coop_players_assets(void) { return assets_ready; }

/* progress sync's two answers */
static int playing;
static int *native_playing, *native_presence_play;
static uint64_t owner_save = 1, owner_area = 1;
static uint32_t owner_offer = 1, owner_rules = 1, owner_terms = 1;
static uint32_t accepted;
static int hos_oot_coop_playing(void) { return native_playing ? *native_playing : playing; }
static int hos_oot_coop_presence_play(void) {
    return native_presence_play ? *native_presence_play : playing ? COOP_PRESENCE_ACTIVE : COOP_PRESENCE_CLOSED;
}
static uint32_t hos_oot_coop_shown(void) { return accepted; }

/* the session */
static CoopMsgFn pos_fn;
static CoopViewFn view_fn;
static CoopView view;
static CoopGameplay gameplay;
static int presence = 1;
static int hos_oot_coop_presence(void) { return presence; }
static int names_permission = 1;
int hos_oot_coop_offer(CoopOffer *out) {
    memset(out, 0, sizeof *out);
    out->accepted = accepted != 0, out->n = 1;
    out->member[0].id = 2;
    snprintf(out->member[0].name, sizeof out->member[0].name, "Friend");
    out->rules.epoch = 1;
    coop_feature_set(&out->rules, COOP_RULE_PRESENCE, presence);
    coop_feature_set(&out->rules, COOP_RULE_NAMES, names_permission);
    return out->accepted;
}
int hos_oot_coop_presentation(CoopRules *rules, uint32_t *members) {
    CoopOffer offer;
    const int ok = hos_oot_coop_offer(&offer);
    if (rules) *rules = offer.rules;
    if (members) *members = accepted;
    return ok;
}
static void owner_context(void) {
    CoopGameplayContext c = {0};
    c.version = COOP_GAMEPLAY_VERSION, c.size = sizeof c;
    c.capabilities = presence ? COOP_GAMEPLAY_PRESENTATION : 0;
    c.offer = owner_offer, c.rules_epoch = owner_rules, c.terms = owner_terms, c.room_session = 11, c.save_generation = owner_save, c.area_generation = owner_area;
    for (int i = 0; i < view.n; i++)
        if (accepted & (1u << view.member[i].id)) c.accepted_session[view.member[i].id] = view.member[i].session;
    coop_gameplay_publish(&gameplay, &c);
}
int hos_oot_coop_gameplay_register(const CoopGameplayWriter *writer) { return coop_gameplay_register(&gameplay, writer); }
int hos_oot_coop_gameplay_ticket(unsigned slot, unsigned member, CoopGameplayTicket *ticket) {
    owner_context();
    return coop_gameplay_ticket(&gameplay, slot, member, member <= 8 ? gameplay.context.accepted_session[member] : 0, ticket);
}
int hos_oot_coop_gameplay_dispatch(const CoopGameplayTicket *ticket, const void *payload, size_t size, void *game) {
    owner_context();
    return coop_gameplay_dispatch(&gameplay, ticket, payload, size, game);
}
static uint8_t sent[COOP_MAX_MESSAGE];
static size_t sent_n;
static int sends;
int coop_on_message(uint8_t kind, CoopMsgFn fn, void *user) { (void)user; if (kind == COOP_K_POS) pos_fn = fn; return 1; }
int coop_on_view(CoopViewFn fn, void *user) { (void)user; view_fn = fn; return 1; }
void coop_view_get(CoopView *out) { *out = view; }
int coop_send(uint8_t kind, const void *bytes, size_t n) {
    CHECK(kind == COOP_K_POS && n <= sizeof sent);
    memcpy(sent, bytes, n), sent_n = n, sends++;
    return 1;
}

/* the game's actor system: requests of 0x30 bytes (+0 state, +8 the actor), actors of 0x400 */
enum { FN_CREATE, FN_TAKE, FN_DROP, FN_FIND, FN_FREE, FN_REQ_DELETE, FN_DELETE, FN_MTX, FN_PLAY, FN_FRAME_GET, FN_FRAME_SET,
       FN_EQUIP, FN_GEAR_STATE, FN_HAND, FN_GEAR_REMOVE, FN_OUTFIT_REMOVE, FNS };
static int calls[FNS], missing_fn = -1, refuse_create;
static uint64_t the_mgr, the_queue, last_request, last_actor, next_id = 500;
static char made_name[64];
static float made_place[16];
static uint8_t made_mode;
static uint64_t created_stack[3], created_outcome;
static float mtx[12];
static uint64_t mtx_actor, deleted_actor;
static int pending;   /* the last request waits in the queue of pending creates */

static void clobber(Ctx *c) { for (int i = 1; i < 18; i++) c->x[i] = 0xdead0000 + (unsigned)i; c->x[31] -= 0x200, c->x[30] = 0xbad; }
static void fake_create(Ctx *c) {
    calls[FN_CREATE]++;
    CHECK(c->x[0] == the_mgr && c->x[4] == 1 && !c->x[5] && !c->x[6] && !c->x[7] && !(c->x[31] & 15));
    snprintf(made_name, sizeof made_name, "%s", (const char *)gp(ld(c->x[1], 8)));
    for (int i = 0; i < 15; i++) made_place[i] = ldf(c->x[2] + 4u * (unsigned)i);
    CHECK(ld(c->x[2] + 0x40, 8) == 0x83f04f8cull && ld(c->x[2] + 0x48, 1) == 0);
    made_mode = (uint8_t)ld(c->x[2] + 0x98, 1);
    for (int i = 0; i < 3; i++) created_stack[i] = ld(c->x[31] + 8u * (unsigned)i, 8);
    created_outcome = created_stack[1];
    if (refuse_create) { c->x[0] = 0; clobber(c); return; }
    last_request = galloc(0x30);
    st(last_request, 1, 4);
    st(c->x[3], last_request, 8);
    pending = 1;
    c->x[0] = 1;
    clobber(c);
}
/* the game makes the actor of the last request: over the frames after the create */
static int made_has_anim;   /* the actors the game makes have an animation control of two slots */
static uint64_t give_anim(uint64_t actor, int n, const char *const *names) {
    const uint64_t parts = galloc(0x208), a = galloc(0x20), b = galloc(0x20), control = galloc(0x40), slots = galloc(0x48ull * (unsigned)n);
    st(actor + 0x270, parts, 8), st(parts + 0x40, a, 8), st(a + 0x18, b, 8), st(b + 0x18, control, 8);
    st(control + 0x18, (unsigned)n, 4), st(control + 0x20, slots, 8);
    for (int i = 0; i < n; i++) {
        const uint64_t slot = galloc(0x110);
        st(slots + 0x48ull * (unsigned)i, slot, 8), st(slot + 0x10, gtext(names[i]), 8);
        stf(slot + 0x10c, 12.5f + (float)i);
    }
    return control;
}
static void game_makes(void) {
    static const char *const idle[2] = {"", ""};
    last_actor = galloc(0x400);
    st(last_actor + 0x18, next_id++, 4), st(last_actor + 0x2c, 3, 4), st(last_actor + 0x260, gtext(made_name), 8);
    if (made_has_anim) give_anim(last_actor, 2, idle);
    st(last_request, 3, 4), st(last_request + 8, last_actor, 8);
    pending = 0;
}
static void fake_take(Ctx *c) {
    calls[FN_TAKE]++;
    CHECK(c->x[0] == last_request && c->x[1] == 1 && !c->x[2] && (ld(last_request, 4) & 0xffff) == 3);
    st(last_actor + 0x2c, 4, 4);
    c->x[0] = last_actor;
    clobber(c);
}
static void fake_drop(Ctx *c) { calls[FN_DROP]++; CHECK(c->x[0] == last_request); clobber(c); }
static void fake_find(Ctx *c) {
    calls[FN_FIND]++;
    CHECK(c->x[0] == the_queue && ld(c->x[1], 8) == 0x84c795e0ull && ld(ld(c->x[1] + 8, 8), 8) == last_request);
    c->x[0] = (uint64_t)pending;
    clobber(c);
}
static void fake_free(Ctx *c) { calls[FN_FREE]++; CHECK(c->x[0] == last_request && pending); pending = 0; clobber(c); }
static void fake_req_delete(Ctx *c) { calls[FN_REQ_DELETE]++; CHECK(c->x[0] == last_request && c->x[1] == 1 && !pending); clobber(c); }
static void fake_delete(Ctx *c) {
    calls[FN_DELETE]++;
    CHECK(!c->x[1]);
    deleted_actor = c->x[0];
    st(c->x[0] + 0x2c, 11, 4);
    c->x[0] = 1;
    clobber(c);
}
static void fake_mtx(Ctx *c) {
    calls[FN_MTX]++;
    CHECK(!c->x[2]);
    mtx_actor = c->x[0];
    for (int i = 0; i < 12; i++) mtx[i] = ldf(c->x[1] + 4u * (unsigned)i);
    clobber(c);
}
/* The current frame lives in the slot; f_837d57c0 returns duration, a different value. */
static uint64_t link_control;
static struct { uint64_t actor; char node[64]; uint32_t slot; float rate, start, blend; uint8_t same; } played[8];
static struct { uint64_t control; uint32_t slot; float frame; } frame_set;
static void fake_frame_get(Ctx *c) {
    calls[FN_FRAME_GET]++;
    CHECK(c->x[0] == link_control && c->x[1] < 4);
    uint32_t bits;
    const float duration = 90.0f;
    memcpy(&bits, &duration, 4);
    c->vreg[0][0] = bits, c->vreg[1][0] = 0xdead;
    clobber(c);
}
static void fake_play(Ctx *c) {
    const uint64_t r = c->x[0];
    const int i = calls[FN_PLAY]++ & 7;
    played[i].actor = ld(r, 8), played[i].slot = (uint32_t)ld(r + 0x10, 4);
    snprintf(played[i].node, sizeof played[i].node, "%s", (const char *)gp(ld(r + 8, 8)));
    played[i].rate = ldf(r + 0x14), played[i].start = ldf(r + 0x18), played[i].blend = ldf(r + 0x1c), played[i].same = (uint8_t)ld(r + 0x20, 1);
    CHECK(!ld(r + 0x21, 1) && !ld(r + 0x28, 8));
    c->x[0] = strcmp(played[i].node, "Unknown") != 0;   /* (the actor's animation set has every node but this one) */
    clobber(c);
}
static void fake_frame_set(Ctx *c) {
    calls[FN_FRAME_SET]++;
    uint32_t bits = (uint32_t)c->vreg[0][0];
    frame_set.control = c->x[0], frame_set.slot = (uint32_t)c->x[1];
    memcpy(&frame_set.frame, &bits, 4);
    clobber(c);
}
/* Equipment handles and lasting native state are independent from the transient request byte. */
static uint64_t give_equipment(uint64_t actor) {
    uint64_t parts = ld(actor + 0x270, 8);
    if (!parts) parts = galloc(0x208), st(actor + 0x270, parts, 8);
    const uint64_t eu = galloc(0x1400);
    st(parts + 0x200, eu, 8), st(eu + 0x18, actor, 8);
    for (unsigned slot = 0; slot < 21; slot++) st(eu + 0x30 + slot * 0x18, UINT32_MAX, 4);   /* the hand links (0 to 7) and the armour links (8 to 20) */
    return eu;
}
static uint64_t give_piece(uint64_t eu, unsigned slot, const char *name, unsigned state) {
    const uint64_t holder = galloc(0x50), actor = galloc(0x400);
    const unsigned generation = (unsigned)next_id++;
    st(eu + 0x28 + slot * 0x18, holder, 8), st(eu + 0x30 + slot * 0x18, generation, 4);
    st(holder + 0x40, actor, 8), st(holder + 0x48, generation, 4);
    st(actor + 0x18, generation + 99, 4), st(actor + 0x2c, 4, 4), st(actor + 0x260, gtext(name), 8);
    st(eu + 0x1300 + slot * 4, state, 4);   /* authored stand-in for native model-bind state, not a product offset */
    st(eu + 0x13bc + slot, 0, 1);
    return actor;
}
static int equip_refuse;
/* every piece requested: its kind and name; armour pieces land in the armour link of their kind (seen in a game: kind 8 in link 1, 9 in 2, 7 in 0) */
static struct { unsigned kind; char name[64]; } equipped[16];
static int equipped_n;
static unsigned armour_link(unsigned kind) { return 8 + (kind == 8 ? 1 : kind == 9 ? 2 : 0); }
static void fake_equip(Ctx *c) {
    calls[FN_EQUIP]++;
    const unsigned kind = (unsigned)c->x[1];
    const int armour = kind == 7 || kind == 8 || kind == 9;
    CHECK((kind == 0 || kind == 6 || armour) && c->x[3] == (armour ? 0u : 2u) && c->x[4] == UINT32_MAX && c->x[5] == 1 && c->x[6] == 0);
    const char *name = (const char *)gp(ld(c->x[2], 8));
    CHECK(armour ? !strncmp(name, "Armor_", 6) : !strncmp(name, kind ? "Weapon_Shield_" : "Weapon_Sword_", kind ? 14 : 13));
    if (equipped_n < 16) equipped[equipped_n].kind = kind, snprintf(equipped[equipped_n++].name, 64, "%s", name);
    if (!equip_refuse) give_piece(c->x[0], armour ? armour_link(kind) : kind ? 4 : 0, name, armour ? 0 : 2);
    clobber(c); c->x[0] = !equip_refuse;
}
static void fake_gear_state(Ctx *c) {
    calls[FN_GEAR_STATE]++;
    CHECK(c->x[1] == 0 || c->x[1] == 4);
    const unsigned state = (unsigned)ld(c->x[0] + 0x1300 + c->x[1] * 4, 4);
    clobber(c); c->x[0] = state;
}
static void fake_hand(Ctx *c) {
    calls[FN_HAND]++;
    CHECK((c->x[1] == 0 || c->x[1] == 4) && (c->x[2] == 1 || c->x[2] == 2));
    st(c->x[0] + 0x1300 + c->x[1] * 4, c->x[2], 4); /* request consumed immediately; lasting state survives */
    st(c->x[0] + 0x13bc + c->x[1], 0, 1);
    clobber(c);
}
static void fake_gear_remove(Ctx *c) {
    calls[FN_GEAR_REMOVE]++;
    CHECK((c->x[1] == 0 || c->x[1] == 4) && c->x[2] == 1 && !c->x[3] && !c->x[4] && !c->x[5] && !c->x[6] && c->x[7] == 1);
    st(c->x[0] + 0x30 + c->x[1] * 0x18, UINT32_MAX, 4);
    clobber(c);
}
/* (EquipmentUser, armour link slot, 0): the piece in the slot is removed, as the game's own "no tunic" does for slot 1 */
static unsigned removed_slot[16], removed_n;
static void fake_outfit_remove(Ctx *c) {
    calls[FN_OUTFIT_REMOVE]++;
    CHECK(c->x[1] < 13 && !c->x[2]);
    if (removed_n < 16) removed_slot[removed_n++] = (unsigned)c->x[1];
    st(c->x[0] + 0x30 + (8 + c->x[1]) * 0x18, UINT32_MAX, 4);
    clobber(c);
}
static A64Fn a64_lookup(uint64_t addr) {
    static const struct { uint64_t at; A64Fn fn; } t[FNS] = {
        {0x80392a70ull, fake_create}, {0x8038fbd0ull, fake_take}, {0x8038fde0ull, fake_drop}, {0x80b4e020ull, fake_find},
        {0x80b4e6e0ull, fake_free}, {0x80b4e2e0ull, fake_req_delete}, {0x800c6490ull, fake_delete}, {0x80c8fd60ull, fake_mtx},
        {0x802222a0ull, fake_play}, {0x837d57c0ull, fake_frame_get}, {0x837d5d70ull, fake_frame_set},
        {0x82e17b20ull, fake_equip}, {0x80d07ab0ull, fake_gear_state}, {0x80e54c40ull, fake_hand}, {0x82e1d1b0ull, fake_gear_remove},
        {0x810cceb0ull, fake_outfit_remove}};
    for (int i = 0; i < FNS; i++)
        if (t[i].at == addr) return i == missing_fn ? NULL : t[i].fn;
    return NULL;
}
static int total_calls(void) { int n = 0; for (int i = 0; i < FNS; i++) n += calls[i]; return n; }

#include OOT_COOP_PLAYERS_BODY

/* ---- the made-up game: Link, the map flag, the event manager */
static uint64_t link_actor, map_text, events, equip_text[3];
static void world_init(void) {
    for (int i = 0; i < 2; i++) regions[i].mem = calloc(1, regions[i].size);
    const uint64_t gd_holder = galloc(8), gd = galloc(0xd80), ev_holder = galloc(8), sys = galloc(0x460);
    st(0x84c9e180ull, gd_holder, 8), st(gd_holder, gd, 8);
    const uint64_t entries = galloc(0x108 * 8), table = galloc(8 * 16);
    map_text = galloc(64);
    st(gd + 0x608 + 0x08, 8, 4), st(gd + 0x608 + 0x10, entries, 8), st(gd + 0x608 + 0x18, table, 8), st(gd + 0x608 + 0x24, 16, 4);
    st(table + 8ull * (0x1d6189dau % 16), 0x1d6189dau, 4), st(table + 8ull * (0x1d6189dau % 16) + 4, 2, 4);
    st(entries + 2 * 0x108 + 0x68, map_text, 8);
    /* PlayerStatus.EquipArmor, EquipBoot and EquipHeadArmor: String64 flags in entries 3 to 5 */
    static const uint32_t equip_hash[3] = {0x008d7f0cu, 0xd107a85du, 0x59d9c7b3u};
    for (int i = 0; i < 3; i++) {
        equip_text[i] = galloc(64);
        st(table + 8ull * (equip_hash[i] % 16), equip_hash[i], 4), st(table + 8ull * (equip_hash[i] % 16) + 4, 3 + (uint64_t)i, 4);
        st(entries + (3 + (uint64_t)i) * 0x108 + 0x68, equip_text[i], 8);
    }
    events = galloc(0x100);
    st(0x84c9e090ull, ev_holder, 8), st(ev_holder, events, 8);
    the_mgr = galloc(0x100), the_queue = galloc(0x100);
    st(0x84eb1888ull, the_mgr, 8), st(0x84eb0d90ull, sys, 8), st(sys + 0x458, the_queue, 8);
    link_actor = galloc(0x800);
    st(link_actor + 0x260, gtext("Player_Child"), 8);
}
static void link_at(const char *map, float x, float y, float z, float yaw) {
    snprintf((char *)gp(map_text), 64, "%s", map);
    stf(link_actor + 0x31c, x), stf(link_actor + 0x320, y), stf(link_actor + 0x324, z);
    const float s = sinf(yaw), co = cosf(yaw), m[9] = {co, 0, s, 0, 1, 0, -s, 0, co};
    for (int i = 0; i < 9; i++) stf(link_actor + 0x328 + 4u * (unsigned)i, m[i]);
}
static Ctx ctx;
static void frame(uint64_t ms) {
    const Ctx before = ctx;
    now_ms += ms;
    hos_oot_coop_players_update(&ctx, link_actor);
    CHECK(!memcmp(&before, &ctx, sizeof ctx));   /* the guest's registers as they were */
}
static void fresh(void) {
    coop_pose_trace_close(&P.pose);   /* (a file the last case left open) */
    memset(&P, 0, sizeof P), P.lock = 7;   /* (7: the store's lock, for store_busy) */
    memset(&gameplay, 0, sizeof gameplay), presence = 1;
    native_playing = native_presence_play = NULL;
    owner_save = owner_area = 1, owner_offer = owner_rules = owner_terms = 1;
    allocations = refuse_alloc = 0;
    memset(calls, 0, sizeof calls);
    log_clear();
    sends = 0, sent_n = 0, playing = 1, accepted = 0, store_busy = 0, missing_fn = -1, refuse_create = 0, pos_fn = NULL, view_fn = NULL;
    memset(&view, 0, sizeof view);
    st(events + 104, 0, 8);
    unsetenv("HOS_COOP_PLAYERS"), unsetenv("HOS_COOP_PLAYERS_ACTOR"), unsetenv("HOS_COOP_PLAYERS_TEST"), unsetenv("HOS_COOP_TRACE");
    unsetenv("HOS_COOP_PLAYERS_ANIM"), unsetenv("HOS_COOP_POSE_TRACE"), unsetenv("HOS_COOP_FOLLOW"), unsetenv("HOS_COOP_TEST_DIE");
    ini_players = -1;
    assets_ready = 0;   /* legacy lifetime cases deliberately use the standing fallback */
    equip_refuse = 0, equipped_n = 0, removed_n = 0;
    snprintf(hos_main_build_id, sizeof hos_main_build_id, "%s", "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348");
}
/* a room of this player (1) and member 2, as the session's view says it */
static void room(int version) {
    view.state = COOP_JOINED, view.version = (unsigned)version, view.self = 1, view.n = 2;
    view.member[0].id = 1, view.member[0].session = 11, view.member[1].id = 2, view.member[1].session = 22;
}
static uint32_t their_pseq;
static void they_are_at(const char *map, float x, float y, float z, float yaw, uint8_t flags) {
    uint8_t b[COOP_MAX_MESSAGE];
    const size_t n = pos_bytes(b, ++their_pseq, (uint32_t)now_ms, map, x, y, z, yaw, flags);
    pos_fn(2, b, n, NULL);
}

static void game_side(const char *steps_path) {
    world_init();
    ctx.x[31] = 0x10000000ull + (3u << 20), ctx.x[19] = 19, ctx.x[30] = 30;
    link_at("Forest", 10, 5, 20, 0);

    /* the default: neither the environment nor the options file says, so the other players are shown (once co-op is on) */
    fresh();
    room(3);
    hos_oot_coop_players_start();
    CHECK(P.on && P.show && pos_fn && view_fn && P.store.others == 1 && logged("child/adult bodies configured as PouchPlayer_Child") &&
          !logged("coop_players is off"));

    /* off (coop_players=0 in the options file, which was the default before): registered all the same; until co-op is on and
       a save is played Link's update reads nothing */
    fresh();
    ini_players = 0;
    setenv("HOS_COOP_TRACE", "1", 1);
    room(3);
    hos_oot_coop_players_start();
    CHECK(P.on && !P.show && pos_fn && view_fn && P.store.others == 1 && !P.blocks && logged("the other players are not shown (coop_players is off)"));
    playing = 0;
    reads = 0, locks_taken = 0;
    for (int i = 0; i < 5; i++) frame(16);
    CHECK(!reads && !locks_taken && !total_calls() && !sends);
    /* in play it says this game's map and that a save is played, with no place, every 2 s, a change of map at once */
    playing = 1;
    link_at("Forest", 10, 5, 20, 0.5f);
    frame(16);
    CoopPos mine;
    CHECK(sends == 1 && coop_pos_parse(sent, sent_n, &mine) && !strcmp(mine.area, "Forest") &&
          mine.flags == (COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_SLOW) && !mine.pos[0] && !mine.pos[1] && !mine.pos[2] && !mine.yaw && !mine.nslots);
    frame(1000), frame(COOP_PLAYERS_SLOW_MS - 1001);
    CHECK(sends == 1);
    frame(1);
    CHECK(sends == 2);
    link_at("Field", 1, 2, 3, 0);
    frame(16);
    CHECK(sends == 2);
    frame(COOP_PLAYERS_SEND_MS - 16);
    CHECK(sends == 3 && coop_pos_parse(sent, sent_n, &mine) && !strcmp(mine.area, "Field") && mine.pseq == 3 && !mine.pos[0]);
    /* a member says where it is: kept for the Co-op tab (map, flags, age), and nothing is made, accepted or not */
    accepted = 1u << 2;
    their_pseq = 0;
    they_are_at("Field", 12, 5, 24, 1.0f, COOP_POS_IN_WORLD | COOP_POS_LOADED);
    frame(16), frame(16);
    char area[COOP_POS_TEXT + 1] = "?";
    uint8_t flags = 0;
    uint64_t age = 0;
    CHECK(!total_calls() && P.puppet[2].state == PP_NONE && !logged("coop: puppet: member 2"));
    CHECK(logged("coop: players: member 2 says: Field, in the world, child Link\n"));   /* (HOS_COOP_TRACE: once, at a change) */
    CHECK(hos_oot_coop_players_last(2, area, &flags, &age) == 1 && !strcmp(area, "Field") && flags == (COOP_POS_IN_WORLD | COOP_POS_LOADED) && age == 32);
    CHECK(hos_oot_coop_players_last(2, NULL, NULL, NULL) == 1 && !hos_oot_coop_players_last(1, area, &flags, &age) && !hos_oot_coop_players_last(3, NULL, NULL, NULL));
    CoopPos snapshot;
    CHECK(hos_oot_coop_players_snapshot(2, &snapshot, &age) && !strcmp(snapshot.area, "Field"));
    P.ticket[2].generation++;
    CHECK(!hos_oot_coop_players_snapshot(2, &snapshot, &age));   /* old acceptance/area generation cannot feed travel */
    P.ticket[2].generation--;
    /* the PvP receiver's read of the other body (hos_oot_coop_players_shown) says why it could not read it: a duel that ends on a read
       that failed for one update must name the condition (pvp2-d-01) */
    const char *why = NULL;
    CHECK(hos_oot_coop_players_shown(2, &snapshot, &age, &why) && !why && !strcmp(snapshot.area, "Field"));
    CHECK(hos_oot_coop_players_shown(2, &snapshot, &age, NULL) && !hos_oot_coop_players_shown(9, &snapshot, &age, NULL));   /* a reason is optional */
    CHECK(!hos_oot_coop_players_shown(9, &snapshot, &age, &why) && !strcmp(why, "no such member, or body presentation is off"));
    P.ticket[2].generation++;
    CHECK(!hos_oot_coop_players_shown(2, &snapshot, &age, &why) && !strcmp(why, "the body writer holds an older grant than the current one"));
    P.ticket[2].generation--;
    accepted = 0;
    CHECK(!hos_oot_coop_players_shown(2, &snapshot, &age, &why) && !strcmp(why, "the member is not accepted for bodies"));
    accepted = 1u << 2;
    store_busy = 1;
    CHECK(!hos_oot_coop_players_shown(2, &snapshot, &age, &why) && !strcmp(why, "the players lock was busy"));
    store_busy = 0;
    now_ms += COOP_PLAYERS_FRESH_MS;
    CHECK(!hos_oot_coop_players_shown(2, &snapshot, &age, &why) && !strcmp(why, "waiting for a fresh pose"));
    now_ms -= COOP_PLAYERS_FRESH_MS;
    CHECK(hos_oot_coop_players_shown(2, &snapshot, &age, &why));
    log_clear();
    they_are_at("Field", 12, 5, 25, 1.0f, COOP_POS_IN_WORLD | COOP_POS_LOADED);
    they_are_at("Field", 0, 0, 0, 0, COOP_POS_LOADED | COOP_POS_SLOW);
    CHECK(logged("member 2 says: Field, a save is played, not in the world, child Link, its game shows nobody") && !logged("in the world, child Link\n"));
    /* outside play the present's tick says so: a map change or a load (the last map), the title screen (no map), each at once */
    frame(100);
    CHECK(sends == 3);
    playing = 0;
    frame(16);
    CHECK(sends == 3 && !total_calls());
    hos_oot_coop_players_tick(1, 0);
    CHECK(sends == 4 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == (COOP_POS_LOADED | COOP_POS_SLOW) && !strcmp(mine.area, "Field") && !mine.pos[0]);
    frame(1000), hos_oot_coop_players_tick(1, 0);
    CHECK(sends == 4);
    frame(COOP_PLAYERS_SLOW_MS - 1000), hos_oot_coop_players_tick(1, 0);
    CHECK(sends == 5);
    frame(COOP_PLAYERS_SEND_MS), hos_oot_coop_players_tick(0, 0);
    CHECK(sends == 6 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == COOP_POS_SLOW && !mine.area[0]);
    /* in play again: Link's update sends at once; the tick sends nothing while it does */
    playing = 1;
    frame(COOP_PLAYERS_SEND_MS);
    CHECK(sends == 7 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == (COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_SLOW));
    frame(COOP_PLAYERS_SEND_MS), hos_oot_coop_players_tick(1, 1);
    CHECK(sends == 7);
    /* another build with the switch off (coop_players=0: unset, the other players are shown, and that build says so): nothing
       runs, not a word */
    fresh();
    ini_players = 0;
    snprintf(hos_main_build_id, sizeof hos_main_build_id, "%s", "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3349");
    hos_oot_coop_players_start();
    frame(16), hos_oot_coop_players_tick(1, 0);
    CHECK(!P.on && !pos_fn && !logat && !sends && !hos_oot_coop_players_last(2, NULL, NULL, NULL));

    /* another build of the game, or a routine that is not in the image: off, with one line */
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    snprintf(hos_main_build_id, sizeof hos_main_build_id, "%s", "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3349");
    hos_oot_coop_players_start();
    frame(16);
    CHECK(!P.on && !pos_fn && logged("the other players are not shown") && !total_calls());
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    missing_fn = FN_TAKE;
    hos_oot_coop_players_start();
    CHECK(!P.on && logged("the other players are not shown"));
    fresh();
    setenv("HOS_COOP_PLAYERS", "0", 1);   /* the environment over the options file */
    ini_players = 1;
    hos_oot_coop_players_start();
    CHECK(P.on && !P.show);

    /* on (the options file): a room joined before the start is taken from the session's view */
    fresh();
    ini_players = 1;
    room(3);
    hos_oot_coop_players_start();
    CHECK(P.on && P.show && pos_fn && view_fn && P.store.others == 1 && logged("child/adult bodies configured as PouchPlayer_Child"));
    their_pseq = 0;

    /* this game's own place goes out: map, place, facing, child; at most 15 a second */
    link_at("Forest", 10, 5, 20, 0.5f);
    frame(16);
    CHECK(sends == 1 && coop_pos_parse(sent, sent_n, &mine) && !strcmp(mine.area, "Forest") && mine.pos[0] == 10 && mine.pos[1] == 5 &&
          mine.pos[2] == 20 && fabsf(mine.yaw - 0.5f) < 1e-5f && mine.flags == (COOP_POS_IN_WORLD | COOP_POS_LOADED) && mine.pseq == 1);
    frame(16), frame(16);
    CHECK(sends == 1);
    frame(40);
    CHECK(sends == 2 && !total_calls());   /* nobody to show yet: no call into the game */

    /* member 2 is in this map but not accepted: not made */
    they_are_at("Forest", 12, 5, 24, 1.0f, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(!calls[FN_CREATE] && !logged("member 2 is in"));
    /* accepted: said in the log, asked for where it stands */
    accepted = 1u << 2;
    they_are_at("Forest", 12, 5, 24, 1.0f, COOP_POS_IN_WORLD);   /* fresh data after acceptance */
    frame(16);
    CHECK(calls[FN_CREATE] == 1 && !strcmp(made_name, "PouchPlayer_Child") && logged("coop: puppet: member 2 is in Forest at 12.00 5.00 24.00, child Link"));
    CHECK(made_place[0] == 12 && made_place[1] == 5 && made_place[2] == 24 && made_mode == 1);
    CHECK(fabsf(made_place[3] - cosf(1)) < 1e-5f && fabsf(made_place[5] - sinf(1)) < 1e-5f && made_place[7] == 1 &&
          fabsf(made_place[9] + sinf(1)) < 1e-5f && fabsf(made_place[11] - cosf(1)) < 1e-5f);                    /* the facing as a turn about +y */
    CHECK(made_place[12] == 1 && made_place[13] == 1 && made_place[14] == 1);                                 /* scale */
    CHECK(!created_stack[0] && !created_stack[2] && created_outcome == P.puppet[2].block + B_OUTCOME);
    CHECK(P.puppet[2].state == PP_ASKED);
    /* while the game makes it: no second request, nothing placed */
    frame(16), frame(16);
    CHECK(calls[FN_CREATE] == 1 && !calls[FN_TAKE] && !calls[FN_MTX]);
    /* made: taken once, then placed every frame where the member is */
    game_makes();
    they_are_at("Forest", 13, 5, 25, 1.0f, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(calls[FN_TAKE] == 1 && P.puppet[2].state == PP_SHOWN && P.puppet[2].actor == last_actor && P.made == 1 && logged("member 2 is shown as PouchPlayer_Child"));
    CHECK(calls[FN_MTX] == 1 && mtx_actor == last_actor && ld(P.puppet[2].block + B_REQUEST, 8) == 0);
    /* the first frame of a new body: the time shown is before both poses, so the oldest one (12 5 24) */
    CHECK(fabsf(mtx[3] - 12) < 1e-3f && fabsf(mtx[7] - 5) < 1e-3f && fabsf(mtx[11] - 24) < 1e-3f);
    frame(200);
    /* 200 ms on, with nothing newer: the place worked out for the member is carried on at the speed of its last two poses (1 m in x and z in 48 ms)
       for 100 ms, no further (what coop_players says it used: the poses and how far). The body is drawn by the follower on the even frame time
       (host/coop_follow.h), so after a frame this long it is on its way there, never past it, and then it settles exactly there */
    const float on = 100.0f / 48;
    CHECK(calls[FN_MTX] == 2 && P.place[2].at == COOP_PLACE_EXTRAPOLATED && fabsf(P.place[2].f - 1.0f) < 1e-6f && P.place[2].newest_pseq == their_pseq);
    CHECK(mtx[3] <= 13 + on + 1e-3f && mtx[11] <= 25 + on + 1e-3f && mtx[3] >= 11.9f && mtx[11] >= 23.9f);
    CHECK(mtx[3] < 13 + on - 1.0f && mtx[11] < 25 + on - 1.0f);   /* on its way, not there yet: the place as it is worked out is 2 m on (HOS_COOP_FOLLOW=0 draws that at once) */
    for (int i = 0; i < 40; i++) frame(16);
    CHECK(calls[FN_MTX] == 42 && fabsf(mtx[3] - (13 + on)) < 1e-3f && mtx[7] == 5 && fabsf(mtx[11] - (25 + on)) < 1e-3f && fabsf(ldf(last_actor + 0x31c) - (13 + on)) < 1e-3f &&
          fabsf(ldf(last_actor + 0x324) - (25 + on)) < 1e-3f && fabsf(ldf(last_actor + 0x2ec) - (13 + on)) < 1e-3f && fabsf(ldf(last_actor + 0x328) - cosf(1)) < 1e-5f);
    they_are_at("Forest", 14, 5, 26, 1.0f, COOP_POS_IN_WORLD);
    frame(200);
    CHECK(calls[FN_MTX] == 43 && calls[FN_CREATE] == 1 && calls[FN_TAKE] == 1);
    for (int i = 0; i < 40; i++) frame(16);   /* a pose a metre on is the jump after a cutscene: eased in, and it is there */
    CHECK(calls[FN_MTX] == 83 && fabsf(mtx[3] - 14) < 1e-3f && fabsf(mtx[11] - 26) < 1e-3f);

    /* the co-op thread holds the positions: this frame does nothing, the next goes on */
    store_busy = 1;
    frame(16);
    CHECK(calls[FN_MTX] == 83);
    store_busy = 0;

    /* An event holds poses (this game's own: Link's place from just before it goes out once with EVENT, and not again for 500 ms), but a real
       received map change still retires the owned remote actor immediately. */
    st(events + 104, 0x1234, 8);
    const int sends_before = sends;
    they_are_at("Field", 0, 0, 0, 0, COOP_POS_IN_WORLD);
    frame(300), frame(300);
    CHECK(calls[FN_MTX] == 83 && calls[FN_DELETE] == 1 && P.puppet[2].state == PP_NONE && sends == sends_before + 1);
    CHECK(coop_pos_parse(sent, sent_n, &mine) && mine.flags == (COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_EVENT) && mine.pos[0] == 10 && mine.pos[1] == 5 &&
          mine.pos[2] == 20);
    st(events + 104, 0, 8);

    /* The member's other-map body remains retired, with the explaining log preserved. */
    frame(16);
    CHECK(calls[FN_DELETE] == 1 && deleted_actor == last_actor && P.puppet[2].state == PP_NONE && P.deleted == 1);
    CHECK(logged("member 2 is hidden (in another map)") && logged("member 2 is in Field at 0.00 0.00 0.00, child Link (another map than this game's: not shown)"));
    CHECK(logged("coop: players: nobody is shown now: made 1, deleted 1 (1 by this game, 0 gone with their map), 0 still shown, 0 requests failed"));
    frame(16);
    CHECK(calls[FN_DELETE] == 1 && calls[FN_CREATE] == 1);

    /* The child family refuses an adult pose without creating an adult body, then accepts a fresh child pose. */
    log_clear();
    they_are_at("Forest", 14, 5, 26, 0, COOP_POS_IN_WORLD | COOP_POS_ADULT);
    frame(200);
    CHECK(calls[FN_CREATE] == 1 && P.puppet[2].state == PP_NONE);
    they_are_at("Forest", 14, 5, 26, 0, COOP_POS_IN_WORLD | COOP_POS_ADULT);
    frame(AGAIN_MS);
    CHECK(calls[FN_CREATE] == 1 && P.puppet[2].state == PP_NONE);
    they_are_at("Forest", 14, 5, 26, 0, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(calls[FN_CREATE] == 2 && !strcmp(made_name, "PouchPlayer_Child"));
    game_makes();
    frame(16);
    CHECK(calls[FN_TAKE] == 2 && P.made == 2 && P.puppet[2].state == PP_SHOWN);

    /* this game stops being played (its map changes, a save loads): what it made goes at that update, then nothing */
    const uint64_t second = last_actor;
    playing = 0;
    frame(16);
    CHECK(calls[FN_DELETE] == 2 && deleted_actor == second && P.deleted == 2 && P.puppet[2].state == PP_NONE);
    CHECK(logged("made 2, deleted 2 (2 by this game, 0 gone with their map), 0 still shown, 0 requests failed"));
    int before = total_calls();
    const int sent_before = sends;
    for (int i = 0; i < 10; i++) they_are_at("Forest", 14, 5, 26, 0, COOP_POS_IN_WORLD), frame(300);
    CHECK(total_calls() == before && sends == sent_before);
    playing = 1;

    /* Silence: existing body held through the grace, then removed. */
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(calls[FN_CREATE] == 3);
    game_makes();
    frame(16);
    CHECK(P.puppet[2].state == PP_SHOWN && P.made == 3);
    frame(COOP_PLAYERS_GRACE_MS - 100);
    CHECK(P.puppet[2].state == PP_SHOWN && calls[FN_DELETE] == 2);
    log_clear();
    frame(200);
    CHECK(P.puppet[2].state == PP_NONE && calls[FN_DELETE] == 3 && logged("member 2 is hidden (not heard)"));

    /* a request the game never makes: cancelled after 20 s out of the queue of pending creates, nothing left */
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(AGAIN_MS);
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(calls[FN_CREATE] == 4 && P.puppet[2].state == PP_ASKED);
    for (int i = 0; i < 21; i++) they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD), frame(1000);
    CHECK(calls[FN_FIND] == 1 && calls[FN_FREE] == 1 && !calls[FN_REQ_DELETE] && P.puppet[2].state == PP_NONE && P.failed == 1 && P.made == 3);
    CHECK(logged("was not made (not after 20 s)") && ld(P.puppet[2].block + B_REQUEST, 8) == 0);

    /* the member leaves while its actor is being made: the request is cancelled (its actor deleted when it was made already) */
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(AGAIN_MS);
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(calls[FN_CREATE] == 5 && P.puppet[2].state == PP_ASKED);
    pending = 0;   /* (the create ran, the actor is not taken) */
    view.n = 1, view.version = 4;
    view_fn(&view, NULL);
    log_clear();
    frame(16);
    CHECK(calls[FN_FIND] == 2 && calls[FN_REQ_DELETE] == 1 && calls[FN_FREE] == 1 && P.puppet[2].state == PP_NONE && P.failed == 2);
    CHECK(logged("member 2 is hidden (left the room)") && logged("coop: players: left the room: made 3, deleted 3"));
    /* an older view arriving late does not bring the member back */
    view.n = 2, view.version = 3;
    view_fn(&view, NULL);
    CHECK(P.store.others == 0);

    /* the game refuses a request: counted, tried again later, nothing kept */
    room(5);
    view_fn(&view, NULL);
    refuse_create = 1;
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(AGAIN_MS);
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(calls[FN_CREATE] == 6 && P.puppet[2].state == PP_NONE && P.failed == 3);
    frame(16);
    CHECK(calls[FN_CREATE] == 6);
    refuse_create = 0;

    /* the game removed the actor itself (another actor lives in its memory): not deleted again, counted as gone */
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(AGAIN_MS);
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(16);
    game_makes();
    frame(16);
    CHECK(P.puppet[2].state == PP_SHOWN && P.made == 4);
    st(last_actor + 0x18, 9999, 4);
    before = calls[FN_DELETE];
    const int placed = calls[FN_MTX];
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(P.puppet[2].state == PP_NONE && calls[FN_DELETE] == before && calls[FN_MTX] == placed && P.taken_away == 1 && logged("member 2's actor is gone"));
    /* the same when this game's map went with the actor in it (its memory gone: state 0): hidden, not deleted again */
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(AGAIN_MS);
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(16);
    game_makes();
    frame(16);
    CHECK(P.puppet[2].state == PP_SHOWN && P.made == 5);
    st(last_actor + 0x2c, 0, 4);
    playing = 0;
    log_clear();
    frame(16);
    CHECK(P.puppet[2].state == PP_NONE && calls[FN_DELETE] == before && P.taken_away == 2);
    CHECK(logged("made 5, deleted 5 (3 by this game, 2 gone with their map), 0 still shown"));
    playing = 1;

    /* on: while an event holds Link for 2.5 s the present says he stands in no map (no place), slowly; a member whose game
       shows nobody is never made. (The event begins 3 s after the last sample here, older than COOP_PLAYERS_EVENT_START_MS: no place to hold.) */
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    room(1);
    hos_oot_coop_players_start();
    link_at("Forest", 10, 5, 20, 0);
    frame(16);
    CHECK(sends == 1 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == (COOP_POS_IN_WORLD | COOP_POS_LOADED) && mine.pos[0] == 10);
    hos_oot_coop_players_tick(1, 1);
    CHECK(sends == 1);
    st(events + 104, 0x1234, 8);
    frame(3000), hos_oot_coop_players_tick(1, 1);
    CHECK(sends == 1);
    frame(6000), hos_oot_coop_players_tick(1, 1);
    CHECK(sends == 1);
    frame(2000), hos_oot_coop_players_tick(1, 1);
    CHECK(sends == 1);   /* missing pose is silence, never an invented map exit */
    st(events + 104, 0, 8);
    frame(COOP_PLAYERS_SEND_MS);
    CHECK(sends == 2 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == (COOP_POS_IN_WORLD | COOP_POS_LOADED));
    accepted = 1u << 2;
    their_pseq = 0;
    they_are_at("Forest", 10, 5, 21, 0, COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_SLOW);
    frame(16), frame(16);
    CHECK(!calls[FN_CREATE] && P.puppet[2].state == PP_NONE);

    /* HOS_COOP_TEST_DIE (a test switch; hold fold68-reload: HOS_COOP_TEST_SET of the PlayerStatus.Life Int did not kill Link, the game rewrites that Int from Link's own life cell within a frame; its
       first version looked for the life at Link's actor + 7184, where the game keeps something else (0x2f: "his life could not be found")): the object a life write is made through is found as
       host/hos_main.c's hos_oot_lift_player finds it, actor -> +624 components -> +800 movement (whose +24 is the actor) -> movement - 0x1d50 (the player object); its +7184 is the value object and
       the quarter hearts are the word at +8 of that (host/oot_coop_hits.c, where a hit's write goes). At Link's Nth update they are set to 0, once, with one log line; a graph that leads nowhere writes
       nothing and says so */
    {
        const uint64_t keep_actor = link_actor;
        fresh();
        setenv("HOS_COOP_PLAYERS", "1", 1), setenv("HOS_COOP_TEST_DIE", "3", 1);
        room(1);
        hos_oot_coop_players_start();
        link_actor = galloc(0x2000);
        st(link_actor + 0x260, gtext("Player_Child"), 8);
        const uint64_t components = galloc(0x400), player_object = galloc(0x2000), life_object = galloc(0x40), movement = player_object + 0x1d50;
        st(link_actor + 624, components, 8), st(components + 800, movement, 8), st(movement + 24, link_actor, 8);
        st(player_object + 7184, life_object, 8), st(life_object + 8, 16, 4);
        st(link_actor + 7184, 0x2f, 8);   /* (what the game keeps there: not a pointer) */
        link_at("Forest", 10, 5, 20, 0);
        frame(16), frame(16);
        CHECK(ld(life_object + 8, 4) == 16 && !logged("Link's life set to 0"));
        frame(16);
        CHECK(ld(life_object + 8, 4) == 0 && logged("coop: test: Link's life set to 0 (was 16 quarter hearts) at his update 3"));
        st(life_object + 8, 16, 4), log_clear();
        frame(16), frame(16);
        CHECK(ld(life_object + 8, 4) == 16 && !logged("Link's life set to 0"));   /* once */
        for (int broken = 0; broken < 3; broken++) {   /* a graph that leads nowhere: no components, a movement of another actor, no value object */
            fresh();
            setenv("HOS_COOP_PLAYERS", "1", 1), setenv("HOS_COOP_TEST_DIE", "1", 1);
            room(1);
            hos_oot_coop_players_start();
            st(link_actor + 624, broken == 0 ? 0 : components, 8), st(movement + 24, broken == 1 ? link_actor + 8 : link_actor, 8);
            st(player_object + 7184, broken == 2 ? 0 : life_object, 8), st(life_object + 8, 16, 4);
            link_at("Forest", 10, 5, 20, 0);
            frame(16);
            CHECK(logged("coop: test: HOS_COOP_TEST_DIE: Link's life could not be found") && !logged("life set to 0") && ld(life_object + 8, 4) == 16);
        }
        fresh();   /* not set: nothing */
        setenv("HOS_COOP_PLAYERS", "1", 1);
        room(1);
        hos_oot_coop_players_start();
        st(link_actor + 624, components, 8), st(movement + 24, link_actor, 8), st(player_object + 7184, life_object, 8), st(life_object + 8, 16, 4);
        for (int i = 0; i < 5; i++) frame(16);
        CHECK(ld(life_object + 8, 4) == 16 && !logged("coop: test:"));
        link_actor = keep_actor;
    }

    /* a pointer of the game that leads nowhere: nothing is read past it, nothing is done */
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    setenv("HOS_COOP_PLAYERS_ACTOR", "Thing_Child", 1);
    room(1);
    hos_oot_coop_players_start();
    CHECK(P.on && !strcmp(P.actor_name[0], "Thing_Child"));
    accepted = 1u << 2;
    const uint64_t holder = ld(0x84c9e180ull, 8);
    st(0x84c9e180ull, 0x7000000000ull, 8);   /* GameDataMgr's holder outside the guest: no map, so nothing */
    frame(16);
    CHECK(!sends && !total_calls());
    st(0x84c9e180ull, holder, 8);
    st(0x84eb1888ull, 0, 8);                 /* no actor manager: no request */
    their_pseq = 0;
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(sends == 1 && !calls[FN_CREATE] && P.failed == 1);
    st(0x84eb1888ull, the_mgr, 8);
    they_are_at("Forest", 1, 1, 1, 0, COOP_POS_IN_WORLD);
    frame(AGAIN_MS);
    CHECK(calls[FN_CREATE] == 1 && !strcmp(made_name, "Thing_Child"));   /* same native guard with the supported child family */
    stf(link_actor + 0x31c, NAN);            /* Link's own place not a number: nothing goes out */
    const int out_before = sends;
    frame(100);
    CHECK(sends == out_before);
    link_at("Forest", 10, 5, 20, 0);
    CHECK(!calls[FN_PLAY] && !calls[FN_FRAME_GET] && !calls[FN_FRAME_SET]);   /* diagnostic actor did not opt into animation */

    /* Missing generated assets: even with native animation components, the standing fallback does not replay slots. */
    static const char *const link_plays[2] = {"Wait", ""};
    CoopPos theirs = {.flags = COOP_POS_IN_WORLD, .area = "Forest", .pos = {3, 5, 3}, .nslots = 2, .slot = {{"Move", 7.0f}, {"Unknown", 1.0f}}};
    uint8_t tb[COOP_MAX_MESSAGE];
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    room(1);
    hos_oot_coop_players_start();
    link_control = give_anim(link_actor, 2, link_plays);
    accepted = 1u << 2, made_has_anim = 1;
    theirs.pseq = 1, theirs.t_ms = (uint32_t)now_ms;
    pos_fn(2, tb, coop_pos_pack(tb, sizeof tb, &theirs), NULL);
    frame(16);
    game_makes();
    frame(16), frame(16);
    CHECK(P.puppet[2].state == PP_SHOWN && calls[FN_MTX] == 2 && !calls[FN_PLAY] && !calls[FN_FRAME_GET] && !calls[FN_FRAME_SET]);
    CHECK(sends == 1 && coop_pos_parse(sent, sent_n, &mine) && mine.nslots == 0);

    /* animation (HOS_COOP_PLAYERS_ANIM=1): what Link plays goes out with his place, and a member's is played on its actor */
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    setenv("HOS_COOP_PLAYERS_ANIM", "1", 1);
    assets_ready = 1;
    room(1);
    hos_oot_coop_players_start();
    CHECK(P.anim && !strcmp(P.actor_name[0], "CoopPuppet_Child"));
    frame(16);
    CHECK(sends == 1 && coop_pos_parse(sent, sent_n, &mine) && mine.nslots == 1 && !strcmp(mine.slot[0].node, "Wait") && mine.slot[0].frame == 12.5f &&
          calls[FN_FRAME_GET] == 0);   /* (Link's second slot has no node: not sent) */
    const uint64_t sampled_slot = ld(ld(link_control + 0x20, 8), 8);
    for (int i = 0; i < 3; i++) {
        const float current = i == 0 ? 17.25f : i == 1 ? 1.0f : NAN;
        stf(sampled_slot + 0x10c, current);
        frame(COOP_PLAYERS_SEND_MS);
        CHECK(coop_pos_parse(sent, sent_n, &mine) && mine.nslots == 1);
        CHECK(mine.slot[0].frame == (isfinite(current) ? current : 0));
        CHECK(!calls[FN_FRAME_GET]);   /* duration must never become playback phase */
    }
    stf(sampled_slot + 0x10c, 12.5f);
    accepted = 1u << 2;
    made_has_anim = 1;
    {
        uint8_t b[COOP_MAX_MESSAGE];
        theirs.pseq = 1, theirs.t_ms = (uint32_t)now_ms;
        pos_fn(2, b, coop_pos_pack(b, sizeof b, &theirs), NULL);
        frame(16);
        game_makes();
        frame(16);
        CHECK(P.puppet[2].state == PP_SHOWN && calls[FN_PLAY] == 2);
        CHECK(played[0].actor == last_actor && !strcmp(played[0].node, "Move") && played[0].slot == 0 && played[0].rate == 1 && played[0].start == -1 &&
              played[0].blend == -1 && played[0].same == 1 && !strcmp(played[1].node, "Unknown") && played[1].slot == 1);
        CHECK(calls[FN_FRAME_SET] == 1 && frame_set.slot == 0 && frame_set.frame == 7.0f);   /* only the slot whose node the actor has */
        frame(16);
        CHECK(calls[FN_PLAY] == 2 && calls[FN_FRAME_SET] == 2);   /* the same nodes: not asked again, the frame set again */
        theirs.pseq = 2, theirs.t_ms = (uint32_t)now_ms, theirs.slot[0].frame = 9.0f;
        snprintf(theirs.slot[0].node, sizeof theirs.slot[0].node, "%s", "Wait");
        theirs.slot[1].node[0] = 0;   /* (a slot that plays nothing: not asked for) */
        pos_fn(2, b, coop_pos_pack(b, sizeof b, &theirs), NULL);
        frame(300);
        CHECK(calls[FN_PLAY] == 3 && !strcmp(played[2].node, "Wait") && frame_set.frame == 9.0f);
        /* another actor made for the member (it was hidden meanwhile): asked again for what the member plays */
        theirs.pseq = 3, theirs.t_ms = (uint32_t)now_ms;
        snprintf(theirs.area, sizeof theirs.area, "%s", "Field");
        pos_fn(2, b, coop_pos_pack(b, sizeof b, &theirs), NULL);
        frame(300);
        CHECK(P.puppet[2].state == PP_NONE);
        theirs.pseq = 4, theirs.t_ms = (uint32_t)now_ms;
        snprintf(theirs.area, sizeof theirs.area, "%s", "Forest");
        pos_fn(2, b, coop_pos_pack(b, sizeof b, &theirs), NULL);
        frame(AGAIN_MS);
        theirs.pseq = 5, theirs.t_ms = (uint32_t)now_ms;
        pos_fn(2, b, coop_pos_pack(b, sizeof b, &theirs), NULL);
        frame(16);
        game_makes();
        const int asked_before = calls[FN_PLAY];
        frame(16);
        CHECK(P.puppet[2].state == PP_SHOWN && calls[FN_PLAY] == asked_before + 1 && played[(asked_before) & 7].actor == last_actor);
    }

    /* An old build or a conflicting mod cannot silently request an unregistered actor. */
    fresh();
    assets_ready = 0;
    setenv("HOS_COOP_PLAYERS", "1", 1);
    setenv("HOS_COOP_PLAYERS_ANIM", "1", 1);
    hos_oot_coop_players_start();
    CHECK(!P.anim && !strcmp(P.actor_name[0], "PouchPlayer_Child") && !strcmp(P.actor_name[1], "PouchPlayer_Adult") && logged("animation unavailable"));
    fresh();
    assets_ready = 0;
    setenv("HOS_COOP_PLAYERS", "1", 1);
    setenv("HOS_COOP_PLAYERS_ANIM", "1", 1);
    setenv("HOS_COOP_PLAYERS_ACTOR", "LocalChild", 1);
    hos_oot_coop_players_start();
    CHECK(P.anim && !strcmp(P.actor_name[0], "LocalChild"));

    /* the test's made-up member: its places come from the file through the same message path (its lines of places carry
       no animation, whatever Link plays) */
    fresh();
    assets_ready = 1;
    setenv("HOS_COOP_PLAYERS_ANIM", "1", 1);
    setenv("HOS_COOP_PLAYERS", "1", 1);
    setenv("HOS_COOP_PLAYERS_TEST", steps_path, 1);
    room(1), view.member[1].id = 8, view.member[1].session = 2, accepted = 1u << 8;
    hos_oot_coop_players_start();
    CHECK(P.on && P.test && P.nsteps == 10 && !pos_fn && logged("member 8 is made up"));
    link_at("Forest", 10, 5, 20, 0);
    frame(16);
    CHECK(calls[FN_CREATE] == 1 && !strcmp(made_name, "Test_Actor") && made_place[0] == 9 && made_place[1] == 5 && made_place[2] == 22);
    CHECK(logged("coop: puppet: member 8 is in Forest at 9.00 5.00 22.00"));
    game_makes();
    frame(100);
    CHECK(P.puppet[8].state == PP_SHOWN && !calls[FN_PLAY] && !calls[FN_FRAME_GET]);
    frame(2900), frame(100), frame(100);       /* 3.2 s: between the lines at 2 s and 4 s, six tenths of the way less the 100 ms it is shown behind */
    CHECK(mtx[3] < 9 && mtx[3] > 7 && mtx[11] > 22 && mtx[11] < 24);
    frame(1000), frame(100), frame(100);       /* past 4 s: there */
    CHECK(fabsf(mtx[3] - 7) < 1e-3f && fabsf(mtx[11] - 24) < 1e-3f);
    frame(1000), frame(100);                   /* past 5 s: another map */
    CHECK(P.puppet[8].state == PP_NONE && calls[FN_DELETE] == 1 && logged("member 8 is in Elsewhere"));
    frame(1000), frame(100);                   /* past 6 s: gone: silent */
    frame(COOP_PLAYERS_FRESH_MS);
    CHECK(logged("made 1, deleted 1"));
    frame(3000), frame(100);                   /* past 12 s: a place in the map's own coordinates, wherever Link stood at the start */
    CHECK(calls[FN_CREATE] == 2 && made_place[0] == 30 && made_place[1] == 6 && made_place[2] == 40);
    game_makes();
    frame(100);
    CHECK(P.puppet[8].state == PP_SHOWN && fabsf(mtx[3] - 30) < 1e-3f && fabsf(mtx[7] - 6) < 1e-3f && fabsf(mtx[11] - 40) < 1e-3f);
    CHECK(fabsf(mtx[2] - 1) < 1e-3f && fabsf(mtx[0]) < 1e-3f);   /* facing 90 degrees: forward is +x */
    frame(1500), frame(100), frame(100), frame(100), frame(100);   /* past 14 s: at the last line's place (the 4 m after a long frame are eased in over a quarter second) */
    CHECK(fabsf(mtx[11] - 44) < 1e-3f);

    /* HOS_COOP_FOLLOW=0 (a diagnostic for before/after traces): a body is drawn at the place as it is worked out, at once and not eased in from where the game made it */
    fresh();
    setenv("HOS_COOP_FOLLOW", "0", 1);
    ini_players = 1;
    room(3);
    hos_oot_coop_players_start();
    CHECK(P.on && P.show && !P.follow && logged("HOS_COOP_FOLLOW is off"));
    their_pseq = 0;
    link_at("Forest", 10, 5, 20, 0.5f);
    accepted = 1u << 2;
    they_are_at("Forest", 12, 5, 24, 1.0f, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(calls[FN_CREATE] == 1);
    game_makes();
    they_are_at("Forest", 13, 5, 25, 1.0f, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(P.puppet[2].state == PP_SHOWN && calls[FN_MTX] == 1 && fabsf(mtx[3] - 12) < 1e-3f && fabsf(mtx[7] - 5) < 1e-3f && fabsf(mtx[11] - 24) < 1e-3f);
    frame(200);   /* the same 200 ms as the case above, the poses 16 ms apart here: the carried-on place (100 ms at 1 m per 16 ms), at once */
    CHECK(calls[FN_MTX] == 2 && fabsf(mtx[3] - (13 + 100.0f / 16)) < 1e-3f && fabsf(mtx[11] - (25 + 100.0f / 16)) < 1e-3f);
    fresh();
    ini_players = 1;
    room(3);
    hos_oot_coop_players_start();
    CHECK(P.follow);   /* on unless one says no */
    fresh();
    setenv("HOS_COOP_FOLLOW", "off", 1);   /* (after fresh(), which clears it) */
    ini_players = 1;
    room(3);
    hos_oot_coop_players_start();
    CHECK(P.show && !P.follow);
    /* Revoke and restore permission between receipt and the game update: an old queued pose cannot create a body. */
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    room(1), accepted = 1u << 2;
    hos_oot_coop_players_start();
    presence = 0, reads = 0;
    for (int i = 0; i < 5; i++) frame(16);
    CHECK(!reads && !total_calls() && !sends && !P.blocks);
    presence = 1;
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    presence = 0; owner_context();
    presence = 1; owner_context();
    frame(16);
    CHECK(!calls[FN_CREATE] && !P.blocks);
    uint8_t replay[COOP_MAX_MESSAGE];
    const size_t replay_n = pos_bytes(replay, their_pseq, (uint32_t)now_ms, "Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    pos_fn(2, replay, replay_n, NULL);
    frame(16);
    CHECK(!calls[FN_CREATE] && !P.store.r[2].n);   /* a new grant is not a replay-window reset */
    they_are_at("Forest", 8, 2, 9, 0, COOP_POS_IN_WORLD);
    frame(16);
    CHECK(calls[FN_CREATE] == 1 && P.store.r[2].n == 1 && made_place[0] == 8 && made_place[2] == 9);
    const CoopGameplayWriter second_writer = gameplay.writer[COOP_GAMEPLAY_BODIES];
    CHECK(!hos_oot_coop_gameplay_register(&second_writer));
    /* Native animation storage is bounded independently from the packet's slot count. */
    CoopPos bounded = {0};
    const uint64_t control = anim_control(&ctx, link_actor), parts = ld(link_actor + A_PARTS, 8);
    const int gets_before = calls[FN_FRAME_GET];
    CHECK(control);
    st(control + 0x18, 65, 4);
    anim_read(&ctx, link_actor, &bounded);
    CHECK(!bounded.nslots && calls[FN_FRAME_GET] == gets_before);
    st(control + 0x18, 2, 4);
    st(link_actor + A_PARTS, 0, 8);
    anim_read(&ctx, link_actor, &bounded);
    CHECK(!bounded.nslots && calls[FN_FRAME_GET] == gets_before);
    st(link_actor + A_PARTS, parts, 8);
    made_has_anim = 0;
    st(link_actor + 0x270, 0, 8);
    /* Deferring storage until permission must not turn startup OOM into a per-frame allocation retry. */
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    room(1), accepted = 1u << 2;
    hos_oot_coop_players_start();
    refuse_alloc = 1;
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    for (int i = 0; i < 5; i++) frame(16);
    CHECK(allocations == 1 && !P.blocks && !calls[FN_CREATE] && P.storage_failed && logged("no bodies are created this start"));
    printf("coop players: the game's side: asked for, taken, placed, deleted; nothing while not played or in an event; counts say what was made and deleted\n");
}

static void body_gear(void) {
    static const char *const nodes[2] = {"Move", ""};
    CoopPos pose = {.flags = COOP_POS_IN_WORLD | COOP_POS_ADULT, .area = "Forest", .pos = {7, 5, 9},
                    .nslots = 1, .slot = {{"Move", 4}}, .sword = COOP_SWORD_MASTER, .shield = COOP_SHIELD_HYLIAN, .hands = 3};
    uint8_t bytes[COOP_MAX_MESSAGE];
    fresh();
    assets_ready = 1, ini_players = 1, presence = COOP_PRESENCE_SUPPORTED;
    room(1), accepted = 1u << 2;
    st(link_actor + A_FILE, gtext("Player_Adult"), 8);
    st(link_actor + A_PARTS, 0, 8);
    link_control = give_anim(link_actor, 2, nodes);
    const uint64_t own_eu = give_equipment(link_actor);
    give_piece(own_eu, 0, "Weapon_Sword_Master", 1);
    give_piece(own_eu, 4, "Weapon_Shield_Hylian", 2);
    hos_oot_coop_players_start();
    CHECK(P.anim && P.gear && !getenv("HOS_COOP_PLAYERS_ANIM")); /* local switch alone */
    CHECK(!strcmp(P.actor_name[1], "CoopPuppet_Adult"));
    frame(100);
    CoopPos mine;
    CHECK(coop_pos_parse(sent, sent_n, &mine) && (mine.flags & COOP_POS_ADULT) && mine.sword == COOP_SWORD_MASTER &&
          mine.shield == COOP_SHIELD_HYLIAN && mine.hands == COOP_HAND_SWORD && mine.nslots == 1);
    CHECK(!ld(own_eu + 0x13bc, 1)); /* transient request cleared; not falsely sheathed */
    for (unsigned invalid = 0; invalid < 5; invalid++) {
        if (invalid == 1 || invalid == 2) continue;
        CoopPos unavailable = {.flags = COOP_POS_ADULT};
        st(own_eu + 0x1300, invalid, 4);
        equipment_read(&ctx, link_actor, &unavailable);
        CHECK(!unavailable.sword && !(unavailable.hands & COOP_HAND_SWORD));
    }
    st(own_eu + 0x1300, 1, 4);
    pose.pseq = ++their_pseq, pose.t_ms = (uint32_t)now_ms;
    pos_fn(2, bytes, coop_pos_pack(bytes, sizeof bytes, &pose), NULL);
    frame(16);
    CHECK(P.puppet[2].state == PP_ASKED && !strcmp(made_name, "CoopPuppet_Adult"));
    made_has_anim = 1; game_makes();
    const uint64_t remote_eu = give_equipment(last_actor);
    frame(16);
    CHECK(calls[FN_EQUIP] == 2 && !calls[FN_HAND] && calls[FN_PLAY] == 1);
    frame(16);
    CHECK(calls[FN_HAND] == 2 && calls[FN_EQUIP] == 2 && calls[FN_TAKE] == 1);
    frame(16);
    CHECK(calls[FN_HAND] == 2 && calls[FN_EQUIP] == 2); /* no duplicate updater or repeated consumed request */
    CHECK(ld(remote_eu + 0x1300, 4) == 1 && ld(remote_eu + 0x1310, 4) == 1);
    pose.hands = 0, pose.pseq++, pose.t_ms = (uint32_t)now_ms;
    pos_fn(2, bytes, coop_pos_pack(bytes, sizeof bytes, &pose), NULL);
    frame(200);
    CHECK(calls[FN_HAND] == 4 && ld(remote_eu + 0x1300, 4) == 2 && ld(remote_eu + 0x1310, 4) == 2);
    /* Unknown data removes prior gear; no arbitrary names or unsupported-age equipment. */
    pose.sword = pose.shield = 255, pose.pseq++, pose.t_ms = (uint32_t)now_ms;
    pos_fn(2, bytes, coop_pos_pack(bytes, sizeof bytes, &pose), NULL);
    frame(200);
    CHECK(calls[FN_GEAR_REMOVE] == 2 && calls[FN_EQUIP] == 2);
    CHECK(!equipment_actor(&ctx, remote_eu, 0) && !equipment_actor(&ctx, remote_eu, 1));
    CHECK(!gear_id(0, COOP_SWORD_MASTER, 0) && !gear_id(0, COOP_SWORD_KOKIRI, 1));
    CHECK(!gear_id(1, COOP_SHIELD_MIRROR, 0) && !gear_id(1, COOP_SHIELD_DEKU, 1));
    /* A recycled native holder cannot disclose the replacement's equipment. */
    give_piece(own_eu, 0, "Weapon_Sword_Master", 1);
    st(own_eu + 0x30, 1234567, 4);
    CoopPos sample = {.flags = COOP_POS_ADULT};
    equipment_read(&ctx, link_actor, &sample);
    CHECK(!sample.sword && !(sample.hands & COOP_HAND_SWORD));
    /* Missing components: no native equipment calls, including a component with the wrong owner. */
    int count = total_calls();
    const uint64_t parts = ld(last_actor + A_PARTS, 8);
    st(parts + 0x200, 0, 8);
    equipment_play(&ctx, &P.puppet[2], &pose, now_ms);
    CHECK(total_calls() == count);
    st(parts + 0x200, own_eu, 8);
    equipment_play(&ctx, &P.puppet[2], &pose, now_ms);
    CHECK(total_calls() == count);
    st(parts + 0x200, remote_eu, 8);
    /* A stale body generation may not move, animate, equip or delete an unrelated replacement. */
    st(last_actor + A_ID, 123456, 4);
    count = total_calls(); const int read_calls = calls[FN_FRAME_GET] + calls[FN_GEAR_STATE];
    frame(16);
    CHECK(P.puppet[2].state == PP_NONE && total_calls() - count == calls[FN_FRAME_GET] + calls[FN_GEAR_STATE] - read_calls);
    /* Adult-only permission is not child consent; no age interpolation survives the transition. */
    presence = COOP_PRESENCE_ADULT_BODY;
    pose.flags = COOP_POS_IN_WORLD, pose.sword = COOP_SWORD_KOKIRI, pose.shield = COOP_SHIELD_DEKU;
    pose.pseq++, pose.t_ms = (uint32_t)now_ms;
    pos_fn(2, bytes, coop_pos_pack(bytes, sizeof bytes, &pose), NULL);
    CHECK(P.store.r[2].n == 1);
    frame(AGAIN_MS);
    CHECK(P.puppet[2].state == PP_NONE);
    /* Permission off and co-op off: no guest reads/calls, locks, sending or allocation. */
    presence = 0; frame(16);
    reads = locks_taken = 0; count = total_calls(); const int sent_before = sends, allocated = allocations;
    frame(100), hos_oot_coop_players_tick(1, 1);
    CHECK(!reads && !locks_taken && total_calls() == count && sends == sent_before && allocations == allocated);
    P.on = 0; frame(100);
    CHECK(!reads && !locks_taken && total_calls() == count);
    /* Fallback is explicitly adult, once per start, never silently a child. */
    fresh(); ini_players = 1; presence = COOP_PRESENCE_SUPPORTED; room(1); accepted = 1u << 2;
    st(link_actor + A_PARTS, 0, 8);
    hos_oot_coop_players_start();
    CHECK(!P.anim && !strcmp(P.actor_name[1], "PouchPlayer_Adult") && logged("correct age"));
    const size_t logged_before = logat;
    hos_oot_coop_players_start(); CHECK(logat == logged_before);
    pose.flags = COOP_POS_IN_WORLD | COOP_POS_ADULT, pose.pseq++, pose.t_ms = (uint32_t)now_ms;
    pos_fn(2, bytes, coop_pos_pack(bytes, sizeof bytes, &pose), NULL);
    frame(16); CHECK(!strcmp(made_name, "PouchPlayer_Adult"));
    /* Child gear uses its own family; equipment permission off removes it and stops disclosure. */
    fresh(); ini_players = 1; presence = COOP_PRESENCE_SUPPORTED; room(1); accepted = 1u << 2;
    st(link_actor + A_FILE, gtext("Player_Child"), 8);
    hos_oot_coop_players_start();
    pose.flags = COOP_POS_IN_WORLD, pose.sword = COOP_SWORD_KOKIRI, pose.shield = COOP_SHIELD_DEKU, pose.hands = 3;
    pose.pseq++, pose.t_ms = (uint32_t)now_ms;
    pos_fn(2, bytes, coop_pos_pack(bytes, sizeof bytes, &pose), NULL);
    frame(16); game_makes(); give_equipment(last_actor); frame(16); frame(16);
    CHECK(calls[FN_EQUIP] == 2 && calls[FN_HAND] == 2 && !strcmp(P.puppet[2].name, "PouchPlayer_Child"));
    presence = COOP_PRESENCE_CHILD_BODY;
    pose.pseq++, pose.t_ms = (uint32_t)now_ms;
    pos_fn(2, bytes, coop_pos_pack(bytes, sizeof bytes, &pose), NULL);
    frame(100);
    CHECK(calls[FN_GEAR_REMOVE] == 2 && coop_pos_parse(sent, sent_n, &mine) && !mine.sword && !mine.shield && !mine.hands);
    /* Local animation override works with generated packs present. */
    fresh(); assets_ready = 1, ini_players = 1;
    setenv("HOS_COOP_PLAYERS_ANIM", "off", 1);
    hos_oot_coop_players_start();
    CHECK(!P.anim && !strcmp(P.actor_name[0], "PouchPlayer_Child"));
    /* Full local display off (coop_players=0: unset it is on) never samples native animation or equipment. */
    fresh(); assets_ready = 1; ini_players = 0; presence = COOP_PRESENCE_SUPPORTED; room(1);
    st(link_actor + A_FILE, gtext("Player_Child"), 8);
    give_anim(link_actor, 2, nodes); give_equipment(link_actor);
    hos_oot_coop_players_start(); frame(100);
    CHECK(!P.anim && !P.gear && !total_calls() && !P.blocks);
    puts("coop players: adult/default animation, bounded gear, lasting draw state, missing components, stale generations and off paths passed");
}

static void worn(const char *armor, const char *boot, const char *head) {
    const char *name[3] = {armor, boot, head};
    for (int i = 0; i < 3; i++) snprintf((char *)gp(equip_text[i]), 64, "%s", name[i]);
}

/* The outfit (v4): read from the game data's chosen names, fitted to the age, gated by the equipment permission, carried by the codec. */
static void outfit_sender(void) {
    CoopPos adult = {.flags = COOP_POS_IN_WORLD | COOP_POS_ADULT}, child = {.flags = COOP_POS_IN_WORLD}, me;
    uint8_t bytes[COOP_MAX_MESSAGE];
    fresh();
    worn("Armor_Adult_Goron", "Armor_Adult_HeavyBoot", "");
    me = adult; outfit_read(&ctx, &me);
    CHECK(me.tunic == COOP_TUNIC_GORON && me.boots == COOP_BOOTS_IRON && me.mask == COOP_MASK_NONE);
    worn("Armor_Adult_Zora", "Armor_Adult_HoverBoot", "Armor_Child_Mask_Bunny");
    me = adult; outfit_read(&ctx, &me);
    CHECK(me.tunic == COOP_TUNIC_ZORA && me.boots == COOP_BOOTS_HOVER && me.mask == COOP_MASK_NONE);   /* a mask is the child's */
    worn("Armor_Adult_Normal", "", "");
    me = adult; outfit_read(&ctx, &me);
    CHECK(me.tunic == COOP_TUNIC_KOKIRI && !me.boots && !me.mask);
    worn("Armor_Adult_Goron", "Armor_Adult_HeavyBoot", "Armor_Child_Mask_Bunny");
    me = child; outfit_read(&ctx, &me);
    CHECK(!me.tunic && !me.boots && me.mask == COOP_MASK_BUNNY);   /* the child has neither the adult's tunics nor boots */
    worn("Obj_Armor_Child_Normal", "", "Armor_Child_Mask_Zora");
    me = child; outfit_read(&ctx, &me);
    CHECK(me.tunic == COOP_TUNIC_KOKIRI && me.mask == COOP_MASK_ZORA);
    worn("Armor_Adult_Mystery", "Armor_Adult_HeavyBoot_B", "not a mask");
    me = adult; outfit_read(&ctx, &me);
    CHECK(!me.tunic && !me.boots && !me.mask);   /* a name the table does not have is nothing */
    /* the permission: without equipment (16) the three outfit bytes are never sent */
    worn("Armor_Adult_Goron", "Armor_Adult_HeavyBoot", "");
    P.show = 1, presence = COOP_PRESENCE_BODIES | COOP_PRESENCE_EQUIPMENT;
    me = adult; outfit_read(&ctx, &me); place_hidden(&me);
    CHECK(me.tunic == COOP_TUNIC_GORON && me.boots == COOP_BOOTS_IRON);
    presence = COOP_PRESENCE_BODIES;
    me = adult; outfit_read(&ctx, &me); place_hidden(&me);
    CHECK(!me.tunic && !me.boots && !me.mask && !me.sword);
    /* the codec carries what was read */
    me = adult, me.tunic = COOP_TUNIC_ZORA, me.boots = COOP_BOOTS_HOVER;
    const size_t n = coop_pos_pack(bytes, sizeof bytes, &me);
    CoopPos got;
    CHECK(n && coop_pos_parse(bytes, n, &got) && got.tunic == COOP_TUNIC_ZORA && got.boots == COOP_BOOTS_HOVER && !got.mask);
    puts("coop players: the outfit is read from the chosen names, fitted to the age, sent only with the equipment permission, and carried by POS4");
}

/* ---- the outfit on a body (POS v4): the member's tunic, boots and mask are asked of its equipment user by kind (the game's own names
   of the kinds: ArmorUpper 8, ArmorLower 9, ArmorHead 7), removed through the game's armour-link removal when they change or go,
   fitted to the age, within the equipment permission; nothing but this adapter's own pieces is ever removed. */
static const char *worn_at(uint64_t eu, unsigned link) {
    const uint64_t actor = piece_at(&ctx, eu, link);
    return actor ? (const char *)gp(ld(actor + A_FILE, 8)) : "";
}
static void outfit_send(CoopPos *pose) {
    uint8_t bytes[COOP_MAX_MESSAGE];
    pose->pseq = ++their_pseq, pose->t_ms = (uint32_t)now_ms;
    pos_fn(2, bytes, coop_pos_pack(bytes, sizeof bytes, pose), NULL);
}
/* A pose's outfit is worked on once the time drawn has reached the pose: that is the delay later, COOP_PLAYERS_BEHIND_MS at the least and
   COOP_PLAYERS_BEHIND_MAX_MS at most, which of them the link's rule says: it keeps the least for a clean link (15 poses a second), and raises
   it for one that delivers sparsely or late, as the poses here do (200 ms apart, and 2 s). So a step that expects a change waits for it, a frame
   at a time, for no longer than the longest delay and the frames after it (a removal, then the asking) take, and then lets two frames more
   pass, in which the body sees the piece it asked for worn (that ends its count of requests); a step that expects nothing waits that long
   and two frames more, so that what it expects not to happen had the time to. */
#define OUTFIT_WAIT_MS (COOP_PLAYERS_BEHIND_MAX_MS + 100)
static int wait_calls(int fn, int n) {   /* until the game's routine fn has been called n times; whether it has */
    for (int waited = 0; calls[fn] < n && waited < OUTFIT_WAIT_MS; waited += 16) frame(16);
    return calls[fn] >= n;
}
static void settle(void) {
    for (int waited = 0; waited < OUTFIT_WAIT_MS; waited += 16) frame(16);
    frame(16), frame(16);
}
/* a fresh game (missing_routine: the fixture's routine that is not in the image, or -1; env: the local outfit switch, or NULL) with member 2's
   body made (an adult or a child, as the pose says) and its first outfit asked for: its equipment user */
static uint64_t outfit_body(CoopPos *pose, int missing_routine, const char *env) {
    fresh();
    missing_fn = missing_routine;
    if (env) setenv("HOS_COOP_PLAYERS_OUTFIT", env, 1);
    ini_players = 1, presence = COOP_PRESENCE_SUPPORTED;
    room(1), accepted = 1u << 2;
    st(link_actor + A_FILE, gtext(pose->flags & COOP_POS_ADULT ? "Player_Adult" : "Player_Child"), 8);
    st(link_actor + A_PARTS, 0, 8);
    setenv("HOS_COOP_TRACE", "1", 1);   /* (the trace says when the asking is given up) */
    hos_oot_coop_players_start();
    unsetenv("HOS_COOP_PLAYERS_OUTFIT"), unsetenv("HOS_COOP_TRACE");
    outfit_send(pose), frame(16);
    CHECK(P.puppet[2].state == PP_ASKED);
    game_makes();
    const uint64_t eu = give_equipment(last_actor);
    frame(16);
    return eu;
}
static void outfit_receiver(void) {
    CoopPos pose = {.flags = COOP_POS_IN_WORLD | COOP_POS_ADULT, .area = "Forest", .pos = {7, 5, 9}, .tunic = COOP_TUNIC_GORON, .boots = COOP_BOOTS_IRON};
    uint64_t eu = outfit_body(&pose, -1, NULL);
    /* the tunic is ArmorUpper (kind 8), the boots ArmorLower (kind 9); an adult has no mask; the sword and shield (none) ask nothing */
    CHECK(P.outfit && P.puppet[2].state == PP_SHOWN && calls[FN_EQUIP] == 2);
    CHECK(equipped[0].kind == 8 && !strcmp(equipped[0].name, "Armor_Adult_Goron") && equipped[1].kind == 9 && !strcmp(equipped[1].name, "Armor_Adult_HeavyBoot"));
    CHECK(!strcmp(worn_at(eu, 9), "Armor_Adult_Goron") && !strcmp(worn_at(eu, 10), "Armor_Adult_HeavyBoot") && !calls[FN_OUTFIT_REMOVE]);
    for (int i = 0; i < 4; i++) outfit_send(&pose), frame(200);
    CHECK(calls[FN_EQUIP] == 2 && !calls[FN_OUTFIT_REMOVE] && !calls[FN_GEAR_REMOVE]);   /* worn: not asked again, nothing removed */
    /* another tunic: the worn piece goes (its armour link, slot 1), then the new one is asked for */
    pose.tunic = COOP_TUNIC_ZORA, outfit_send(&pose);
    CHECK(wait_calls(FN_OUTFIT_REMOVE, 1));
    CHECK(calls[FN_OUTFIT_REMOVE] == 1 && removed_slot[0] == 1 && !*worn_at(eu, 9) && calls[FN_EQUIP] == 2);
    frame(16);
    CHECK(calls[FN_EQUIP] == 3 && equipped[2].kind == 8 && !strcmp(equipped[2].name, "Armor_Adult_Zora") && !strcmp(worn_at(eu, 9), "Armor_Adult_Zora"));
    /* the Kokiri tunic is the body's own: the piece goes and nothing is asked; the boots stay */
    pose.tunic = COOP_TUNIC_KOKIRI, outfit_send(&pose);
    CHECK(wait_calls(FN_OUTFIT_REMOVE, 2));
    frame(16), frame(16);
    CHECK(calls[FN_OUTFIT_REMOVE] == 2 && removed_slot[1] == 1 && !*worn_at(eu, 9) && calls[FN_EQUIP] == 3 && !strcmp(worn_at(eu, 10), "Armor_Adult_HeavyBoot"));
    /* other boots: removed (ArmorLower's link, slot 2), then asked; none: removed */
    pose.boots = COOP_BOOTS_HOVER, outfit_send(&pose);
    CHECK(wait_calls(FN_EQUIP, 4));
    frame(16), frame(16);
    CHECK(calls[FN_OUTFIT_REMOVE] == 3 && removed_slot[2] == 2 && calls[FN_EQUIP] == 4 && equipped[3].kind == 9 &&
          !strcmp(equipped[3].name, "Armor_Adult_HoverBoot") && !strcmp(worn_at(eu, 10), "Armor_Adult_HoverBoot"));
    pose.boots = COOP_BOOTS_NONE, outfit_send(&pose);
    CHECK(wait_calls(FN_OUTFIT_REMOVE, 4));
    frame(16), frame(16);
    CHECK(calls[FN_OUTFIT_REMOVE] == 4 && removed_slot[3] == 2 && calls[FN_EQUIP] == 4 && !*worn_at(eu, 10));
    /* a mask is the child's, the child's other age's tunics and a number this build does not know are nothing: asked for nothing */
    pose.mask = COOP_MASK_BUNNY, pose.tunic = 200, pose.boots = 77, outfit_send(&pose), settle();
    CHECK(calls[FN_EQUIP] == 4 && calls[FN_OUTFIT_REMOVE] == 4);
    /* a piece that is not this adapter's own (a default head the game gave the body) is never removed, whatever is wanted */
    give_piece(eu, armour_link(7), "Armor_Adult_Default_Head", 0);
    pose.mask = COOP_MASK_NONE, outfit_send(&pose), settle();
    CHECK(calls[FN_OUTFIT_REMOVE] == 4 && !strcmp(worn_at(eu, armour_link(7)), "Armor_Adult_Default_Head") && calls[FN_EQUIP] == 4);
    /* the equipment permission: with it off what was worn goes at once, and nothing is asked again */
    pose.tunic = COOP_TUNIC_GORON, pose.boots = COOP_BOOTS_IRON, outfit_send(&pose);
    CHECK(wait_calls(FN_EQUIP, 6));
    frame(16), frame(16);
    CHECK(calls[FN_EQUIP] == 6 && !strcmp(worn_at(eu, 9), "Armor_Adult_Goron") && !strcmp(worn_at(eu, 10), "Armor_Adult_HeavyBoot"));
    presence = COOP_PRESENCE_SUPPORTED & ~COOP_PRESENCE_EQUIPMENT;
    outfit_send(&pose);
    CHECK(wait_calls(FN_OUTFIT_REMOVE, 6));
    frame(16), frame(16);
    CHECK(calls[FN_OUTFIT_REMOVE] == 6 && !*worn_at(eu, 9) && !*worn_at(eu, 10) && calls[FN_EQUIP] == 6);
    presence = COOP_PRESENCE_SUPPORTED;
    outfit_send(&pose);
    CHECK(wait_calls(FN_EQUIP, 8));
    frame(16), frame(16);
    CHECK(calls[FN_EQUIP] == 8 && !strcmp(worn_at(eu, 9), "Armor_Adult_Goron"));   /* and back with it */
    /* a request the game refused is asked again only after the backoff; a link the game recycled is not "worn" */
    st(eu + 0x30 + armour_link(9) * 0x18, 4242, 4);   /* (the boots' link: its generation no longer matches its holder) */
    CHECK(!*worn_at(eu, armour_link(9)));
    equip_refuse = 1;
    outfit_send(&pose), settle();
    CHECK(calls[FN_EQUIP] == 8);   /* the boots were asked a moment ago: the backoff holds */
    frame(AGAIN_MS), outfit_send(&pose), frame(200);
    CHECK(calls[FN_EQUIP] == 9 && equipped[8].kind == 9 && !strcmp(equipped[8].name, "Armor_Adult_HeavyBoot"));
    /* refused again and again the asking is bounded: the 4th request for the piece is the last, and that is said once; a different
       piece wanted starts afresh */
    for (int i = 0; i < 6; i++) frame(AGAIN_MS), outfit_send(&pose), frame(200);
    CHECK(calls[FN_EQUIP] == 12 && logged("was asked for 4 times and not seen"));
    equip_refuse = 0;
    /* a new body (the game removed the old one) wears nothing: its outfit is asked again at once, the bound afresh, even for the piece given up */
    st(last_actor + A_ID, 123456, 4);
    frame(16);
    CHECK(P.puppet[2].state == PP_NONE);
    frame(AGAIN_MS), outfit_send(&pose), frame(16);
    CHECK(P.puppet[2].state == PP_ASKED);
    game_makes();
    const uint64_t eu2 = give_equipment(last_actor);
    frame(16);
    CHECK(calls[FN_EQUIP] == 14 && !strcmp(worn_at(eu2, 9), "Armor_Adult_Goron") && !strcmp(worn_at(eu2, 10), "Armor_Adult_HeavyBoot"));
    /* a different piece wanted starts afresh too */
    pose.boots = COOP_BOOTS_HOVER, outfit_send(&pose);
    CHECK(wait_calls(FN_EQUIP, 15));
    frame(16), frame(16);
    CHECK(calls[FN_EQUIP] == 15 && !strcmp(worn_at(eu2, 10), "Armor_Adult_HoverBoot"));
    /* the child: masks, the Kokiri tunic and nothing of the adult's; permission is per age, as for the sword */
    CoopPos child = {.flags = COOP_POS_IN_WORLD, .area = "Forest", .pos = {7, 5, 9}, .tunic = COOP_TUNIC_GORON, .boots = COOP_BOOTS_IRON, .mask = COOP_MASK_BUNNY};
    eu = outfit_body(&child, -1, NULL);
    CHECK(calls[FN_EQUIP] == 1 && equipped[0].kind == 7 && !strcmp(equipped[0].name, "Armor_Child_Mask_Bunny") && !strcmp(worn_at(eu, armour_link(7)), "Armor_Child_Mask_Bunny"));
    child.mask = COOP_MASK_GERUDO, outfit_send(&child);
    CHECK(wait_calls(FN_EQUIP, 2));
    frame(16), frame(16);
    CHECK(calls[FN_OUTFIT_REMOVE] == 1 && removed_slot[0] == 0 && calls[FN_EQUIP] == 2 && !strcmp(equipped[1].name, "Armor_Child_Mask_Gerudo"));
    child.mask = COOP_MASK_NONE, outfit_send(&child);
    CHECK(wait_calls(FN_OUTFIT_REMOVE, 2));
    frame(16), frame(16);
    CHECK(calls[FN_OUTFIT_REMOVE] == 2 && removed_slot[1] == 0 && calls[FN_EQUIP] == 2 && !*worn_at(eu, armour_link(7)));
    /* without the routine that removes a piece nothing of the outfit is asked, and the sword and shield go on as before */
    CoopPos plain = {.flags = COOP_POS_IN_WORLD | COOP_POS_ADULT, .area = "Forest", .pos = {7, 5, 9}, .tunic = COOP_TUNIC_ZORA, .sword = COOP_SWORD_MASTER};
    eu = outfit_body(&plain, FN_OUTFIT_REMOVE, NULL);
    CHECK(!P.outfit && P.gear && calls[FN_EQUIP] == 1 && equipped[0].kind == 0 && !calls[FN_OUTFIT_REMOVE] && !*worn_at(eu, 9));
    /* the local switch: HOS_COOP_PLAYERS_OUTFIT=0 shows no outfit, and the sword and shield are as before */
    plain.tunic = COOP_TUNIC_GORON, plain.boots = COOP_BOOTS_IRON;
    eu = outfit_body(&plain, -1, "0");
    CHECK(!P.outfit && calls[FN_EQUIP] == 1 && equipped[0].kind == 0 && !calls[FN_OUTFIT_REMOVE] && !*worn_at(eu, 9) && !*worn_at(eu, 10));
    eu = outfit_body(&plain, -1, "1");
    CHECK(P.outfit && calls[FN_EQUIP] == 3);
    puts("coop players: the outfit is asked of the body's equipment user by kind, removed when it changes, fitted to the age, within the equipment permission, and nothing else is touched");
}

static void gear_codec(void) {
    CoopPos p = {.flags = COOP_POS_IN_WORLD | COOP_POS_ADULT, .sword = COOP_SWORD_BIGGORON,
                 .shield = COOP_SHIELD_MIRROR, .hands = 3, .nslots = 4};
    CoopPos got; uint8_t bytes[COOP_MAX_MESSAGE];
    size_t n = coop_pos_pack(bytes, sizeof bytes, &p);
    CHECK(n && coop_pos_parse(bytes, n, &got) && got.sword == p.sword && got.shield == p.shield && got.hands == 3 && got.nslots == 4);
    CHECK(!coop_pos_parse(bytes, n - 1, &got) && !coop_pos_parse(bytes, n + 1, &got));
    bytes[n - 8] = 4; CHECK(!coop_pos_parse(bytes, n, &got));   /* (the hands byte: ten bytes of tail, three of them the outfit) */
    p.hands = 4; CHECK(!coop_pos_pack(bytes, sizeof bytes, &p));
    p.hands = 0, p.nslots = 5; CHECK(!coop_pos_pack(bytes, sizeof bytes, &p));
    p.nslots = 4, p.sword = 255, p.shield = 255;
    n = coop_pos_pack(bytes, sizeof bytes, &p);
    CHECK(n && coop_pos_parse(bytes, n, &got) && got.sword == 255 && !gear_id(0, got.sword, 1) && !gear_id(1, got.shield, 1));
    bytes[0] = 2; CHECK(!coop_pos_parse(bytes, n, &got));
}

static void hud_privacy(void) {
    fresh(); room(1); accepted = 1u << 2;
    setenv("HOS_COOP_PLAYERS", "1", 1);
    hos_oot_coop_players_start();
    presence = COOP_PRESENCE_SUPPORTED;
    link_at("Forest", 0, 0, 0, 0);
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    frame(16); game_makes(); frame(16);
    MkwVkCoopOverlay overlay;
    CHECK(hos_coop_overlay_snapshot(&overlay, 1) && overlay.nmarks == 1 && overlay.mark[0].flags == HOS_COOP_MARK_NAME);
    CHECK(hos_coop_overlay_snapshot(&overlay, 2) && (overlay.mark[0].flags & HOS_COOP_MARK_ARROW));
    reads = 0; CHECK(!hos_coop_overlay_snapshot(&overlay, 0) && !reads);
    names_permission = 0;
    CHECK(!hos_coop_overlay_snapshot(&overlay, 1));
    CHECK(hos_coop_overlay_snapshot(&overlay, 2) && overlay.mark[0].flags == HOS_COOP_MARK_ARROW);
    presence &= ~COOP_PRESENCE_ARROWS;
    CHECK(!hos_coop_overlay_snapshot(&overlay, 2));
    names_permission = 1;
    CHECK(hos_coop_overlay_snapshot(&overlay, 2) && overlay.mark[0].flags == HOS_COOP_MARK_NAME);
    CoopPos pose; uint64_t age;
    CHECK(hos_oot_coop_players_snapshot(2, &pose, &age) && age < 3000);
    accepted = 0;
    CHECK(!hos_oot_coop_players_snapshot(2, &pose, &age) && !hos_coop_overlay_snapshot(&overlay, 2));
    const unsigned taken = P.store.taken;
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    CHECK(P.store.taken == taken);
    accepted = 1u << 2;
    CHECK(!hos_oot_coop_players_snapshot(2, &pose, &age));
    they_are_at("Elsewhere", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    CHECK(!hos_coop_overlay_snapshot(&overlay, 2));
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    now_ms += COOP_PLAYERS_FRESH_MS;
    CHECK(!hos_coop_overlay_snapshot(&overlay, 2));

    const uint64_t gd = ld(ld(GAMEDATA_HOLDER, 8), 8), cn = gd + 0xc8;
    const uint64_t entries = galloc(0x50), table = galloc(8 * 16);
    st(cn + CN_COUNT, 2, 4); st(cn + CN_CAP, 16, 4);
    st(cn + CN_ENTRIES, entries, 8); st(cn + CN_TABLE, table, 8);
    st(table + 8 * (0x31ab5580u % 16), 0x31ab5580u, 4);
    st(table + 8 * (0xfbe01da1u % 16), 0xfbe01da1u, 4);
    st(table + 8 * (0xfbe01da1u % 16) + 4, 1, 4);
    st(entries + 0x1c, 9, 4); st(entries + 0x28 + 0x1c, 12, 4);
    presence = COOP_PRESENCE_HEALTH; pose = (CoopPos){0}; health_read(&ctx, &pose);
    CHECK(pose.health_q == 9 && pose.max_health_q == 12);
    st(entries + 0x1c, 0, 4); pose = (CoopPos){0}; health_read(&ctx, &pose);
    CHECK(pose.health_q == 0 && pose.max_health_q == 12);
    st(entries + 0x28 + 0x1c, 161, 4); pose = (CoopPos){0}; health_read(&ctx, &pose);
    CHECK(!pose.max_health_q);
    st(cn + CN_TABLE, 0, 8); pose = (CoopPos){0}; health_read(&ctx, &pose);
    CHECK(!pose.max_health_q);
    presence = 0; reads = 0; health_read(&ctx, &pose); CHECK(!reads);
    for (int mask = 0; mask <= COOP_PRESENCE_SUPPORTED; mask++) {
        if (mask & ~COOP_PRESENCE_SUPPORTED) continue;
        presence = mask; P.show = 0;
        pose = (CoopPos){.flags=COOP_POS_IN_WORLD,.pos={1,2,3},.health_q=9,.max_health_q=12,.nslots=1,.area="Forest"};
        place_hidden(&pose);
        CHECK((pose.max_health_q != 0) == !!(mask & COOP_PRESENCE_HEALTH));
        CHECK((pose.pos[0] != 0) == !!(mask & COOP_PRESENCE_ARROWS));
        CHECK(!pose.nslots);
        CHECK((pose.area[0] != 0) == !!(mask & (COOP_PRESENCE_PLACE | COOP_PRESENCE_ARROWS | COOP_PRESENCE_BODIES)));
    }
    presence = 0; playing = 0; P.was_playing = 0;
    reads = locks_taken = 0; frame(16);
    CHECK(!reads && !locks_taken && !hos_coop_overlay_snapshot(&overlay, 2));
    puts("PASS HUD: native health unknown/zero/bounds, each privacy bit, names/off/arrows, stale/map/acceptance/ticket/off paths");
}

static void version_notice(void) {
    fresh(); room(1); ini_players=1; hos_oot_coop_players_start(); log_clear();
    CoopPos pose={.pseq=1,.flags=COOP_POS_IN_WORLD,.area="Forest"};
    uint8_t bytes[COOP_MAX_MESSAGE]; const size_t n=coop_pos_pack(bytes,sizeof bytes,&pose);
    bytes[0]=2;
    pos_fn(2,bytes,n-7,NULL);
    CHECK(!hos_oot_coop_players_mismatch(2,22) && !logat); /* unaccepted sender cannot create a notice */
    accepted=1u<<2; pos_fn(2,bytes,n-7,NULL);
    CHECK(hos_oot_coop_players_mismatch(2,22) && !hos_oot_coop_players_mismatch(2,23) && !P.store.r[2].n);
    CHECK(logged("uses a different build; their body is not shown"));
    const size_t once=logat; pos_fn(2,bytes,n-7,NULL); CHECK(logat==once);
    bytes[0]=COOP_POS_VERSION; pos_fn(2,bytes,n,NULL);
    CHECK(!hos_oot_coop_players_mismatch(2,22));
    bytes[0]=2; pos_fn(2,bytes,n-7,NULL); CHECK(logat==once && !P.store.r[2].n);
    puts("PASS: incompatible POS refuses, retires old poses and explains the member once per accepted session");
}

/* Why the bodies are hidden: the log names the real cause. A withdrawn permission (the room is no longer accepted: changed rules, another
   save) is not "a map change or a load", which a soak found printed for it while Link stood still in one map; and
   neither is the player's own Leave: the join/leave soak's game that left the room said "a map change or a load" for the other's body.
   And neither is a lost relay (cause 4: the session is asking for its room again, the permission goes with it): the two-game relay-restart
   run found both games blaming "changed rules or permissions, another save, or a withdrawn acceptance" for bodies they hid when
   nothing of the kind had happened. */
static void hide_cause(void) {
    static int expired;
    for (int cause = 0; cause < 5; cause++) {   /* 0: permission withdrawn, 1: the game stopped being played, 2: the liveness grace ran out, 3: this player left the room, 4: the relay was lost */
        fresh();
        ini_players = 1;
        room(3);
        hos_oot_coop_players_start();
        their_pseq = 0;
        link_at("Forest", 10, 5, 20, 0.5f);
        frame(16);
        accepted = 1u << 2;
        they_are_at("Forest", 12, 5, 24, 1.0f, COOP_POS_IN_WORLD);
        frame(16);
        CHECK(P.puppet[2].state != PP_NONE);
        log_clear();
        expired = COOP_PRESENCE_EXPIRED;
        if (cause == 0) presence = 0;
        else if (cause == 1) playing = 0;
        else if (cause == 2) native_presence_play = &expired;
        else if (cause == 3) {   /* the Co-op tab's Leave: the session is in no room, the game's presence is closed with it (the worst case: no permission either) */
            view.state = COOP_LEFT, view.self = 0, view.n = 0, view.version = 4;
            view_fn(&view, NULL);
            playing = 0, presence = 0;
        } else {   /* the relay went silent for 8 s: the session is still in its room, asking for it again, and the room's permission is not in force while it does */
            view.state = COOP_RECONNECTING, view.version = 5;
            view_fn(&view, NULL);
            presence = 0;
        }
        frame(16);
        CHECK(logged("coop: puppet: member 2 is hidden ("));
        CHECK(logged("a map change or a load") == (cause == 1));
        CHECK(logged("the room is not accepted now") == (cause == 0));
        CHECK(logged("liveness grace expired") == (cause == 2));
        CHECK(logged("this game is not in a room (it left the room, or co-op is off)") == (cause == 3));
        CHECK(logged("the relay was lost") == (cause == 4));
    }
    if (!failures) puts("PASS hide cause: withdrawn permission, game stopped, grace expired, room left, relay lost each say their own reason");
}

/* A friend's body is not taken away by the room's other members: a newcomer (the engine's offer number covers the member list), its
   identity, the maker admitting it to the pools (the charter's epoch), its acceptance and its leave leave member 2's body as it is, with
   no new actor made and nothing logged as hidden; the room's terms changing still takes it (the rules are what the permission is for),
   and so does the member's own binding. Member 3's pose is taken only while it is accepted. */
static void consent_keep(void) {
    const int failed_before = failures;
    fresh();
    ini_players = 1;
    room(3);
    hos_oot_coop_players_start();
    their_pseq = 0;
    link_at("Forest", 10, 5, 20, 0.5f);
    frame(16);
    accepted = 1u << 2;
    they_are_at("Forest", 12, 5, 24, 1.0f, COOP_POS_IN_WORLD);
    frame(16), game_makes(), frame(16), frame(16);
    CHECK(P.puppet[2].state == PP_SHOWN);
    const unsigned made = P.made;
    log_clear();
    for (int step = 0; step < 7; step++) {
        if (step == 0) view.n = 3, view.member[2].id = 3, view.member[2].session = 33, view.version++, owner_offer++, view_fn(&view, NULL);   /* C joins */
        if (step == 1) {                                                               /* C says who it is, and speaks: nobody accepted it */
            uint8_t b[COOP_MAX_MESSAGE];
            owner_offer++;
            pos_fn(3, b, pos_bytes(b, 1, (uint32_t)now_ms, "Forest", 14, 5, 22, 0.5f, COOP_POS_IN_WORLD), NULL);
            CHECK(P.store.r[3].n == 0);
        }
        if (step == 2) owner_rules++, owner_offer++;                                   /* the maker admits it: the charter's epoch */
        if (step == 3) accepted |= 1u << 3, owner_offer++;                             /* this player accepts it */
        if (step == 4) {                                                               /* its pose is taken now, and not before */
            uint8_t b[COOP_MAX_MESSAGE];
            pos_fn(3, b, pos_bytes(b, 2, (uint32_t)now_ms, "Forest", 14, 5, 22, 0.5f, COOP_POS_IN_WORLD), NULL);
            CHECK(P.store.r[3].n == 1);
        }
        if (step == 5) accepted &= ~(1u << 3), view.n = 2, view.version++, owner_offer++, view_fn(&view, NULL);   /* C leaves */
        if (step == 6) owner_offer++, owner_rules++;                                   /* the room's charter moves for another reason */
        they_are_at("Forest", 12.0f + (float)step, 5, 24, 1.0f, COOP_POS_IN_WORLD);
        frame(16), frame(16);
        const int before = failures;
        CHECK(P.puppet[2].state == PP_SHOWN);
        CHECK(P.made == made);
        CHECK(!logged("member 2 is hidden"));
        if (failures != before) fprintf(stderr, "(consent keep: at step %d; log: %s)\n", step, logbuf);
    }
    /* what the permission is for still takes everything: the terms (the rules, the key, the save) */
    owner_terms++;
    frame(16);
    CHECK(P.puppet[2].state == PP_NONE && logged("member 2 is hidden"));
    if (failures == failed_before) puts("PASS consent keep: a friend's body stays over a newcomer, its identity, the admission, its acceptance and its leave; the terms take it");
}

/* ---- the dense pose trace (HOS_COOP_POSE_TRACE): unset it costs nothing, set it follows every update of Link and of a shown body */

static unsigned char *trace_bytes;
static size_t trace_len;
static int trace_load(const char *path) {
    free(trace_bytes), trace_bytes = NULL, trace_len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    trace_len = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    trace_bytes = malloc(trace_len ? trace_len : 1);
    if (fread(trace_bytes, 1, trace_len, f) != trace_len) trace_len = 0;
    fclose(f);
    return trace_len >= 32;
}
static const int trace_sizes[9] = {0, -1, 10, 37, 41, 61, 100, 32, 8};   /* a record's body by type (STR: 4 + its text) */
/* The k-th record of a type: its body, NULL when there is no such. */
static const unsigned char *trace_record(unsigned type, unsigned k) {
    size_t at = 32;
    while (at < trace_len) {
        const unsigned t = trace_bytes[at];
        const int size = t == 1 && at + 5 <= trace_len ? 4 + trace_bytes[at + 4] : t < 9 ? trace_sizes[t] : 0;
        if (size <= 0 || at + 1 + (size_t)size > trace_len) return NULL;
        if (t == type && !k--) return trace_bytes + at + 1;
        at += 1 + (size_t)size;
    }
    return NULL;
}
static unsigned trace_count(unsigned type) {
    unsigned n = 0;
    while (trace_record(type, n)) n++;
    return n;
}
static uint32_t r32(const unsigned char *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t r64(const unsigned char *p) { return (uint64_t)r32(p) | (uint64_t)r32(p + 4) << 32; }
static float rf(const unsigned char *p) { const uint32_t v = r32(p); float f; memcpy(&f, &v, 4); return f; }

static void they_move(float x, float z, float frame_no, uint8_t flags) {   /* a POS of member 2 with one animation slot */
    CoopPos p = {.pseq = ++their_pseq, .t_ms = (uint32_t)now_ms, .flags = flags, .pos = {x, 5, z}, .yaw = 1.0f, .nslots = 1};
    snprintf(p.area, sizeof p.area, "Forest"), snprintf(p.slot[0].node, sizeof p.slot[0].node, "Move"), p.slot[0].frame = frame_no;
    uint8_t b[COOP_MAX_MESSAGE];
    pos_fn(2, b, coop_pos_pack(b, sizeof b, &p), NULL);
}

/* The same play with the trace unset and with it set: everything the game sees is the same, to the bit (the trace changes no decision).
   The hash covers the game's calls, the matrices placed each update, what was sent (counts and Link's place in it) and the actor requests. */
static uint64_t scenario_hash(const char *trace_path, unsigned *placed_out) {
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    if (trace_path) setenv("HOS_COOP_POSE_TRACE", trace_path, 1);
    room(1), accepted = 1u << 2;
    hos_oot_coop_players_start();
    link_at("Forest", 10, 5, 20, 0.5f);
    uint64_t h = 1469598103934665603ull;
#define MIX(v) do { uint64_t x_ = (uint64_t)(v); h = (h ^ x_) * 1099511628211ull; } while (0)
    they_move(12, 24, 1, COOP_POS_IN_WORLD), frame(16), game_makes();
    for (int i = 0; i < 90; i++) {
        link_at("Forest", 10 + 0.1f * (float)i, 5, 20 + 0.05f * (float)i, 0.5f + 0.01f * (float)i);
        if (i % 4 == 0) they_move(13 + 0.5f * (float)(i / 4), 25, (float)i, COOP_POS_IN_WORLD);
        if (i == 40) they_move(1, 1, 0, COOP_POS_IN_WORLD), their_pseq -= 1;   /* (a refused one) */
        store_busy = i == 60;
        frame(16);
        store_busy = 0;
        for (int k = 0; k < 12; k++) {
            uint32_t bits;
            memcpy(&bits, &mtx[k], 4);
            MIX(bits);
        }
        for (int k = 0; k < FNS; k++) MIX(calls[k]);
        MIX(sends);
        MIX(sent_n);
        MIX(P.puppet[2].state);
        CoopPos mine;
        if (sent_n && coop_pos_parse(sent, sent_n, &mine)) {
            MIX(mine.pseq);
            MIX((uint64_t)(mine.pos[0] * 1000));
            MIX((uint64_t)(mine.pos[2] * 1000));
        }
    }
#undef MIX
    if (placed_out) *placed_out = (unsigned)calls[FN_MTX];
    coop_pose_trace_close(&P.pose);
    return h;
}

static void pose_trace(const char *dir) {
    char path[600], bad[700];
    snprintf(path, sizeof path, "%s/pose-trace.bin", dir), snprintf(bad, sizeof bad, "%s/no-such-folder/x.bin", dir);
    remove(path);
    st(link_actor + A_FILE, gtext("Player_Child"), 8);
    /* switch unset: nothing is armed however much play there is, a body shown and moved included */
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    room(1), accepted = 1u << 2;
    hos_oot_coop_players_start();
    CHECK(P.on && !P.pose.armed && !logged("pose trace"));
    link_at("Forest", 10, 5, 20, 0.5f);
    they_move(12, 24, 1, COOP_POS_IN_WORLD), frame(16), game_makes(), they_move(13, 25, 2, COOP_POS_IN_WORLD), frame(16);
    for (int i = 0; i < 20; i++) they_move(13 + 0.1f * (float)i, 25, 3, COOP_POS_IN_WORLD), frame(33);
    CHECK(P.puppet[2].state == PP_SHOWN && calls[FN_MTX] > 5);
    CHECK(!P.pose.armed && !P.pose.state && !P.pose.f && !P.pose.records && !P.pose.used && !P.pose.nnames && !P.rx_n && !P.rx_lost);
    CHECK(!trace_load(path));

    /* switch set, co-op off: armed, and no file, no guest read, nothing queued */
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1), setenv("HOS_COOP_POSE_TRACE", path, 1);
    room(1), accepted = 1u << 2;
    hos_oot_coop_players_start();
    CHECK(P.on && P.pose.armed && logged("pose trace is on"));
    presence = 0, reads = 0;
    for (int i = 0; i < 5; i++) frame(16);
    CHECK(!reads && !total_calls() && !P.pose.state && !trace_load(path));
    /* co-op on, but no save is played (the title screen): the same */
    presence = 1, playing = 0;
    for (int i = 0; i < 5; i++) frame(16);
    CHECK(!reads && !P.pose.state && !trace_load(path));

    /* a path the game cannot write: said once, the bodies go on, nothing is retried */
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1), setenv("HOS_COOP_POSE_TRACE", bad, 1);
    room(1), accepted = 1u << 2;
    hos_oot_coop_players_start();
    link_at("Forest", 10, 5, 20, 0.5f);
    they_move(12, 24, 1, COOP_POS_IN_WORLD), frame(16), game_makes(), they_move(13, 25, 2, COOP_POS_IN_WORLD), frame(16), frame(16);
    CHECK(!P.pose.armed && P.pose.stop == COOP_POSE_TRACE_OPEN_FAILED && logged("pose trace could not be made"));
    CHECK(P.puppet[2].state == PP_SHOWN && calls[FN_MTX] >= 2 && !P.rx_n);

    /* in play: the file is made at the first active update, and each update is in it as the game saw it */
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1), setenv("HOS_COOP_POSE_TRACE", path, 1);
    room(1), accepted = 1u << 2;
    hos_oot_coop_players_start();
    CHECK(P.pose.armed && !P.pose.state && !trace_load(path));
    link_at("Forest", 10, 5, 20, 0.5f);
    float placed[200][3];
    unsigned frames = 0, placements = 0, taken = 0, refused = 0;
    const uint64_t first_ms = now_ms + 16;
    they_move(12, 24, 1, COOP_POS_IN_WORLD), taken++;
    frame(16), frames++;
    CHECK(P.pose.state == 1 && logged("pose trace is writing") && P.pose.records == 4);   /* self, the message, Link, what was sent */
    game_makes();
    for (int i = 0; i < 40; i++) {
        link_at("Forest", 10 + 0.1f * (float)i, 5, 20 + 0.05f * (float)i, 0.5f + 0.01f * (float)i);
        if (i % 4 == 0) they_move(13 + 0.5f * (float)(i / 4), 25, (float)i, COOP_POS_IN_WORLD), taken++;
        if (i == 13) {   /* an old message: refused, and traced as refused */
            const uint32_t newest = their_pseq;
            their_pseq -= 3;
            they_move(1, 1, 0, COOP_POS_IN_WORLD), refused++;
            their_pseq = newest;
        }
        store_busy = i == 20;   /* the co-op thread holds the positions: this update does nothing, the next catches up */
        const int before = calls[FN_MTX];
        frame(16), frames++;
        store_busy = 0;
        if (calls[FN_MTX] > before) placed[placements][0] = mtx[3], placed[placements][1] = mtx[7], placed[placements][2] = mtx[11], placements++;
    }
    CHECK(placements == 39 && P.puppet[2].state == PP_SHOWN);
    coop_pose_trace_flush(&P.pose, now_ms);
    CHECK(trace_load(path) && !memcmp(trace_bytes, "CPTR", 4));
    CHECK(trace_count(2) == 1 && trace_record(2, 0)[8] == 1 && trace_record(2, 0)[9] == 2);   /* SELF: member 1 of 2, once */
    CHECK(trace_count(3) == frames);                                                          /* LOCAL: every update, the one that did nothing else too */
    CHECK(trace_count(5) == taken + refused);                                                 /* RX: every message, the refused one too */
    unsigned took = 0, old = 0;
    for (unsigned k = 0; k < trace_count(5); k++) (trace_record(5, k)[9] ? took++ : old++);
    CHECK(took == taken && old == refused);
    CHECK(trace_count(4) == (unsigned)sends && sends >= 8);                                  /* SENT: each POS this game sent */
    CHECK(trace_count(6) == placements);                                                      /* DRAWN: each placement (none for the busy update) */
    const unsigned char *first = trace_record(3, 0);
    CHECK(first && r64(first) == first_ms && rf(first + 15) == 10 && rf(first + 19) == 5 && rf(first + 23) == 20 && fabsf(rf(first + 27) - 0.5f) < 1e-6f);
    /* each DRAWN is the place the game was given for the body, and its 'was' where the actor stood before: the place before it */
    for (unsigned k = 0; k < placements; k++) {
        const unsigned char *d = trace_record(6, k);
        CHECK(d[12] == 2 && !d[13] && (d[14] & COOP_POS_IN_WORLD) && (d[14] & COOP_POSE_TRACE_WAS_VALID));
        CHECK(rf(d + 18) == placed[k][0] && rf(d + 22) == placed[k][1] && rf(d + 26) == placed[k][2]);
        if (k) CHECK(rf(d + 34) == placed[k - 1][0] && rf(d + 38) == placed[k - 1][1] && rf(d + 42) == placed[k - 1][2]);
    }
    /* the poses it was worked out from: between two messages, at a weight, with the offset this game tracked */
    const unsigned char *last = trace_record(6, placements - 1);
    CHECK(last[99] == COOP_PLACE_BETWEEN && r32(last + 78) != r32(last + 82) && rf(last + 94) >= 0 && rf(last + 94) <= 1 && last[98] >= 2);
    CHECK((int32_t)(r32(last + 86) - r32(last + 74)) < 0);   /* the time shown is before the newest message's */
    /* silence past the fresh time: the body stays, and each held update is written as held, at the place the actor still is */
    frame(COOP_PLAYERS_FRESH_MS + 100);
    for (int i = 0; i < 5; i++) frame(16);
    coop_pose_trace_flush(&P.pose, now_ms);
    CHECK(trace_load(path) && trace_count(6) == placements + 6);
    for (unsigned k = placements; k < placements + 6; k++) {
        const unsigned char *h = trace_record(6, k);
        CHECK(h[13] == 1 && (h[14] & COOP_POSE_TRACE_WAS_VALID) && rf(h + 34) == placed[placements - 1][0] && rf(h + 42) == placed[placements - 1][2]);
    }
    /* a member in another map is not drawn: nothing more is written for it */
    they_are_at("Field", 0, 0, 0, 0, COOP_POS_IN_WORLD);
    frame(16), frame(16);
    coop_pose_trace_flush(&P.pose, now_ms);
    CHECK(trace_load(path) && trace_count(6) == placements + 6 && trace_count(5) == taken + refused + 1);
    free(trace_bytes), trace_bytes = NULL;
    coop_pose_trace_close(&P.pose);
    /* the trace changes no decision of the game: the same play with it unset and with it set is the same to the bit */
    char other[620];
    snprintf(other, sizeof other, "%s/same.bin", dir);
    unsigned placed_off = 0, placed_on = 0;
    const uint64_t off = scenario_hash(NULL, &placed_off), on = scenario_hash(other, &placed_on);
    CHECK(off == on && placed_off == placed_on && placed_off > 60);
    CHECK(trace_load(other) && trace_count(6) == placed_on && trace_count(3) == 91);
    puts("coop players: the pose trace: nothing unset, nothing with co-op off, a record per update, refused and held updates traced");
}

/* ---- an event of this game (a cutscene, a conversation) and of a member's: COOP_POS_EVENT. The event manager's playing-event word is events + 104. */
static void child_link(void) {   /* (the cases before leave Link an adult) */
    static uint64_t name;
    if (!name) name = gtext("Player_Child");
    st(link_actor + 0x260, name, 8);
}

static void theirs_send(CoopPos *p) {   /* member 2's pose, now */
    uint8_t b[COOP_MAX_MESSAGE];
    p->pseq = ++their_pseq, p->t_ms = (uint32_t)now_ms;
    pos_fn(2, b, coop_pos_pack(b, sizeof b, p), NULL);
}

static void play_for(uint64_t ms) {   /* this game's Link updates at least every 50 ms, as in play */
    while (ms) {
        const uint64_t step = ms < 50 ? ms : 50;
        frame(step), ms -= step;
    }
}

/* This game's event: the scene moves Link and plays other animations; none of that goes out. The place and the animation of the last sample before the
   event do, held, with EVENT: at once when it begins, then one in COOP_PLAYERS_EVENT_MS, and at its end the ordinary message goes at once with EVENT clear. */
static void event_sender(void) {
    static const char *const link_plays[2] = {"Wait", ""};
    CoopPos mine, first;
    const uint8_t walking = COOP_POS_IN_WORLD | COOP_POS_LOADED, held = walking | COOP_POS_EVENT;
    child_link();
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1), setenv("HOS_COOP_PLAYERS_ANIM", "1", 1);
    assets_ready = 1;
    room(1);
    hos_oot_coop_players_start();
    link_control = give_anim(link_actor, 2, link_plays);
    const uint64_t slot = ld(ld(link_control + 0x20, 8), 8);
    for (int i = 0; i < 6; i++) {   /* walking: a place and an animation frame at each update */
        link_at("Forest", 10 + 0.5f * (float)i, 5, 20, 0.5f), stf(slot + 0x10c, 12.5f + (float)i);
        frame(COOP_PLAYERS_SEND_MS);
    }
    CHECK(sends == 6 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == walking && mine.pos[0] == 12.5f && mine.slot[0].frame == 17.5f);
    st(events + 104, 0x1234, 8);
    link_at("Forest", 90, 9, 90, 2.0f), stf(slot + 0x10c, 40.0f);
    frame(COOP_PLAYERS_SEND_MS);
    CHECK(sends == 7 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == held && mine.pos[0] == 12.5f && mine.pos[1] == 5 && mine.pos[2] == 20 &&
          fabsf(mine.yaw - 0.5f) < 1e-5f && mine.nslots == 1 && !strcmp(mine.slot[0].node, "Wait") && mine.slot[0].frame == 17.5f && mine.pseq == 7 &&
          mine.t_ms == (uint32_t)now_ms);
    first = mine;
    uint64_t last_event = now_ms;
    int event_sends = 1;
    for (int i = 0; i < 300; i++) {   /* five seconds in frames of 16 ms: Link goes on in the scene, the message does not */
        link_at("Forest", 90 + 0.1f * (float)i, 9, 90, 2.0f), stf(slot + 0x10c, 40.0f + (float)i);
        const int before = sends;
        frame(16);
        if (sends == before) continue;
        CHECK(sends == before + 1 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == held && !memcmp(mine.pos, first.pos, sizeof first.pos) && mine.yaw == first.yaw &&
              mine.nslots == 1 && !strcmp(mine.slot[0].node, "Wait") && mine.slot[0].frame == 17.5f && mine.pseq == first.pseq + (uint32_t)event_sends &&
              mine.t_ms == (uint32_t)now_ms);
        CHECK(now_ms - last_event >= COOP_PLAYERS_EVENT_MS && now_ms - last_event < COOP_PLAYERS_EVENT_MS + 16);
        last_event = now_ms, event_sends++;
    }
    CHECK(event_sends >= 9 && event_sends <= 11);
    while (now_ms - last_event < 100) frame(16);   /* (the last message went 100 to 400 ms ago, not 500: the end must not wait for the event rate) */
    CHECK(now_ms - last_event < COOP_PLAYERS_EVENT_MS - 50);
    st(events + 104, 0, 8);
    link_at("Forest", 99, 9, 99, 2.0f), stf(slot + 0x10c, 41.0f);
    const int ended = sends;
    frame(16);
    CHECK(sends == ended + 1 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == walking && mine.pos[0] == 99 && mine.pos[2] == 99 && mine.slot[0].frame == 41.0f &&
          mine.pseq == first.pseq + (uint32_t)event_sends);
    frame(COOP_PLAYERS_SEND_MS);
    CHECK(sends == ended + 2 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == walking);   /* the usual rate again */
    st(link_actor + 0x270, 0, 8);

    /* the bound: the place held is the one sampled in the update before the event began, at most COOP_PLAYERS_EVENT_START_MS before its first update:
       a stall longer than that leaves no place to hold, and nothing is sent for the whole event, as before */
    for (int late = 0; late < 3; late++) {
        const uint64_t wait = late == 0 ? COOP_PLAYERS_EVENT_START_MS : late == 1 ? COOP_PLAYERS_EVENT_START_MS + 1 : 3000;
        fresh();
        setenv("HOS_COOP_PLAYERS", "1", 1);
        room(1);
        hos_oot_coop_players_start();
        link_at("Forest", 10, 5, 20, 0.5f);
        frame(16);
        const int before = sends;
        st(events + 104, 0x1234, 8);
        frame(wait);
        CHECK(sends == before + (late == 0));
        if (late == 0) CHECK(coop_pos_parse(sent, sent_n, &mine) && mine.flags == held && mine.pos[0] == 10 && mine.pos[2] == 20);
        play_for(2000);
        CHECK(late == 0 ? sends >= before + 4 : sends == before);
        st(events + 104, 0, 8);
        const int in_event = sends;
        frame(COOP_PLAYERS_SEND_MS);
        CHECK(sends == in_event + 1 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == walking && mine.pos[0] == 10);
    }

    /* nothing is held when the scene's map is not the one sampled (a load), when the update before it sampled nothing (the game was not played), or
       when there is no event manager to ask (that is not a cutscene: nothing is known, nothing is said) */
    for (int why = 0; why < 3; why++) {
        fresh();
        setenv("HOS_COOP_PLAYERS", "1", 1);
        room(1);
        hos_oot_coop_players_start();
        link_at("Forest", 10, 5, 20, 0.5f);
        frame(16);
        const int before = sends;
        const uint64_t holder = ld(0x84c9e090ull, 8), manager = ld(holder, 8);
        if (why == 0) link_at("Field", 1, 2, 3, 0);
        if (why == 1) playing = 0, frame(16), playing = 1;
        if (why == 2) st(holder, 0, 8);
        else st(events + 104, 0x1234, 8);
        play_for(3000);
        CHECK(sends == before);
        st(holder, manager, 8), st(events + 104, 0, 8);
        frame(COOP_PLAYERS_SEND_MS);
        CHECK(sends == before + 1 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == walking && !strcmp(mine.area, why == 0 ? "Field" : "Forest"));
    }

    /* the scene leaves the map after it began: the held place is no longer this game's, nothing more is sent for the rest of the event */
    fresh();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    room(1);
    hos_oot_coop_players_start();
    link_at("Forest", 10, 5, 20, 0.5f);
    frame(16);
    const int begun = sends;
    st(events + 104, 0x1234, 8);
    frame(COOP_PLAYERS_SEND_MS);
    CHECK(sends == begun + 1 && coop_pos_parse(sent, sent_n, &mine) && mine.flags == held);
    link_at("Field", 1, 2, 3, 0);
    play_for(3000);
    CHECK(sends == begun + 1);

    /* consent: EVENT goes out only where the place does. A game that shows nobody and has no arrow permission says no place, so it carries no EVENT:
       its message is the slow one it sends at any time; with the arrow permission the place is disclosed, and so is the flag */
    for (int arrows = 0; arrows < 2; arrows++) {
        fresh();
        ini_players = 0;
        room(1);
        presence = COOP_PRESENCE_CHILD_BODY | (arrows ? COOP_PRESENCE_ARROWS : 0);
        hos_oot_coop_players_start();
        link_at("Forest", 10, 5, 20, 0.5f);
        frame(16);
        CHECK(sends == 1 && coop_pos_parse(sent, sent_n, &mine) && !!(mine.flags & COOP_POS_SLOW) == !arrows && (mine.pos[0] == 10) == (arrows != 0));
        st(events + 104, 0x1234, 8);
        const int before = sends;
        int flagged = 0, slow = 0;
        for (int i = 0; i < 300; i++) {
            const int s0 = sends;
            link_at("Forest", 50 + 0.1f * (float)i, 5, 20, 0.5f);
            frame(16);
            if (sends == s0) continue;
            CHECK(coop_pos_parse(sent, sent_n, &mine) && mine.pos[0] == (arrows ? 10.0f : 0.0f));
            flagged += (mine.flags & COOP_POS_EVENT) != 0, slow += (mine.flags & COOP_POS_SLOW) != 0;
        }
        if (arrows) CHECK(sends - before >= 9 && flagged == sends - before && !slow);
        else CHECK(sends - before >= 1 && sends - before <= 3 && !flagged && slow == sends - before);
    }
    for (int show = 0; show < 2; show++) {   /* place_hidden alone: EVENT stays exactly where a place is disclosed, in every permission */
        for (int mask = 0; mask <= COOP_PRESENCE_SUPPORTED; mask++) {
            if (mask & ~COOP_PRESENCE_SUPPORTED) continue;
            presence = mask, P.show = show;
            CoopPos pose = {.flags = walking | COOP_POS_EVENT, .pos = {1, 2, 3}, .area = "Forest", .nslots = 1};
            place_hidden(&pose);
            const int place = (show && (mask & COOP_PRESENCE_CHILD_BODY)) || (mask & COOP_PRESENCE_ARROWS);
            CHECK(((pose.flags & COOP_POS_EVENT) != 0) == (place != 0) && ((pose.flags & COOP_POS_SLOW) != 0) == !place && (pose.pos[0] == 1) == (place != 0));
        }
    }
    printf("coop players: this game's event: the last place and animation held with EVENT, every %d ms; the bound, the map, the event manager, the consent\n", COOP_PLAYERS_EVENT_MS);
}

/* A friend's held poses while its event plays: one every half second (COOP_PLAYERS_EVENT_MS), the first of the run already delivered; plays ms of it. */
static void held_for(const char *map, uint64_t ms) {
    for (uint64_t gap = 0; ms; ms -= gap) {
        gap = ms < 499 ? ms : 499;
        play_for(gap);
        if (gap == 499) they_are_at(map, 1, 2, 3, 0, COOP_POS_IN_WORLD | COOP_POS_EVENT);
    }
}

/* A friend's game plays an event: after COOP_PLAYERS_EVENT_LABEL_MS on this clock its body wears the label; a pose that is not held takes it off at once; the label is over
   a body shown in this map, with the names rule on or off (then it is alone), and nothing at all with Friend labels Off */
static void label_setup(void) {
    fresh();
    child_link();
    setenv("HOS_COOP_PLAYERS", "1", 1);
    room(1), accepted = 1u << 2;
    hos_oot_coop_players_start();
    presence = COOP_PRESENCE_SUPPORTED;
    names_permission = 1;
    link_at("Forest", 0, 0, 0, 0);
}

static void event_label(void) {
    MkwVkCoopOverlay overlay;
    const uint8_t held = COOP_POS_IN_WORLD | COOP_POS_EVENT;
    label_setup();
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    frame(16), game_makes(), frame(16);
    CHECK(P.puppet[2].state == PP_SHOWN && hos_coop_overlay_snapshot(&overlay, 1) && overlay.nmarks == 1 && overlay.mark[0].flags == HOS_COOP_MARK_NAME);
    /* its event begins: no label for the first COOP_PLAYERS_EVENT_LABEL_MS on this clock (a door's event plays for over a second before the game leaves the world:
       event_door), then the label */
    they_are_at("Forest", 1, 2, 3, 0, held);
    const uint64_t began = now_ms;
    held_for("Forest", COOP_PLAYERS_EVENT_LABEL_MS - 2);   /* (a held pose every half second) */
    CHECK(now_ms == began + COOP_PLAYERS_EVENT_LABEL_MS - 2 && hos_coop_overlay_snapshot(&overlay, 1) && overlay.nmarks == 1 && overlay.mark[0].flags == HOS_COOP_MARK_NAME);
    play_for(1);
    CHECK(now_ms == began + COOP_PLAYERS_EVENT_LABEL_MS - 1 && hos_coop_overlay_snapshot(&overlay, 1) && overlay.mark[0].flags == HOS_COOP_MARK_NAME);
    play_for(1);
    CHECK(now_ms == began + COOP_PLAYERS_EVENT_LABEL_MS && hos_coop_overlay_snapshot(&overlay, 1) && overlay.nmarks == 1 &&
          overlay.mark[0].flags == (HOS_COOP_MARK_NAME | MARK_EVENT) && !strcmp(overlay.mark[0].name, "Friend"));
    CHECK(fabsf(overlay.mark[0].position[0] - 1) < 1e-4f && fabsf(overlay.mark[0].position[1] - (2 + 1.3f)) < 1e-4f && fabsf(overlay.mark[0].position[2] - 3) < 1e-4f);
    CHECK(hos_coop_overlay_snapshot(&overlay, 2) && overlay.mark[0].flags == (HOS_COOP_MARK_NAME | HOS_COOP_MARK_ARROW | MARK_EVENT));
    reads = 0;
    CHECK(!hos_coop_overlay_snapshot(&overlay, 0) && !reads);   /* Friend labels Off: nothing, the label included */
    /* names off (the maker's rule), no arrows: the label is the whole mark; with arrows, the arrow and the label */
    names_permission = 0, presence &= ~COOP_PRESENCE_ARROWS;
    CHECK(hos_coop_overlay_snapshot(&overlay, 1) && overlay.nmarks == 1 && overlay.mark[0].flags == MARK_EVENT && !overlay.mark[0].name[0]);
    CHECK(hos_coop_overlay_snapshot(&overlay, 2) && overlay.mark[0].flags == MARK_EVENT);
    presence |= COOP_PRESENCE_ARROWS;
    CHECK(hos_coop_overlay_snapshot(&overlay, 2) && overlay.mark[0].flags == (HOS_COOP_MARK_ARROW | MARK_EVENT) && !overlay.mark[0].name[0]);
    CHECK(hos_coop_overlay_snapshot(&overlay, 1) && overlay.mark[0].flags == MARK_EVENT);
    names_permission = 1;
    /* a pose that is not held takes it off at once; its next event starts the wait afresh */
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    CHECK(hos_coop_overlay_snapshot(&overlay, 1) && overlay.mark[0].flags == HOS_COOP_MARK_NAME);
    play_for(100);
    they_are_at("Forest", 1, 2, 3, 0, held);
    const uint64_t again = now_ms;
    CHECK(hos_coop_overlay_snapshot(&overlay, 1) && overlay.mark[0].flags == HOS_COOP_MARK_NAME);
    held_for("Forest", COOP_PLAYERS_EVENT_LABEL_MS - 2);
    CHECK(now_ms == again + COOP_PLAYERS_EVENT_LABEL_MS - 2 && hos_coop_overlay_snapshot(&overlay, 1) && overlay.mark[0].flags == HOS_COOP_MARK_NAME);
    play_for(2);
    CHECK(hos_coop_overlay_snapshot(&overlay, 1) && overlay.mark[0].flags == (HOS_COOP_MARK_NAME | MARK_EVENT));
    /* a pose that is old (the member fell silent) shows no label; nor does this game's own event, when its own place is not current */
    now_ms += COOP_PLAYERS_FRESH_MS;
    CHECK(!hos_coop_overlay_snapshot(&overlay, 1));

    label_setup();   /* another map: no body here, no label */
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    frame(16), game_makes(), frame(16);
    they_are_at("Elsewhere", 1, 2, 3, 0, held);
    held_for("Elsewhere", COOP_PLAYERS_EVENT_LABEL_MS + 600);
    CHECK(!hos_coop_overlay_snapshot(&overlay, 2));

    label_setup();   /* no body yet (the game has not made the actor): no label, only what an arrow says */
    they_are_at("Forest", 1, 2, 3, 0, held);
    frame(16);
    CHECK(P.puppet[2].state == PP_ASKED);
    held_for("Forest", COOP_PLAYERS_EVENT_LABEL_MS + 600);
    CHECK(P.puppet[2].state == PP_ASKED && !hos_coop_overlay_snapshot(&overlay, 1));
    CHECK(hos_coop_overlay_snapshot(&overlay, 2) && overlay.mark[0].flags == HOS_COOP_MARK_ARROW);

    label_setup();   /* not accepted: nothing of the member */
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    frame(16), game_makes(), frame(16);
    they_are_at("Forest", 1, 2, 3, 0, held);
    held_for("Forest", COOP_PLAYERS_EVENT_LABEL_MS + 600);
    CHECK(hos_coop_overlay_snapshot(&overlay, 1) && (overlay.mark[0].flags & MARK_EVENT));
    accepted = 0;
    CHECK(!hos_coop_overlay_snapshot(&overlay, 1));

    label_setup();   /* this game's own event: its own place is not current, so no marks at all (as before) */
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    frame(16), game_makes(), frame(16);
    they_are_at("Forest", 1, 2, 3, 0, held);
    held_for("Forest", COOP_PLAYERS_EVENT_LABEL_MS + 100);
    CHECK(hos_coop_overlay_snapshot(&overlay, 1) && (overlay.mark[0].flags & MARK_EVENT));
    st(events + 104, 0x1234, 8);
    play_for(600), they_are_at("Forest", 1, 2, 3, 0, held), play_for(100);
    CHECK(!hos_coop_overlay_snapshot(&overlay, 1));
    fresh();   /* the log says it too (HOS_COOP_TRACE): a held pose is not the walking line again */
    child_link();
    setenv("HOS_COOP_PLAYERS", "1", 1), setenv("HOS_COOP_TRACE", "1", 1);
    room(1), accepted = 1u << 2;
    hos_oot_coop_players_start();
    link_at("Forest", 0, 0, 0, 0);
    frame(16);
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD | COOP_POS_LOADED);
    CHECK(logged("member 2 says: Forest, in the world, child Link\n"));
    they_are_at("Forest", 1, 2, 3, 0, held | COOP_POS_LOADED);
    CHECK(logged("member 2 says: Forest, in the world, child Link, its game plays an event\n"));
    printf("coop players: the cutscene label: after %d ms of held poses, off at once by a pose that is not held, over a body in this map, alone with names off\n", COOP_PLAYERS_EVENT_LABEL_MS);
}

/* A friend's game goes through a door. The door plays an event of its own before the game leaves the world: in a game hold (the Debug travel runs the door's own
   event) this game heard member 2's event begin and, 1.21 s later on this clock, its game in no world (the load). Over all of that time the body is held and must
   wear no label: a map change is not a cutscene. */
static void event_door(void) {
    enum { DOOR_EVENT_MS = 1250 };   /* (the measured 1.21 s, and a little more) */
    MkwVkCoopOverlay overlay;
    label_setup();
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD);
    frame(16), game_makes(), frame(16);
    CHECK(P.puppet[2].state == PP_SHOWN);
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD | COOP_POS_EVENT);
    const uint64_t began = now_ms;
    int named = 0, labelled = 0;
    for (uint64_t at = 10; at <= DOOR_EVENT_MS; at += 10) {
        play_for(10);
        if (at % 500 < 10) they_are_at("Forest", 1, 2, 3, 0, COOP_POS_IN_WORLD | COOP_POS_EVENT);   /* (a held pose every half second) */
        const int have = hos_coop_overlay_snapshot(&overlay, 1) && overlay.nmarks == 1;
        named += have && (overlay.mark[0].flags & HOS_COOP_MARK_NAME) != 0;
        labelled += have && (overlay.mark[0].flags & MARK_EVENT) != 0;
    }
    CHECK(now_ms == began + DOOR_EVENT_MS && named == DOOR_EVENT_MS / 10);   /* held and named the whole time ... */
    CHECK(labelled == 0);                                                    /* ... and never labelled */
    they_are_at("Forest", 1, 2, 3, 0, COOP_POS_LOADED);   /* the game leaves the world */
    frame(16);
    CHECK(!hos_coop_overlay_snapshot(&overlay, 1) || overlay.nmarks == 0 || !(overlay.mark[0].flags & MARK_EVENT));
    printf("coop players: a door's event (%d ms in the world before the load) never wears the cutscene label\n", DOOR_EVENT_MS);
}

/* A friend's body while its game plays an event: the place and the animation frame it was given every update are the same, every update; nothing of
   its own motion between them; and at the end it goes to the new place without going past it */
static void event_puppet(void) {
    CoopPos theirs = {.flags = COOP_POS_IN_WORLD, .area = "Forest", .pos = {3, 5, 3}, .yaw = 1.0f, .nslots = 1, .slot = {{"Move", 7.0f}}};
    fresh();
    child_link();
    setenv("HOS_COOP_PLAYERS", "1", 1), setenv("HOS_COOP_PLAYERS_ANIM", "1", 1);
    assets_ready = 1;
    room(1), accepted = 1u << 2, made_has_anim = 1;
    hos_oot_coop_players_start();
    link_at("Forest", 10, 5, 20, 0);
    theirs_send(&theirs), frame(16);
    game_makes();
    frame(16);
    for (int i = 0; i < 15; i++) {   /* it walks: 0.2 m and an animation frame on every 66 ms */
        theirs.pos[0] += 0.2f, theirs.slot[0].frame += 1;
        theirs_send(&theirs), frame(COOP_PLAYERS_SEND_MS);
    }
    CHECK(P.puppet[2].state == PP_SHOWN && calls[FN_PLAY] == 1 && calls[FN_FRAME_SET] > 10);
    theirs.pos[0] += 0.2f, theirs.slot[0].frame += 1;
    theirs.flags |= COOP_POS_EVENT;   /* its event begins: where it was, and the frame it was at, held */
    const float fx = theirs.pos[0], ff = theirs.slot[0].frame;
    theirs_send(&theirs);
    uint64_t sent_at = now_ms;
    const int plays = calls[FN_PLAY];
    int placed = 0, pinned = 0, drifted = 0;
    for (int i = 0; i < 300; i++) {   /* five seconds in frames of 16 ms, a held pose every 500 ms */
        if (now_ms - sent_at >= COOP_PLAYERS_EVENT_MS) theirs_send(&theirs), sent_at = now_ms;
        const int m = calls[FN_MTX], f = calls[FN_FRAME_SET];
        frame(16);
        if (i < 20) continue;   /* (the body settles over the first 300 ms) */
        placed += calls[FN_MTX] > m, pinned += calls[FN_FRAME_SET] > f;
        drifted += mtx[3] != fx || mtx[7] != 5 || mtx[11] != 3 || frame_set.frame != ff;
    }
    /* every update places the body at the same place and sets the animation frame again (so the actor's own animation cannot run on between) */
    CHECK(placed == 280 && pinned == 280 && !drifted && calls[FN_PLAY] == plays && P.puppet[2].state == PP_SHOWN);
    theirs_send(&theirs);   /* one more held pose; the scene ends 144 ms later, far away */
    for (int i = 0; i < 9; i++) frame(16);
    theirs.flags &= (uint8_t)~COOP_POS_EVENT, theirs.pos[0] = fx + 40, theirs.slot[0].frame = 3.0f;
    theirs_send(&theirs);
    float prev = fx;
    int over = 0, back = 0;
    for (int i = 0; i < 40; i++) {
        frame(16);
        over += mtx[3] > fx + 40 + 1e-3f, back += mtx[3] < prev - 1e-4f, prev = mtx[3];
    }
    CHECK(!over && !back && fabsf(mtx[3] - (fx + 40)) < 1e-3f && frame_set.frame == 3.0f);
    made_has_anim = 0;
    printf("coop players: a friend's event: the body is placed at the same place and animation frame every update, and goes to the new place at its end without overshoot\n");
}

/* A friend's event and the follower (host/coop_follow.h). What the fold got wrong, and what this case states.
   The adapter told the follower no event ever runs (coop_players_follow's `held` was a literal 0: the port's follower was made before the POS flag, and docs/coop.md
   said "a body is not held during their cutscene yet"). So (1) at the event's place the follower still ran on the held poses, and (2) at the event's end, where
   the receiver's place goes from the last held pose to the new one in the poses' own gap (40 m in 144 ms is 4.4 m a frame at 16 ms), every one of those steps
   was past COOP_SNAP_M and under COOP_SNAP_WARP_M, which the smoother eases: each began a new ease, and the body was drawn at COOP_SNAP_EASE_SPEED (15 m/s, 0.24 m
   a frame), 8 m on its way after the 40 frames event_puppet waits and 2.7 s from where it was for 40 m, behind a player that had long run on. Two smoothings, the
   follower's over the poses' own sweep. The follower is told instead (host/coop_follow.h's `held`: "the player's event runs: a jump is a real teleport, drawn at
   once"): from the held pose, along the sweep and over the gap of the first pose after the event (the sweep's last step lands there) it carries nothing and eases
   nothing and the body is drawn where the poses say; the poses after that are followed afresh from where the body is, with no jump. far_m: how far the event moved
   the player. */
static void event_follow_run(float far_m) {
    CoopPos theirs = {.flags = COOP_POS_IN_WORLD, .area = "Forest", .pos = {3, 5, 3}, .yaw = 1.0f, .nslots = 1, .slot = {{"Move", 7.0f}}};
    fresh();
    child_link();
    setenv("HOS_COOP_PLAYERS", "1", 1), setenv("HOS_COOP_PLAYERS_ANIM", "1", 1);
    assets_ready = 1;
    room(1), accepted = 1u << 2, made_has_anim = 1;
    hos_oot_coop_players_start();
    link_at("Forest", 10, 5, 20, 0);
    theirs_send(&theirs), frame(16);
    game_makes();
    frame(16);
    for (int i = 0; i < 15; i++) {   /* it walks: followed, as ever */
        theirs.pos[0] += 0.2f, theirs.slot[0].frame += 1;
        theirs_send(&theirs), frame(COOP_PLAYERS_SEND_MS);
    }
    const CoopFollowBody *const body = &P.puppet[2].follow;
    CHECK(P.puppet[2].state == PP_SHOWN && body->follow.have && !coop_smoother_easing(&body->smooth));
    theirs.pos[0] += 0.2f, theirs.slot[0].frame += 1;
    theirs.flags |= COOP_POS_EVENT;   /* its event begins: where it was, held */
    const float fx = theirs.pos[0];
    theirs_send(&theirs);
    uint64_t sent_at = now_ms;
    int running = 0, easing = 0, drifted = 0;
    for (int i = 0; i < 100; i++) {   /* 1.6 s of the event, a held pose every 500 ms */
        if (now_ms - sent_at >= COOP_PLAYERS_EVENT_MS) theirs_send(&theirs), sent_at = now_ms;
        frame(16);
        if (i < 20) continue;   /* (the body settles over the first 300 ms: the time shown is the delay behind the pose) */
        running += body->follow.have || body->turn.have, easing += coop_smoother_easing(&body->smooth), drifted += mtx[3] != fx;
    }
    /* at the event's place the follower is not running: nothing carried, nothing eased, the body exactly where the pose says */
    CHECK(!running && !easing && !drifted);
    theirs_send(&theirs);   /* one more held pose; the event ends 144 ms later, far away */
    for (int i = 0; i < 9; i++) frame(16);
    theirs.flags &= (uint8_t)~COOP_POS_EVENT, theirs.pos[0] = fx + far_m, theirs.slot[0].frame = 3.0f;
    theirs_send(&theirs);
    /* it walks on at once, a pose every 4 frames (64 ms) and 0.2 m: the poses after the event's last arrive while the time shown is still on the way to it, as in play */
    float sent_x = theirs.pos[0], prev = fx;
    int arrived = -1, over = 0, back = 0, big = 0;
    running = easing = 0;
    for (int i = 0; i < 60; i++) {
        if (i % 4 == 3) theirs.pos[0] += 0.2f, theirs.slot[0].frame += 1, sent_x = theirs.pos[0], theirs_send(&theirs);
        frame(16);
        if (arrived < 0 && mtx[3] > fx + far_m - 1e-3f) arrived = i;
        else if (arrived >= 0) big += fabsf(mtx[3] - prev) > COOP_SNAP_M;
        if (arrived < 0) running += body->follow.have || body->turn.have;
        over += mtx[3] > sent_x + 1e-3f, back += mtx[3] < prev - 1e-4f, easing += coop_smoother_easing(&body->smooth), prev = mtx[3];
    }
    /* the body goes where the poses go, in the poses' own gap (9 frames) behind the delay (COOP_PLAYERS_BEHIND_MS, 7): at the new place by the 16th frame, never eased,
       never past the newest pose, never back, the follower not running on the way, and after it a walk of small steps, followed again */
    CHECK(arrived >= 0 && arrived <= 16 && !running && !easing && !over && !back && !big && body->follow.have && P.puppet[2].state == PP_SHOWN);
    made_has_anim = 0;
}
static void event_follow(void) {
    event_follow_run(40.0f);   /* a scene's warp: well past COOP_SNAP_WARP_M */
    event_follow_run(12.0f);   /* through a door: the kind of jump the smoother eases when no event is known; the poses' sweep is this one's smoothing */
    printf("coop players: a friend's event and the follower: told the event runs, it carries and eases nothing from the held pose to the place the event ends at, and follows afresh after it\n");
}

int main(int argc, char **argv) {
    messages();
    slow();
    apart();
    arrival();
    trimmed();
    trimmed_same();
    clock_bounds();
    interpolation_bounds();
    event_send();
    event_receive();
    if (argc < 2) { fprintf(stderr, "usage: %s <steps file>\n", argv[0]); return 2; }
    game_side(argv[1]);
    body_gear();
    gear_codec();
    outfit_sender();
    outfit_receiver();
    hud_privacy();
    version_notice();
    hide_cause();
    consent_keep();
    event_sender();
    event_label();
    event_door();
    event_puppet();
    event_follow();
    pose_trace(argc > 2 ? argv[2] : ".");
    if (failures) { fprintf(stderr, "%d checks failed\n", failures); return 1; }
    printf("coop players: all checks passed\n");
    return 0;
}
