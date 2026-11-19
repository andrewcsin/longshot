/* (longshot) Down but not out's HUD, the host's side (host/oot_coop_downed_hud.h says what it is). */
#include "coop_net.h"   /* (first: winsock2.h before windows.h) */
#include <windows.h>
#include <string.h>

#include "coop.h"
#include "coop_downed.h"
#include "oot_coop_downed_hud.h"
#define HUD_BUILD   /* (the fixture of tests/test_oot_coop_downed_hud.py compiles the file from here on, with stand-ins for the includes above) */

enum { HUD_FRESH_MS = 400 };   /* the last frame's word counts this long: Link's update stopped (a load, a pause) and the HUD goes with it */

static struct {
    SRWLOCK lock;
    int on;                    /* something is published (atomic): the callback's off path is this one read */
    uint64_t at;
    MkwVkCoopDownedHud hud;
} H = {.lock = SRWLOCK_INIT};

static void name_of(const OotCoopDownedHudIn *in, uint8_t number, MkwVkCoopDownedHud *out) {
    if (number < 1 || number > OOT_HUD_MEMBERS) return;
    memcpy(out->name, in->names[number], sizeof out->name - 1);   /* (*out is zeroed: the last byte stays the name's end) */
}

void oot_coop_downed_hud_make(const OotCoopDownedHudIn *in, MkwVkCoopDownedHud *out) {
    memset(out, 0, sizeof *out);
    if (!in->live) return;
    if (in->state == COOP_DOWNED_STATE_DOWNED) {
        const uint64_t seconds = in->left_us / 1000000 + (in->left_us % 1000000 != 0);   /* a started second counts: it rounds up */
        out->kind = HOS_COOP_HUD_DOWN;
        out->left_s = (uint16_t)(seconds > 65535 ? 65535 : seconds);
        if (in->reviver >= 1 && in->reviver <= OOT_HUD_MEMBERS) {
            out->helped = 1;
            out->progress = in->progress;
            name_of(in, in->reviver, out);
        }
    } else if (in->state == COOP_DOWNED_STATE_SPECTATING) {
        out->kind = HOS_COOP_HUD_WATCH;
        name_of(in, in->watching, out);
    } else if (in->state == COOP_DOWNED_STATE_UP && in->revive_target >= 1 && in->revive_target <= OOT_HUD_MEMBERS) {
        out->kind = HOS_COOP_HUD_REVIVE;
        out->progress = in->target_progress;
        name_of(in, in->revive_target, out);
    }
}

void oot_coop_downed_hud_publish(const OotCoopDownedHudIn *in) {
    MkwVkCoopDownedHud hud;
    if (in) oot_coop_downed_hud_make(in, &hud);
    else memset(&hud, 0, sizeof hud);
    if (!hud.kind && !__atomic_load_n(&H.on, __ATOMIC_ACQUIRE)) return;   /* nothing shown and nothing to take back */
    AcquireSRWLockExclusive(&H.lock);
    H.hud = hud;
    H.at = coop_now_ms();
    __atomic_store_n(&H.on, hud.kind != 0, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&H.lock);
}

int hos_coop_downed_hud(MkwVkCoopDownedHud *out) {
    memset(out, 0, sizeof *out);
    if (!__atomic_load_n(&H.on, __ATOMIC_ACQUIRE)) return 0;
    AcquireSRWLockExclusive(&H.lock);
    const int fresh = coop_now_ms() - H.at < HUD_FRESH_MS;
    if (fresh) *out = H.hud;
    ReleaseSRWLockExclusive(&H.lock);
    return fresh;
}
