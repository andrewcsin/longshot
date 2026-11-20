"""The Discord status's host half: the transport (host/discord_rpc.c) and Discord's frame of an activity
(host/discord_activity.c). What the status says is system/discord's (modapi/system/discord: its tests, against the fake
game and the table of what the engine's own C said, run with the examples' by tests/test_modapi_schema.py); here is what
the host does with it, whatever the mod asks.

The frame: details and state left out under 2 bytes, each line cut to Discord's 128 bytes at a whole letter, a picture
that is neither an art asset's key nor an https:// link is "longshot", the JSON escaped (parsed here), no activity at all
for a cleared status. The options file's discord_text=, discord_image= and discord_image_text= lines, each known to be
there or not, its end of line off, a 0x1e a space, and discord_status= (the Insert menu's row) never one of them.

The transport, against a fake Discord: a Unix socket at $XDG_RUNTIME_DIR/discord-ipc-0 that answers the handshake with
a Ready frame and each frame with one, and records them. hos_discord_step is driven on a made-up clock:
  - the Insert menu's row off: no connection is ever tried, the mod never switched on (gate 5);
  - Discord not running: one try (discord-ipc-0..9) every 15 s and no more, the mod not switched on;
  - Discord running: the handshake names the application (discord_app_id= of the options file), the mod is switched on,
    and nothing is sent until it keeps an activity; then a change goes out within 15 s and never sooner than 15 s after
    the last, many changes in that time as one (the last), the same activity not again until the 60 s keep-alive; a
    cleared status as a frame with no activity; set() answers that Discord is connected;
  - Discord gone (its socket closed): the mod switched off at the next write, a try again 15 s later;
  - the row turned off while connected: the connection closed and the mod switched off.
The source is checked for the transport choosing no text, and for Safe start (HOS_NO_MODS=1, host/mods.c) keeping the
Discord status's mod alone (tests/test_modrt.py check_presence runs that scan).

    python -I -B tests/test_discord_activity.py [--cc gcc]
"""
import argparse
import json
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"

