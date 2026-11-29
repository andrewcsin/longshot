"""Game-free checks of the confined game's side of the builder's controllers (host/pad_remote.c; its Windows connection host/broker_windows.c).

The server is the builder's now (build_core::pads, SDL3 in the builder; its session, ownership, request bounds, motor
limits, hotplug and sensors are its Rust unit tests). This compiles the game's real client with a scripted exchange in
place of the pipe: the pads' list and open, ID bounds, input reads, motor commands capped and consumed once, a sensor's
enable rolled back when the builder could not, and a lost connection while a button and stick are held (neutral input).
It also compiles the real reply reader (request_in) against a message-mode pipe stub: an oversized snapshot drops the
connection.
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
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
/* (the builder's side, scripted: two pads, the first with both sensors; what each request asked is kept) */
static BrokerPadSnapshot shown;
static BrokerPadRequest asked;
static int exchange_ok = 1, enable_ok = 1, motor_commands;
int hos_broker_pad_exchange(const BrokerPadRequest *request, BrokerPadSnapshot *out);
'''
MAIN = r'''
int hos_broker_pad_exchange(const BrokerPadRequest *request, BrokerPadSnapshot *out) {
    asked = *request;
    CHECK(broker_pad_request_valid(request));
    if (!exchange_ok) return 0;
    for (int i = 0; i < BROKER_PADS_MAX; i++) {
        const BrokerPadCommand *c = &request->pads[i];
        if (c->flags & 1) { CHECK(c->ms <= 1000 && c->low == 123 && c->high == 456); motor_commands++; }
        for (uint32_t j = 0; j < shown.count; j++) {
            BrokerPadState *p = &shown.pads[j];
            if (p->id != c->id) continue;
            for (int t = 0; t < 2; t++) {
                const uint32_t bit = 1u << t;
                if ((c->flags & (bit << 2)) && enable_ok) p->enabled = (p->enabled & ~bit) | (c->enabled & bit);
            }
            p->valid = p->enabled;
        }
    }
    *out = shown;
    return 1;
}
static void pads_of(int n) {
    memset(&shown, 0, sizeof shown);
    shown.count = (uint32_t)n;
    for (int i = 0; i < n; i++) {
        BrokerPadState *p = &shown.pads[i];
        p->id = (uint32_t)i + 1;
        p->buttons = i == 0 ? 1u : 0u;
        p->axes[0] = i == 0 ? 24000 : -16000;
        p->virtual_pad = i == 1;
        p->sensors = i == 0 ? 3u : 0u;
        for (int m = 0; m < 6; m++) p->motion[m] = (float)(m + 1);
        snprintf(p->name, sizeof p->name, "%s", i ? "second pad" : "first pad");
    }
}
int main(void) {
    BrokerPadSnapshot out;
    memset(&out, 0, sizeof out); out.count = 1; out.pads[0].id = 1;
    const size_t one_pad = offsetof(BrokerPadSnapshot, pads) + sizeof out.pads[0];
    CHECK(broker_pad_snapshot_valid(&out, one_pad));
    CHECK(!broker_pad_snapshot_valid(&out, one_pad + 1));
    memset(out.pads[0].name, 'x', sizeof out.pads[0].name);
    CHECK(!broker_pad_snapshot_valid(&out, one_pad));
    BrokerPadRequest req = {0};
    req.version = 1;
    req.pads[0].flags = 2;   /* (trigger motors are not part of this protocol) */
    CHECK(!broker_pad_request_valid(&req));
    req.pads[0].id = 1; req.pads[0].flags = 1; req.pads[0].ms = 1001;
    CHECK(!broker_pad_request_valid(&req));
    req.pads[0].ms = 0; req.pads[0].low = 65536;
    CHECK(!broker_pad_request_valid(&req));
    req.pads[0].low = 0; req.pads[0].enabled = 4;
    CHECK(!broker_pad_request_valid(&req));

    pads_of(2);
    hos_pad_broker_update();
    CHECK(latest.count == 2);
    int32_t ids[8]; int args[8];
    CHECK(hos_pad_broker_list(ids, args, 8) == 2 && ids[0] != 0 && ids[0] != ids[1]);
    CHECK(!hos_pad_broker_virtual(ids[0]) && hos_pad_broker_virtual(ids[1]));
    void *a = hos_pad_broker_open(args[0]), *b = hos_pad_broker_open(args[1]);
    CHECK(a && b && a != b && !strcmp(((BrokerPadState *)a)->name, "first pad"));
    CHECK(hos_pad_broker_axis(a, 0) == 24000 && hos_pad_broker_axis(b, 0) == -16000);
    CHECK(hos_pad_broker_button(a, 0) && !hos_pad_broker_button(b, 0));
    CHECK(!hos_pad_broker_button(a, 32) && !hos_pad_broker_axis(a, -1) && !hos_pad_broker_axis(a, 6));
    hos_pad_broker_rumble(a, 123, 456, 9000);
    hos_pad_broker_update(); CHECK(motor_commands == 1);
    hos_pad_broker_update(); CHECK(motor_commands == 1);   /* (commands consumed once) */
    CHECK(!hos_pad_broker_has_sensor(b, 1) && !hos_pad_broker_sensor_enable(b, 1, 1));
    enable_ok = 0;
    CHECK(!hos_pad_broker_sensor_enable(a, 1, 1));
    /* (motion_poll rolls both sensors back when enabling either fails) */
    CHECK(hos_pad_broker_sensor_enable(a, 1, 0) && hos_pad_broker_sensor_enable(a, 2, 0));
    enable_ok = 1;
    CHECK(hos_pad_broker_sensor_enable(a, 1, 1) && hos_pad_broker_sensor_enable(a, 2, 1));
    float data[3];
    CHECK(hos_pad_broker_sensor(a, 2, data, 3) && data[0] == 4.0f && data[2] == 6.0f);
    CHECK(!hos_pad_broker_sensor(a, 1, data, 4));
    CHECK(hos_pad_broker_sensor_enable(a, 1, 0));
    CHECK(!hos_pad_broker_sensor(a, 1, data, 3));
    /* a lost connection while a button and the stick are held: neutral input, the pads gone */
    exchange_ok = 0; hos_pad_broker_update();
    CHECK(!hos_pad_broker_connected(a) && !hos_pad_broker_button(a, 0) && !hos_pad_broker_axis(a, 0));
    CHECK(!hos_pad_broker_axis(b, 0));
    exchange_ok = 1; pads_of(2); hos_pad_broker_update();
    CHECK(!hos_pad_broker_connected(a) && !hos_pad_broker_axis(a, 0));
    hos_pad_broker_close(a); hos_pad_broker_close(b);
    a = hos_pad_broker_open(ids[0]);
    CHECK(a && hos_pad_broker_axis(a, 0) == 24000 && !((BrokerPadState *)a)->enabled);
    /* a pad unplugged: gone at the next snapshot */
    pads_of(1); shown.pads[0].id = 2; hos_pad_broker_update();
    CHECK(!hos_pad_broker_connected(a) && !hos_pad_broker_button(a, 0));
    hos_pad_broker_rumble(a, 123, 456, 10);
    hos_pad_broker_close(a);
    hos_pad_broker_update();
    for (int i = 0; i < BROKER_PADS_MAX; i++) CHECK(!asked.pads[i].flags);   /* (a closed pad's command dropped) */
    puts("ok: the client's pads, bounds, input, motors, sensor recovery, a lost connection and hotplug");
    return 0;
}
'''

# The Windows reply reader itself, with a message-mode pipe stub: the extra byte must not be clipped to sizeof(snapshot).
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
#define BROKER_WIN_PADS 1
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
static int connect_pipe_slot(int slot, HANDLE *p, SRWLOCK *lock, uint32_t *caps, int controller_channel) {
    (void)lock; (void)caps; CHECK(slot == BROKER_WIN_PADS && controller_channel); *p = (HANDLE)(uintptr_t)1; return 1;
}
static void hos_log(const char *fmt, ...) { (void)fmt; }
'''
READER_MAIN = r'''
int main(void) {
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
    windows = (ROOT / 'host/broker_windows.c').read_text(encoding='utf-8')
    remote = (ROOT / 'host/pad_remote.c').read_text(encoding='utf-8')
    body = between(remote, 'static BrokerPadSnapshot latest;', "\n/* (the end of the pads' client) */")
    with tempfile.TemporaryDirectory(prefix='pad-broker-state-') as tmp:
        c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check.exe'
        c.write_text(PRELUDE + body + MAIN, encoding='utf-8')
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'host'), str(c), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        reader = between(windows, 'static int win_recv(', '\nstatic HANDLE chan =')
        request = between(windows, 'static int request_in(', '\n/* The game end of slot')
        exchange = between(windows, 'int hos_broker_pad_exchange(', '\n/* path made whole')
        client = between(remote, 'static BrokerPadSnapshot latest;', '\nint hos_pad_broker_list(')
        c.write_text(READER_PRELUDE + reader + request + exchange + client + READER_MAIN, encoding='utf-8')
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'host'), str(c), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

if __name__ == '__main__':
    main()
