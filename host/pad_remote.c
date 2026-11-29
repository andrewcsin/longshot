/* (longshot) The confined game's controllers through the builder, both systems (pad_broker.h; host/hos_sdl.c's PAD_REMOTE):
   the builder holds SDL3 and the devices (build_core::pads), the game a snapshot each poll over its pads connection
   (hos_broker_pad_exchange: host/broker_windows.c's pipe, host/broker.c's SOCK_SEQPACKET socket). The game keeps
   pad_sdl.c's mapping, dead zones, motion filtering and input merge. Snapshots, handles and commands belong to
   pad_sdl.c's one poll thread; the haptics worker cannot touch them: raw effects are not served. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>   /* (Linux: host/posix's, the Interlocked calls)*/
#include <stdint.h>
#include <string.h>
#include "pad_broker.h"
#include "sandbox.h"

/* whether the pads are the builder's: the game confined, and the builder's greeting said it serves them. Decided at the
   first ask (after hos_broker_launch's greeting) and kept */
static volatile LONG remote_state;   /* 0 not decided, 1 no, 2 yes */
static int remote_decide(void) { return hos_sandbox_confined() && hos_broker_has_pads() ? 2 : 1; }
int hos_pad_broker_remote(void) {
    LONG s = InterlockedCompareExchange(&remote_state, 0, 0);
    if (!s) InterlockedExchange(&remote_state, s = remote_decide());
    return s == 2;
}
static BrokerPadSnapshot latest;
static BrokerPadState handles[BROKER_PADS_MAX];
static BrokerPadRequest pending;
static const BrokerPadState *find_pad(uint32_t id) {
    for (uint32_t i = 0; i < latest.count; i++) if (latest.pads[i].id == id) return &latest.pads[i];
    return NULL;
}
void hos_pad_broker_update(void) {
    BrokerPadSnapshot got = {0};
    pending.version = 1;
    if (!hos_broker_pad_exchange(&pending, &got) || got.count > BROKER_PADS_MAX) {
        memset(&got, 0, sizeof got);
        /* A new session can reuse SDL instance IDs, but not sensor state. */
        memset(handles, 0, sizeof handles);
    }
    memset(&pending, 0, sizeof pending);
    latest = got;
    for (int i = 0; i < BROKER_PADS_MAX; i++) {
        const BrokerPadState *state = handles[i].id ? find_pad(handles[i].id) : NULL;
        if (state) handles[i] = *state;
        else {
            handles[i].buttons = handles[i].valid = 0;
            memset(handles[i].axes, 0, sizeof handles[i].axes);
            memset(handles[i].motion, 0, sizeof handles[i].motion);
        }
    }
}
int hos_pad_broker_list(int32_t *ids, int *opens, int max) {
    int n = (int)latest.count < max ? (int)latest.count : max;
    for (int i = 0; i < n; i++) ids[i] = opens[i] = (int32_t)latest.pads[i].id;
    return n;
}
int hos_pad_broker_virtual(int32_t id) {
    const BrokerPadState *p = find_pad((uint32_t)id);
    return p && p->virtual_pad;
}
void *hos_pad_broker_open(int id) {
    const BrokerPadState *state = find_pad((uint32_t)id);
    if (state) for (int i = 0; i < BROKER_PADS_MAX; i++) if (!handles[i].id) {
        handles[i] = *state;
        return &handles[i];
    }
    return NULL;
}
void hos_pad_broker_close(void *pad) {
    BrokerPadState *p = pad;
    if (!p) return;
    for (int i = 0; i < BROKER_PADS_MAX; i++) if (pending.pads[i].id == p->id) memset(&pending.pads[i], 0, sizeof pending.pads[i]);
    memset(p, 0, sizeof *p);
}
int hos_pad_broker_connected(void *pad) { return pad && find_pad(((BrokerPadState *)pad)->id) != NULL; }
int16_t hos_pad_broker_axis(void *pad, int axis) {
    return pad && axis >= 0 && axis < 6 ? (int16_t)((BrokerPadState *)pad)->axes[axis] : 0;
}
int hos_pad_broker_button(void *pad, int button) {
    return pad && button >= 0 && button < 26 ? !!(((BrokerPadState *)pad)->buttons & (1u << button)) : 0;
}
int hos_pad_broker_has_sensor(void *pad, int type) {
    return pad && type >= 1 && type <= 2 && (((BrokerPadState *)pad)->sensors & (1u << (type - 1))) != 0;
}
int hos_pad_broker_sensor_enable(void *pad, int type, int on) {
    if (!hos_pad_broker_has_sensor(pad, type)) return 0;
    const BrokerPadState *p = pad;
    const uint32_t bit = 1u << (type - 1);
    for (int i = 0; i < BROKER_PADS_MAX; i++) if (!pending.pads[i].id || pending.pads[i].id == p->id) {
        BrokerPadCommand *c = &pending.pads[i];
        c->id = p->id; c->flags |= bit << 2;
        if (on) c->enabled |= bit; else c->enabled &= ~bit;
        /* motion_poll rolls both sensors back immediately if enabling either fails. A queued-but-unacknowledged command
           cannot report failure: wait for this command's snapshot before deciding. */
        hos_pad_broker_update();
        return hos_pad_broker_connected(pad) && !!(p->enabled & bit) == !!on;
    }
    return 0;
}
int hos_pad_broker_sensor(void *pad, int type, float *data, int n) {
    if (!hos_pad_broker_has_sensor(pad, type) || !data || n < 0 || n > 3 ||
        !(((BrokerPadState *)pad)->valid & (1u << (type - 1)))) return 0;
    memcpy(data, ((BrokerPadState *)pad)->motion + (type - 1) * 3, (size_t)n * sizeof(float));
    return 1;
}
void hos_pad_broker_rumble(void *pad, uint16_t low, uint16_t high, uint32_t ms) {
    if (!pad) return;
    const uint32_t id = ((BrokerPadState *)pad)->id;
    if (!id) return;
    for (int i = 0; i < BROKER_PADS_MAX; i++) if (!pending.pads[i].id || pending.pads[i].id == id) {
        BrokerPadCommand *c = &pending.pads[i];
        c->id = id;
        if (ms > 1000) ms = 1000;
        c->flags |= 1, c->low = low, c->high = high, c->ms = ms;
        break;
    }
}
/* (the end of the pads' client) */