HARNESS = r"""
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "discord_activity.h"
#include "discord_rpc.h"
#include "modapi/modrt.h"

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); failures++; } } while (0)

/* ---- the host's functions discord_rpc.c calls ---- */
static int row_on = 1;
static char options_path[1024];
void hos_log(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    printf("LOG ");
    vprintf(fmt, a);
    printf("\n");
    va_end(a);
}
int rx_option(int id, int otherwise) { (void)id; (void)otherwise; return row_on; }
const char *hos_options_file(void) { return options_path; }
int hos_broker_running(void) { return 0; }
int hos_broker_discord_open(int index) { (void)index; return -1; }
static int mod_on, switches;
void modrt_presence_switch(int on) { mod_on = on, switches++; printf("SWITCH %d\n", on); }
static const ModRtPresence *host;
void modrt_presence_hook(const ModRtPresence *p) { host = p; }

/* ---- a fake Discord: discord-ipc-0, the handshake answered, each frame recorded and answered ---- */
static char sock_path[1024];
static int listener = -1;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static char frames[64][6000];
static int nframes, handshakes, client = -1;
static char hello[256];

static int read_all(int fd, void *d, size_t n) {
    char *c = d;
    while (n) {
        const ssize_t r = recv(fd, c, n, 0);
        if (r <= 0) return 0;
        c += r, n -= (size_t)r;
    }
    return 1;
}
static void answer(int fd, unsigned op, const char *json) {
    unsigned char head[8];
    const unsigned n = (unsigned)strlen(json);
    for (int i = 0; i < 4; i++) head[i] = (unsigned char)(op >> (8 * i)), head[4 + i] = (unsigned char)(n >> (8 * i));
    send(fd, head, 8, MSG_NOSIGNAL);
    send(fd, json, n, MSG_NOSIGNAL);
}
static void *peer(void *arg) {
    const int l = (int)(intptr_t)arg;
    for (;;) {
        const int fd = accept(l, NULL, NULL);
        if (fd < 0) return NULL;
        pthread_mutex_lock(&mu);
        client = fd;
        pthread_mutex_unlock(&mu);
        for (;;) {
            unsigned char head[8];
            if (!read_all(fd, head, 8)) break;
            const unsigned op = head[0] | head[1] << 8 | head[2] << 16 | (unsigned)head[3] << 24;
            const unsigned n = head[4] | head[5] << 8 | head[6] << 16 | (unsigned)head[7] << 24;
            char body[8192];
            if (n >= sizeof body || !read_all(fd, body, n)) break;
            body[n] = 0;
            pthread_mutex_lock(&mu);
            if (op == 0) handshakes++, snprintf(hello, sizeof hello, "%.*s", (int)sizeof hello - 1, body);
            else if (nframes < 64) snprintf(frames[nframes++], sizeof frames[0], "%.*s", (int)sizeof frames[0] - 1, body);
            pthread_mutex_unlock(&mu);
            answer(fd, 1, op == 0 ? "{\"cmd\":\"DISPATCH\",\"evt\":\"READY\"}" : "{\"cmd\":\"SET_ACTIVITY\",\"evt\":null}");
        }
        close(fd);
    }
}
static void discord_starts(void) {
    listener = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%.*s", (int)sizeof a.sun_path - 1, sock_path);
    unlink(sock_path);
    CHECK(!bind(listener, (struct sockaddr *)&a, sizeof a) && !listen(listener, 4));
    pthread_t t;
    pthread_create(&t, NULL, peer, (void *)(intptr_t)listener);
    pthread_detach(t);
}
static void discord_quits(void) {   /* (its socket gone, the connection closed) */
    pthread_mutex_lock(&mu);
    if (client >= 0) shutdown(client, SHUT_RDWR);
    pthread_mutex_unlock(&mu);
    shutdown(listener, SHUT_RDWR);
    close(listener);
    unlink(sock_path);
    usleep(50000);
}
static int frame_count(void) {
    pthread_mutex_lock(&mu);
    const int n = nframes;
    pthread_mutex_unlock(&mu);
    return n;
}

static uint64_t clock_ms = 1000000;
static void run_for(uint64_t ms) {   /* (steps every 500 ms of the made-up clock, as the thread makes them) */
    for (uint64_t t = 0; t < ms; t += 500) {
        hos_discord_step(clock_ms);
        clock_ms += 500;
        usleep(2000);   /* (the fake Discord's thread takes the frame) */
    }
}
static DiscordActivity act(const char *details) {
    DiscordActivity a;
    memset(&a, 0, sizeof a);
    snprintf(a.details, sizeof a.details, "%s", details);
    snprintf(a.state, sizeof a.state, "two");
    snprintf(a.large_image, sizeof a.large_image, "longshot");
    a.has_start = 1, a.start = 1700000000;
    return a;
}

static void frame_checks(void) {
    char out[6000];
    DiscordActivity a = act("Kakariko Village - Adult");
    snprintf(a.large_text, sizeof a.large_text, "Longshot v3.0.0 RC7");
    printf("JSON play %s\n", discord_activity_json(&a, 7, 42, out, sizeof out) ? out : "-");
    a = act("\"quoted\" \\ back\tslash");
    a.state[0] = 'x', a.state[1] = 0;   /* (under 2: left out) */
    snprintf(a.large_image, sizeof a.large_image, "https://example.org/pic.png");
    printf("JSON custom %s\n", discord_activity_json(&a, 9, 42, out, sizeof out) ? out : "-");
    a = act("");
    a.state[0] = 0, a.has_start = 0;
    snprintf(a.large_image, sizeof a.large_image, "not a key!");
    printf("JSON bare %s\n", discord_activity_json(&a, 10, 42, out, sizeof out) ? out : "-");
    CHECK(!discord_activity_json(&a, 10, 42, out, 40) && !out[0]);   /* (too small: nothing) */
    printf("JSON clear %s\n", discord_activity_json(NULL, 11, 42, out, sizeof out) ? out : "-");
    a = act("");
    for (int i = 0; i < 100; i++) strcat(a.details, "\xc3\xa9");
    snprintf(a.state, sizeof a.state, "x");
    for (int i = 0; i < 100; i++) strcat(a.state, "\xc3\xa9");
    snprintf(a.large_image, sizeof a.large_image, "%s", "abcdefghijklmnopqrstuvwxyz0123456");   /* (33: too long a key) */
    printf("JSON long %s\n", discord_activity_json(&a, 12, 42, out, sizeof out) ? out : "-");
    CHECK(discord_image_ok("longshot") && discord_image_ok("a-b_C9") && discord_image_ok("https://x.org/a.png"));
    CHECK(!discord_image_ok("") && !discord_image_ok("https://") && !discord_image_ok("https://a b") &&
          !discord_image_ok("https://a\"b") && !discord_image_ok("x y") && !discord_image_ok(NULL));

    DiscordLines l;
    memset(&l, 0, sizeof l);
    CHECK(discord_lines_line(&l, "discord_text={location}{break}x\r\n") && !strcmp(l.text, "{location}{break}x") && l.has_text);
    CHECK(!l.has_image && discord_lines_line(&l, "discord_image=\n") && !l.image[0] && l.has_image);
    CHECK(!discord_lines_line(&l, "discord_app_id=123\n") && !discord_lines_line(&l, "game_frame_rate_cap=2\n"));
    /* (the Insert menu's own row, Discord status on or off, is discord_status=1: never the text) */
    CHECK(!discord_lines_line(&l, "discord_status=1\n") && !discord_lines_line(&l, "discord_status=0\n") && !l.has_image_text);
    CHECK(!discord_lines_line(&l, " discord_text=y\n") && !strcmp(l.text, "{location}{break}x"));
    CHECK(discord_lines_line(&l, "discord_text=a\x1e" "b") && !strcmp(l.text, "a b"));   /* (no stray break) */
    char longline[700] = "discord_image_text=";
    for (int i = 0; i < 200; i++) strcat(longline, "\xc3\xa9");
    CHECK(discord_lines_line(&l, longline) && strlen(l.image_text) == 254 && l.has_image_text);   /* (a whole letter) */
}

int main(int argc, char **argv) {
    (void)argc;
    frame_checks();
    snprintf(options_path, sizeof options_path, "%s/longshot_options.ini", argv[1]);
    snprintf(sock_path, sizeof sock_path, "%s/discord-ipc-0", argv[1]);
    FILE *f = fopen(options_path, "w");
    fputs("discord_status=1\ndiscord_app_id=123456789\ndiscord_text={map}\n", f);
    fclose(f);
    hos_discord_hook();
    CHECK(host != NULL);

    /* the row off: nothing tried, ever (gate 5) */
    row_on = 0;
    run_for(60000);
    CHECK(hos_discord_connects() == 0 && !mod_on);
    printf("off: tries %d\n", hos_discord_connects());

    /* Discord not running: a try every 15 s, the mod not on */
    row_on = 1;
    run_for(30000);
    CHECK(hos_discord_connects() == 2 && !mod_on);
    printf("absent: tries %d in 30 s\n", hos_discord_connects());
    {   /* (the player's lines, for the mod's presence.options(); the start of the game) */
        DiscordLines l;
        long long started = 0;
        host->options(&l, &started);
        CHECK(l.has_text && !strcmp(l.text, "{map}") && !l.has_image && !l.has_image_text && started > 1600000000);
    }

    /* Discord starts: the next try connects, names the application, switches the mod on; nothing sent until it sets */
    discord_starts();
    run_for(15000);
    CHECK(mod_on && handshakes == 1 && strstr(hello, "\"client_id\":\"123456789\"") && frame_count() == 0);
    printf("connected: tries %d, handshake %s\n", hos_discord_connects(), hello);
    DiscordActivity a = act("one");
    CHECK(host->set(&a) == 1);   /* (connected) */
    run_for(1000);
    CHECK(frame_count() == 1 && strstr(frames[0], "\"details\":\"one\""));
    /* many changes in 15 s: one frame, the last, 15 s after the first */
    a = act("two");
    host->set(&a);
    run_for(5000);
    a = act("three");
    host->set(&a);
    a = act("four");
    host->set(&a);
    run_for(8000);
    CHECK(frame_count() == 1);
    run_for(3000);
    CHECK(frame_count() == 2 && strstr(frames[1], "\"details\":\"four\""));
    printf("rate: %d frames, the second %s\n", frame_count(), frames[1]);
    /* the same again: nothing until the keep-alive, 60 s after the last write */
    host->set(&a);
    run_for(50000);
    CHECK(frame_count() == 2);
    run_for(12000);
    CHECK(frame_count() == 3 && !strcmp(strstr(frames[2], "\"args\""), strstr(frames[1], "\"args\"")));
    /* cleared: a frame with no activity */
    host->clear();
    run_for(16000);
    CHECK(frame_count() == 4 && strstr(frames[3], "SET_ACTIVITY") && !strstr(frames[3], "\"activity\""));
    printf("cleared: %s\n", frames[3]);

    /* Discord quits: the mod switched off at the next write, and a try again 15 s later */
    a = act("five");
    host->set(&a);
    const int tries = hos_discord_connects();
    discord_quits();
    run_for(16000);
    CHECK(!mod_on && host->set(&a) == 0);
    run_for(16000);
    CHECK(hos_discord_connects() >= tries + 1 && !mod_on);
    printf("gone: mod %d, tries %d\n", mod_on, hos_discord_connects());

    /* back, then the row off while connected: closed, the mod off, no try since */
    discord_starts();
    run_for(16000);
    CHECK(mod_on && handshakes == 2);
    row_on = 0;
    run_for(1000);
    CHECK(!mod_on);
    const int now_tries = hos_discord_connects();
    run_for(60000);
    CHECK(hos_discord_connects() == now_tries);
    printf("row off: mod %d, tries %d\n", mod_on, hos_discord_connects());
    return failures ? 1 : 0;
}
"""


