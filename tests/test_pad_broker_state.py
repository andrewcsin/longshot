"""Game-free controller broker lifecycle, commands and failed-input checks.

Compiles the real client and server with fake SDL devices, including SDL2 ID 0,
two controllers, hotplug, ownership, malformed requests, sensors, motor limits,
and a lost connection while a button and stick are held.
Run: python -I tests/test_pad_broker_state.py [--cc clang]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between

ROOT = Path(__file__).resolve().parents[1]
PRELUDE = r'''
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pad_broker.h"
#include "broker_frame.h"
#include "hos_sdl.h"
#include "steam_pads.h"
typedef unsigned long long ULONGLONG;
typedef long LONG;
static ULONGLONG now = 1;
static ULONGLONG GetTickCount64(void) { return now; }
static LONG InterlockedExchange(LONG *p, LONG value) { LONG old = *p; *p = value; return old; }
static LONG InterlockedCompareExchange(LONG *p, LONG value, LONG cmp) {
    LONG old = *p; if (old == cmp) *p = value; return old;
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct { int id, present, opened, button, axis, sensors; } Device;
static Device devices[2] = {{0,1,0,1,24000,0}, {1,1,0,0,-16000,0}};
static int opens, closes, reads, motor_calls, sensor_calls, enable_ok = 1, exchange_ok = 1;
static const char *first_name = "zero pad";
static void *session;
int hos_sdl_load(void) { return 3; }
void hos_sdl_hint(const char *name, const char *value) { (void)name; (void)value; }
int hos_sdl_hint_override(const char *name, const char *value) { (void)name; (void)value; return 1; }
int hos_sdl_knows_steam_pads(void) { return 1; }
int hos_sdl_init(uint32_t flags) { CHECK(flags == HOS_SDL_GAMEPAD); now += 350; return 1; }
void hos_sdl_pads_update(void) { reads++; }
int hos_sdl_pads_list(int32_t *ids, int *args, int max) {
    int n = 0; for (int i = 0; i < 2 && n < max; i++) if (devices[i].present) { ids[n] = devices[i].id; args[n++] = i; } return n;
}
void *hos_sdl_pad_open(int index) { CHECK(index >= 0 && index < 2); opens++; devices[index].opened++; now += 300; return &devices[index]; }
void hos_sdl_pad_close(void *p) { closes++; ((Device *)p)->opened--; ((Device *)p)->sensors = 0; }
int hos_sdl_pad_connected(void *p) { return ((Device *)p)->present; }
int32_t hos_sdl_pad_id(void *p) { return ((Device *)p)->id; }
int hos_sdl_pad_button(void *p, int b) { return b == 0 && ((Device *)p)->button; }
int16_t hos_sdl_pad_axis(void *p, int a) { return a == 0 ? (int16_t)((Device *)p)->axis : 0; }
int hos_sdl_pad_virtual(int32_t id, int index) { CHECK(devices[index].id == id); return index == 1; }
int hos_sdl_pad_type(void *p) { (void)p; return 11; }
uint16_t hos_sdl_pad_vendor(void *p) { (void)p; return 0x57e; }
uint16_t hos_sdl_pad_product(void *p) { (void)p; return 0x2009; }
int hos_sdl_pad_wireless(void *p) { (void)p; return 1; }
uint64_t hos_sdl_pad_steam_handle(void *p) { (void)p; return 0; }
const char *hos_sdl_pad_name(void *p) { return ((Device *)p)->id ? "second pad" : first_name; }
void hos_sdl_pad_rumble(void *p, uint16_t lo, uint16_t hi, uint32_t ms) {
    CHECK(p == &devices[0]); CHECK(lo == 123 && hi == 456 && ms <= 1000); motor_calls++;
}
int hos_sdl_pad_has_sensor(void *p, int t) { (void)p; return t == 1 || t == 2; }
int hos_sdl_pad_sensor_enable(void *p, int t, int on) {
    sensor_calls++; if (!enable_ok) return 0;
    if (on) ((Device *)p)->sensors |= 1 << (t - 1); else ((Device *)p)->sensors &= ~(1 << (t - 1)); return 1;
}
int hos_sdl_pad_sensor(void *p, int t, float *data, int n) {
    CHECK(n == 3); if (!(((Device *)p)->sensors & (1 << (t - 1)))) return 0;
    data[0] = 1.0f; data[1] = 2.0f; data[2] = 3.0f; return 1;
}
'''
MAIN = r'''
int hos_broker_pad_exchange(const BrokerPadRequest *request, BrokerPadSnapshot *out) {
    return exchange_ok && hos_pad_broker_serve(&session, request, sizeof *request, out) == BROKER_OK;
}
int main(void) {

    BrokerPadRequest req = {0}; BrokerPadSnapshot out; void *other = NULL;
    memset(&out, 0, sizeof out); out.count = 1; out.pads[0].id = 1;
    const size_t one_pad = offsetof(BrokerPadSnapshot, pads) + sizeof out.pads[0];
    CHECK(broker_pad_snapshot_valid(&out, one_pad));
    CHECK(!broker_pad_snapshot_valid(&out, one_pad + 1));
    memset(out.pads[0].name, 'x', sizeof out.pads[0].name);
    CHECK(!broker_pad_snapshot_valid(&out, one_pad));
    char long_name[130]; memset(long_name, 'a', 126);
    memcpy(long_name + 126, "\xe2\x82\xac", 4); first_name = long_name;
    req.version = 1;
    CHECK(hos_pad_broker_serve(&session, &req, sizeof req - 1, &out) == BROKER_E_FRAME);
    CHECK(!session && !opens);
    req.pads[0].flags = 16;
    CHECK(hos_pad_broker_serve(&session, &req, sizeof req, &out) == BROKER_E_FRAME);
    req.pads[0].flags = 2; /* trigger motors are not part of this protocol */
    CHECK(hos_pad_broker_serve(&session, &req, sizeof req, &out) == BROKER_E_FRAME);
    req.pads[0].flags = 0;
    hos_pad_broker_update();
    CHECK(strlen(latest.pads[0].name) == 126 && latest.pads[0].name[126] == 0);
    CHECK(opens == 2 && latest.count == 2);
    CHECK(hos_pad_broker_serve(&other, &req, sizeof req, &out) == BROKER_E_BUSY && !other);
    int32_t ids[8]; int args[8];
    CHECK(hos_pad_broker_list(ids, args, 8) == 2 && ids[0] != 0 && ids[0] != ids[1]);
    CHECK(!hos_pad_broker_virtual(ids[0]) && hos_pad_broker_virtual(ids[1]));
    void *a = hos_pad_broker_open(args[0]), *b = hos_pad_broker_open(args[1]);
    CHECK(a && b && a != b && !strcmp(((BrokerPadState *)a)->name, latest.pads[0].name));
    CHECK(hos_pad_broker_axis(a, 0) == 24000 && hos_pad_broker_axis(b, 0) == -16000);
    CHECK(hos_pad_broker_button(a, 0) && !hos_pad_broker_button(b, 0));
    CHECK(!hos_pad_broker_button(a, 32) && !hos_pad_broker_axis(a, -1));
    hos_pad_broker_rumble(a, 123, 456, 9000);
    hos_pad_broker_update(); CHECK(motor_calls == 1);
    hos_pad_broker_update(); CHECK(motor_calls == 1); /* commands consumed once */
    enable_ok = 0;
    CHECK(!hos_pad_broker_sensor_enable(a, 1, 1));
    CHECK(sensor_calls == 1 && !devices[0].sensors);
    /* motion_poll rolls both sensors back when enabling either fails. */
    CHECK(hos_pad_broker_sensor_enable(a, 1, 0));
    CHECK(hos_pad_broker_sensor_enable(a, 2, 0));
    enable_ok = 1;
    CHECK(hos_pad_broker_sensor_enable(a, 1, 1) && hos_pad_broker_sensor_enable(a, 2, 1));
    hos_pad_broker_update(); CHECK(devices[0].sensors == 3);
    CHECK(hos_pad_broker_sensor_enable(a, 1, 1));
    float data[3]; CHECK(hos_pad_broker_sensor(a, 1, data, 3) && data[2] == 3.0f);
    CHECK(hos_pad_broker_sensor_enable(a, 1, 0));
    hos_pad_broker_update(); CHECK(devices[0].sensors == 2 && !hos_pad_broker_sensor(a, 1, data, 3));
    req.pads[0].id = ids[0]; req.pads[0].flags = 1; req.pads[0].ms = 1001;
    int old_reads = reads;
    CHECK(hos_pad_broker_serve(&session, &req, sizeof req, &out) == BROKER_E_FRAME && reads == old_reads);
    req.pads[0].ms = 0; req.pads[0].low = 65536;
    CHECK(!broker_pad_request_valid(&req));
    req.pads[0].low = 0; req.pads[0].enabled = 4;
    CHECK(!broker_pad_request_valid(&req));
    exchange_ok = 0; hos_pad_broker_update();
    CHECK(!hos_pad_broker_connected(a) && !hos_pad_broker_button(a, 0) && !hos_pad_broker_axis(a, 0));
    CHECK(!hos_pad_broker_axis(b, 0));
    hos_pad_broker_release(session); session = NULL;
    CHECK(!devices[0].sensors);
    exchange_ok = 1; hos_pad_broker_update();
    CHECK(!hos_pad_broker_connected(a) && !hos_pad_broker_axis(a, 0));
    hos_pad_broker_close(a); hos_pad_broker_close(b);
    a = hos_pad_broker_open(ids[0]); b = hos_pad_broker_open(ids[1]);
    CHECK(a && b && hos_pad_broker_axis(a, 0) == 24000 && !((BrokerPadState *)a)->enabled);
    devices[0].present = 0; hos_pad_broker_update();
    CHECK(closes == 3 && !hos_pad_broker_connected(a) && !hos_pad_broker_button(a, 0));
    hos_pad_broker_close(a);
    devices[0].id = 7; devices[0].present = 1; now += 1001; hos_pad_broker_update();
    CHECK(opens == 5 && latest.count == 2);
    a = hos_pad_broker_open(8); CHECK(a && hos_pad_broker_connected(a));
    hos_pad_broker_close(a); hos_pad_broker_close(b);
    hos_pad_broker_release(session); session = NULL;
    CHECK(closes == 5 && !occupied && !devices[0].opened && !devices[1].opened);
    memset(&req, 0, sizeof req); req.version = 1;
    CHECK(hos_pad_broker_serve(&other, &req, sizeof req, &out) == BROKER_OK);
    BrokerPadState zero = {0}; CHECK(!memcmp(&out.pads[2], &zero, sizeof zero));
    hos_pad_broker_release(other);
    puts("ok: broker ownership, bounds, input, ID zero, disconnect, hotplug, motors and sensor recovery");
    return 0;
}
'''

# Exercise the Windows request reader itself, with a message-mode pipe stub.
# In particular, the extra byte must not be clipped to sizeof(snapshot).
READER_PRELUDE = r'''
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pad_broker.h"
#include "broker_frame.h"
typedef void *HANDLE;
typedef unsigned long DWORD;
typedef unsigned long long ULONGLONG;
typedef int BOOL;
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define BUF_CAP (BROKER_HEADER + BROKER_PAYLOAD_MAX + 1)
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static uint8_t message[BUF_CAP];
static size_t message_len;
static int closed;
static void AcquireSRWLockExclusive(SRWLOCK *p) { (void)p; }
static void ReleaseSRWLockExclusive(SRWLOCK *p) { (void)p; }
static ULONGLONG GetTickCount64(void) { return 0; }
static void Sleep(DWORD ms) { (void)ms; }
static unsigned long GetLastError(void) { return 0; }
static BOOL PeekNamedPipe(HANDLE h, void *p, DWORD n, DWORD *r, DWORD *avail, DWORD *left) {
    (void)h; (void)p; (void)n; (void)r; (void)left; *avail = (DWORD)message_len; return 1;
}
static BOOL ReadFile(HANDLE h, void *p, DWORD cap, DWORD *got, void *overlapped) {
    (void)h; (void)overlapped; CHECK(message_len <= cap);
    memcpy(p, message, message_len); *got = (DWORD)message_len; return 1;
}
static int win_send(HANDLE h, uint16_t type, const void *p, size_t n) {
    (void)h; (void)type; (void)p; (void)n; return 1;
}
static void drop_in(HANDLE *p) { if (*p != INVALID_HANDLE_VALUE) closed++; *p = INVALID_HANDLE_VALUE; }
static int connect_pipe(HANDLE *p, SRWLOCK *lock, uint32_t *caps, int controller_channel) {
    (void)lock; (void)caps; CHECK(controller_channel); *p = (HANDLE)(uintptr_t)1; return 1;
}
static void hos_log(const char *fmt, ...) { (void)fmt; }
'''
READER_MAIN = r'''
int main(void) {
    uint8_t hello[8];
    broker_put32(hello, BROKER_VERSION);
    broker_put32(hello + 4, BROKER_PADS);
    BrokerFrame greeting = {.length = 8, .payload = hello};
    int dedicated = 0;
    CHECK(controller_greeting(&greeting, 1, 1, &dedicated) == BROKER_OK && dedicated);
    CHECK(controller_greeting(&greeting, 0, 1, &dedicated) == BROKER_E_POLICY);
    CHECK(controller_greeting(&greeting, 1, 0, &dedicated) == BROKER_E_POLICY);
    greeting.length = 4;
    CHECK(controller_greeting(&greeting, 1, 0, &dedicated) == BROKER_OK && !dedicated);
    BrokerPadSnapshot snapshot = {0};
    uint8_t payload[4 + sizeof snapshot + 1] = {0};
    snapshot.count = BROKER_PADS_MAX;
    for (unsigned i = 0; i < BROKER_PADS_MAX; i++) snapshot.pads[i].id = i + 1;
    CHECK(broker_pad_snapshot_valid(&snapshot, sizeof snapshot));
    memcpy(payload + 4, &snapshot, sizeof snapshot);
    message_len = broker_frame_put(message, sizeof message, BROKER_PADS | BROKER_REPLY, payload, sizeof payload - 1);
    hos_pad_broker_update();
    CHECK(latest.count == BROKER_PADS_MAX && latest.pads[7].id == 8);
    message_len = broker_frame_put(message, sizeof message, BROKER_PADS | BROKER_REPLY, payload, sizeof payload);
    hos_pad_broker_update();
    CHECK(closed == 1 && latest.count == 0);
    return 0;
}
'''

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=os.environ.get('CC') or shutil.which('clang') or 'cc')
    args = parser.parse_args()
    source = (ROOT / 'host/pad_broker_windows.c').read_text(encoding='utf-8')
    body = between(source, 'static BrokerPadSnapshot latest;', '\n#endif')
    # Prototypes are Windows-only in the public header, also provide them for this portable fixture.
    prototypes = 'int hos_broker_pad_exchange(const BrokerPadRequest *, BrokerPadSnapshot *);\n'
    with tempfile.TemporaryDirectory(prefix='pad-broker-state-') as tmp:
        c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check.exe'
        c.write_text(PRELUDE + prototypes + body + MAIN, encoding='utf-8')
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'host'), str(c), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True, env={k: v for k, v in os.environ.items() if k != "SDL_GAMECONTROLLER_IGNORE_DEVICES"})
        windows = (ROOT / 'host/broker_windows.c').read_text(encoding='utf-8')
        reader = between(windows, 'static int win_recv(', '\n/* =============================== the client')
        request = between(windows, 'static int request_in(', '\nstatic int request(')
        exchange = between(windows, 'int hos_broker_pad_exchange(', '\n/* path made whole')
        client = between(source, 'static BrokerPadSnapshot latest;', '\nint hos_pad_broker_list(')
        greeting = between(windows, "static int controller_greeting(", "\n/* ---- one client")
        c.write_text(READER_PRELUDE + reader + request + exchange + client + greeting + READER_MAIN, encoding='utf-8')
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'host'), str(c), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

if __name__ == '__main__':
    main()
