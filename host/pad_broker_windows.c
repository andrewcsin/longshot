/* Controller transport for the Windows sandbox. The game keeps pad_sdl.c's
   mapping, deadzones, motion filtering and input merge. Only SDL's device access
   runs outside the container. The dedicated pipe is never used for web requests.

   Client snapshots/handles/commands belong to pad_sdl.c's single poll thread.
   The haptics worker cannot touch them: raw effects are unavailable remotely.
   The server admits one session, owns every SDL handle, closes them on disconnect,
   and never takes a device path or raw report from the confined client. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "hos_sdl.h"
#include "sandbox.h"
#include "broker_frame.h"
#include "pad_broker.h"
#include "steam_pads.h"

static INIT_ONCE remote_once = INIT_ONCE_STATIC_INIT;
static int remote;
static BOOL CALLBACK remote_init(PINIT_ONCE once, PVOID param, PVOID *context) {
    (void)once; (void)param; (void)context;
    remote = hos_sandbox_confined() && hos_broker_has_pads();
    return TRUE;
}
int hos_pad_broker_remote(void) {
    InitOnceExecuteOnce(&remote_once, remote_init, NULL, NULL);
    return remote;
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
        /* motion_poll rolls both sensors back immediately if enabling either
           fails. A queued-but-unacknowledged command cannot report failure:
           wait for this command's snapshot before deciding. */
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

/* ---- broker process (hos_sandbox_confined is false: wrappers use native SDL) ---- */
typedef struct { void *pads[BROKER_PADS_MAX]; uint32_t enabled[BROKER_PADS_MAX], virtual_pad[BROKER_PADS_MAX]; ULONGLONG scan; } PadSession;
static LONG occupied;
static int initialized;
static int server_start(void) {
    if (initialized) return 1;
    if (!hos_sdl_load()) return 0;
    hos_sdl_hint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
    hos_sdl_hint("SDL_JOYSTICK_HIDAPI_PS4_RUMBLE", "1");
    hos_sdl_hint("SDL_JOYSTICK_HIDAPI_PS5_RUMBLE", "1");
    hos_sdl_hint("SDL_GAMECONTROLLER_USE_BUTTON_LABELS", "0");
    if (hos_sdl_knows_steam_pads()) {
        char ignore[4096];
        if (steam_pads_without_valve(getenv("SDL_GAMECONTROLLER_IGNORE_DEVICES"), ignore, sizeof ignore) > 0)
            hos_sdl_hint_override("SDL_GAMECONTROLLER_IGNORE_DEVICES", ignore);
    }
    initialized = hos_sdl_init(HOS_SDL_GAMEPAD);
    return initialized;
}
void hos_pad_broker_release(void *session) {
    PadSession *s = session;
    if (!s) return;
    for (int i = 0; i < BROKER_PADS_MAX; i++) if (s->pads[i]) hos_sdl_pad_close(s->pads[i]);
    free(s);
    InterlockedExchange(&occupied, 0);
}
int hos_pad_broker_serve(void **session, const void *request, size_t bytes, BrokerPadSnapshot *out) {
    BrokerPadRequest req;
    memset(out, 0, sizeof *out);
    if (bytes != sizeof req) return BROKER_E_FRAME;
    memcpy(&req, request, sizeof req);
    if (!broker_pad_request_valid(&req)) return BROKER_E_FRAME;
    PadSession *s = *session;
    if (!s) {
        if (InterlockedCompareExchange(&occupied, 1, 0)) return BROKER_E_BUSY;
        s = calloc(1, sizeof *s);
        if (!s || !server_start()) { free(s); InterlockedExchange(&occupied, 0); return BROKER_E_FAILED; }
        *session = s;
    }
    hos_sdl_pads_update();
    for (int i = 0; i < BROKER_PADS_MAX; i++) if (s->pads[i] && !hos_sdl_pad_connected(s->pads[i])) {
        hos_sdl_pad_close(s->pads[i]); s->pads[i] = NULL; s->enabled[i] = 0;
    }
    const ULONGLONG now = GetTickCount64();
    if (!s->scan || now - s->scan >= 1000) {
        s->scan = now;
        int32_t ids[32]; int opens[32];
        const int count = hos_sdl_pads_list(ids, opens, 32);
        for (int j = 0; j < count; j++) {
            int exists = 0, slot = -1;
            for (int i = 0; i < BROKER_PADS_MAX; i++) {
                if (s->pads[i] && hos_sdl_pad_id(s->pads[i]) == ids[j]) exists = 1;
                if (!s->pads[i] && slot < 0) slot = i;
            }
            if (exists || slot < 0) continue;
            void *p = hos_sdl_pad_open(opens[j]);
            if (!p) continue;
            s->pads[slot] = p;
            s->virtual_pad[slot] = !!hos_sdl_pad_virtual(ids[j], opens[j]);
        }
    }
    for (int i = 0; i < BROKER_PADS_MAX; i++) {
        void *p = s->pads[i];
        if (!p) continue;
        BrokerPadState *v = &out->pads[out->count++];
        /* SDL2's first instance is 0; reserve wire ID 0 for an empty slot. */
        v->id = (uint32_t)hos_sdl_pad_id(p) + 1u;
        for (int j = 0; j < BROKER_PADS_MAX; j++) {
            const BrokerPadCommand *c = &req.pads[j];
            if (c->id != v->id) continue;
            /* (the client caps it too; the broker holds to it whatever the client sent) */
            if (c->flags & 1) hos_sdl_pad_rumble(p, (uint16_t)c->low, (uint16_t)c->high, c->ms > 1000 ? 1000 : c->ms);
            for (int t = 1; t <= 2; t++) {
                const uint32_t bit = 1u << (t - 1);
                if ((c->flags & (bit << 2)) && hos_sdl_pad_sensor_enable(p, t, (c->enabled & bit) != 0)) {
                    if (c->enabled & bit) s->enabled[i] |= bit; else s->enabled[i] &= ~bit;
                }
            }
        }
        for (int b = 0; b < 26; b++) if (hos_sdl_pad_button(p, b)) v->buttons |= 1u << b;
        for (int a = 0; a < 6; a++) v->axes[a] = hos_sdl_pad_axis(p, a);
        v->type = (uint32_t)hos_sdl_pad_type(p);
        v->vendor = hos_sdl_pad_vendor(p); v->product = hos_sdl_pad_product(p);
        v->wireless = hos_sdl_pad_wireless(p);
        v->virtual_pad = s->virtual_pad[i];
        v->enabled = s->enabled[i];
        const uint64_t steam = hos_sdl_pad_steam_handle(p);
        v->steam[0] = (uint32_t)steam; v->steam[1] = (uint32_t)(steam >> 32);
        const char *name = hos_sdl_pad_name(p);
        size_t name_len = name ? strnlen(name, sizeof v->name - 1) : 0;
        if (name && name[name_len]) while (name_len && ((unsigned char)name[name_len] & 0xc0) == 0x80) name_len--;
        if (name_len) memcpy(v->name, name, name_len);
        v->name[name_len] = 0;
        for (int t = 1; t <= 2; t++) if (hos_sdl_pad_has_sensor(p, t)) {
            v->sensors |= 1u << (t - 1);
            if ((v->enabled & (1u << (t - 1))) && hos_sdl_pad_sensor(p, t, v->motion + (t - 1) * 3, 3)) v->valid |= 1u << (t - 1);
        }
    }
    return BROKER_OK;
}
#endif