def check_source():
    rpc = (HOST / "discord_rpc.c").read_text(encoding="utf-8")
    for token, what in (("discord_activity_json(", "Discord's frame, by discord_activity.c"),
                        ("now >= t.sent_at + RETRY_MS", "a change sent within 15 s, not more often"),
                        ("modrt_presence_switch(on)", "the mod switched by the transport"),
                        ("modrt_presence_hook(&host)", "longshot/presence's host"),
                        ("if (!rx_option(HOS_OPT_DISCORD, 1)) {", "the Insert menu's row, read before any connection")):
        if token not in rpc:
            raise SystemExit(f"host/discord_rpc.c: {what} is gone ({token})")
    row = rpc.index("if (!rx_option(HOS_OPT_DISCORD, 1)) {")
    if rpc.index("t.ipc = connect_client(t.app_id);") < row:
        raise SystemExit("host/discord_rpc.c: a connection is tried before the Insert menu's row is read")
    activity = (HOST / "discord_activity.c").read_text(encoding="utf-8")
    for text in ("{location|", "Kakariko", "hos_oot_", "\"Child\"", "\"Adult\"", "hearts_text"):
        if text in rpc or text in activity:
            raise SystemExit(f"host: the engine chooses the status's text again ({text!r}): that is system/discord's")
    mods = (HOST / "mods.c").read_text(encoding="utf-8")
    safe = mods[mods.index('if (no_mods && no_mods[0] && strcmp(no_mods, "0")) {'):]
    safe = safe[:safe.index("\n    }\n")]
    if "modrt_system_scan_presence(safe_dir, system_add);" not in safe or "systems_only();" not in safe or "find_mods(" in safe:
        raise SystemExit("host/mods.c: Safe start (HOS_NO_MODS) does not keep the Discord status's mod alone")
    for gone in ("oot_area_names.c", "oot_area_names.h"):
        if (HOST / gone).exists():
            raise SystemExit(f"host/{gone}: the places' names are system/discord's (modapi/system/discord/src/status.ts)")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    check_source()
    if os.name == "nt":
        print("PASS: the source only (the harness's fake Discord is a Unix socket; Windows' pipe is the same code past "
              "ipc_connect)")
        return
    with tempfile.TemporaryDirectory(prefix="discord-") as tmp:
        root = Path(tmp).resolve()
        src, exe = root / "discord_test.c", root / "discord_test"
        src.write_text(HARNESS, encoding="utf-8")
        build = subprocess.run([a.cc, "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror", "-D_GNU_SOURCE",
                                "-I", str(HOST / "posix"), "-I", str(HOST), "-I", str(ROOT / "gpu" / "vk"), str(src),
                                str(HOST / "discord_activity.c"), str(HOST / "discord_rpc.c"), "-lpthread", "-o", str(exe)])
        if build.returncode:
            raise SystemExit("the host did not compile: see the compiler's output above")
        env = {k: v for k, v in os.environ.items() if k not in ("HOS_DISCORD_APP_ID",)}
        run = subprocess.run([str(exe), str(root)], capture_output=True, text=True, encoding="utf-8", timeout=300,
                             env={**env, "XDG_RUNTIME_DIR": str(root)})
        print(run.stderr, end="")
        if run.returncode:
            print(run.stdout[-3000:])
            raise SystemExit("the Discord transport check failed")
    js = {}
    for line in run.stdout.splitlines():
        if line.startswith("JSON "):
            _, name, body = line.split(" ", 2)
            try:
                js[name] = json.loads(body)
            except ValueError as e:
                raise SystemExit(f"the {name} frame is not JSON ({e}): {body}")
    act = {k: v["args"].get("activity") for k, v in js.items()}
    stamp = {"start": 1700000000}
    want = {
        "play": {"details": "Kakariko Village - Adult", "state": "two", "timestamps": stamp,
                 "assets": {"large_image": "longshot", "large_text": "Longshot v3.0.0 RC7"}},
        "custom": {"details": "\"quoted\" \\ back\tslash", "timestamps": stamp,
                   "assets": {"large_image": "https://example.org/pic.png"}},
        "bare": {"assets": {"large_image": "longshot"}},
        "clear": None,
        "long": {"details": "é" * 64, "state": "x" + "é" * 63, "timestamps": stamp, "assets": {"large_image": "longshot"}},
    }
    for name, expect in want.items():
        if act.get(name, "missing") != expect:
            raise SystemExit(f"the {name} frame: {act.get(name)!r}, not {expect!r}")
    if js["clear"]["args"] != {"pid": 42} or js["play"]["cmd"] != "SET_ACTIVITY" or js["play"]["nonce"] != "7":
        raise SystemExit("the frame's command, pid, nonce or cleared args are wrong")
    print("\n".join(l for l in run.stdout.splitlines() if not l.startswith(("JSON ", "LOG ", "SWITCH "))))
    print("PASS: the Discord status's transport tries nothing with its row off, one connection in 15 s without Discord, "
          "starts and stops its mod, writes a change within 15 s and no sooner, and Discord's frame keeps Discord's rules")


if __name__ == "__main__":
    main()
