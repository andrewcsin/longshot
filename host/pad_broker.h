/* Windows AppContainer controllers: SDL stays in the broker, which exposes only
   bounded gamepad state and ordinary motor commands. No paths, handles, raw HID
   reports, keyboard or mouse input cross this channel. See pad_broker_windows.c. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

#define BROKER_PADS_MAX 8
/* Fixed-width, little-endian Windows wire structures. Replies carry only the
   count and populated slots; there are no pointers or implicit padding. */
typedef struct {
    uint32_t id, buttons;
    int32_t axes[6];
    uint32_t type, vendor, product;
    int32_t wireless;
    uint32_t steam[2], sensors, valid, enabled, virtual_pad;
    float motion[6];
    char name[128];
} BrokerPadState;
typedef struct { uint32_t count; BrokerPadState pads[BROKER_PADS_MAX]; } BrokerPadSnapshot;
/* flags: 1 ordinary motors, 4 accelerometer, 8 gyroscope.
   enabled: bit 0 accelerometer, bit 1 gyroscope; changed only when its flag is set. */
typedef struct { uint32_t id, flags, low, high, ms, enabled; } BrokerPadCommand;
typedef struct { uint32_t version; BrokerPadCommand pads[BROKER_PADS_MAX]; } BrokerPadRequest;
_Static_assert(sizeof(BrokerPadState) == 224, "controller wire state");
_Static_assert(sizeof(BrokerPadSnapshot) == 1796, "controller wire snapshot");
_Static_assert(sizeof(BrokerPadRequest) == 196, "controller wire request");

static inline int broker_pad_snapshot_valid(const BrokerPadSnapshot *s, size_t bytes) {
    if (bytes < offsetof(BrokerPadSnapshot, pads) || s->count > BROKER_PADS_MAX ||
        bytes != offsetof(BrokerPadSnapshot, pads) + s->count * sizeof s->pads[0]) return 0;
    for (uint32_t i = 0; i < s->count; i++) {
        const BrokerPadState *p = &s->pads[i];
        if (p->virtual_pad > 1 || !p->id || !memchr(p->name, 0, sizeof p->name) || (p->buttons >> 26) ||
            (p->sensors & ~3u) || (p->enabled & ~p->sensors) || (p->valid & ~p->enabled)) return 0;
        for (int a = 0; a < 6; a++)
            if (p->axes[a] < -32768 || p->axes[a] > 32767 || !isfinite(p->motion[a])) return 0;
        for (uint32_t j = 0; j < i; j++) if (s->pads[j].id == p->id) return 0;
    }
    return 1;
}

/* Reject the complete request before performing any device operation. */
static inline int broker_pad_request_valid(const BrokerPadRequest *r) {
    if (r->version != 1) return 0;
    for (int i = 0; i < BROKER_PADS_MAX; i++) {
        const BrokerPadCommand *c = &r->pads[i];
        if ((c->flags & ~13u) || c->enabled > 3 || (c->flags && !c->id) || c->low > 65535 || c->high > 65535 ||
            c->ms > 1000) return 0;
    }
    return 1;
}

#ifdef _WIN32
int hos_broker_has_pads(void);
int hos_pad_broker_remote(void);
void hos_pad_broker_update(void);
int hos_pad_broker_list(int32_t *ids, int *opens, int max);
int hos_pad_broker_virtual(int32_t id);
void *hos_pad_broker_open(int id);
void hos_pad_broker_close(void *pad);
int hos_pad_broker_connected(void *pad);
int16_t hos_pad_broker_axis(void *pad, int axis);
int hos_pad_broker_button(void *pad, int button);
int hos_pad_broker_sensor(void *pad, int type, float *data, int n);
int hos_pad_broker_has_sensor(void *pad, int type);
int hos_pad_broker_sensor_enable(void *pad, int type, int on);
void hos_pad_broker_rumble(void *pad, uint16_t low, uint16_t high, uint32_t ms);

/* A dedicated authenticated broker connection; failure clears the client's
   input and retries at most once a second. Only the controller poller calls it. */
int hos_broker_pad_exchange(const BrokerPadRequest *request, BrokerPadSnapshot *snapshot);
/* Per-connection server ownership: at most one controller session at a time.
   All SDL operations, including closing devices, run on that connection's thread. */
int hos_pad_broker_serve(void **session, const void *request, size_t bytes, BrokerPadSnapshot *out);
void hos_pad_broker_release(void *session);
#define PAD_REMOTE(value) do { if (hos_pad_broker_remote()) return (value); } while (0)
#define PAD_REMOTE_VOID(action) do { if (hos_pad_broker_remote()) { action; return; } } while (0)
#else
#define PAD_REMOTE(value) do {} while (0)
#define PAD_REMOTE_VOID(action) do {} while (0)
#endif
