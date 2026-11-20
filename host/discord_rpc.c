/* (longshot) Discord Rich Presence's transport: "Playing Longshot" with the time played in the player's Discord status,
   through the local IPC of a Discord client running on this PC. What the status says under it is system/discord's
   (modapi/system/discord: the place Link is and his age over his hearts; the version on the title), a system mod that
   hands its activity over through longshot/presence (host/modapi/presence.c). This file owns the connection, its rate
   and the switch; nothing of the text is chosen here (host/discord_activity.c makes Discord's frame of the mod's).

   Nothing leaves the machine but the activity itself, and nothing at all happens while the Insert menu's "Discord status"
   row is off (on by default): no connection is tried, and the mod does not run. HOS_DISCORD=0: no thread either (the
   parity gates' runs).

   Discord shows the *application's* name above the status ("Playing <name>") and its art: the status needs a Discord
   application of its own (discord.com/developers/applications, named Longshot, its art uploaded under Rich Presence > Art
   Assets with the key longshot). Its Application ID goes into LONGSHOT_DISCORD_APP_ID_DEFAULT; longshot_options.ini's
   discord_app_id= or HOS_DISCORD_APP_ID override it. With no id the thread stays idle and says so once in the log.

   One host thread owns the connection (hos_discord_step every 500 ms). With the row on, it tries Discord's
   discord-ipc-0..9 every 15 s until one completes a handshake. Then it starts the mod (modrt_presence_switch: at the next
   frame), whose activity it writes within 15 s of each change and never more often (Discord takes a few a minute), and
   again every 60 s: that write is the keep-alive, and one that fails closes the connection, stops the mod (Discord is
   gone: the mod costs nothing until it is back) and tries again 15 s later. The row turned off closes the connection and
   stops the mod. Discord clears the status itself when the process ends and the pipe closes. Every answer is read and
   dropped: unread, they would fill the pipe and block the client.

   The protocol is Discord's documented IPC (discord-rpc's rpc_connection.h): a frame is <opcode u32 LE><length u32 LE><JSON>,
   Handshake 0, Frame 1, Close 2, Ping 3, Pong 4. The handshake {"v":1,"client_id":...} is answered by a Ready frame; a
   SET_ACTIVITY frame by a frame; a Ping is echoed as a Pong. */
#include "hos_paths.h"   /* (first: windows.h on Windows) */
#include "options_path.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include "broker.h"
#else
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "broker.h"
#endif

#include "../gpu/vk/vk_api.h"
#include "discord_activity.h"
#include "discord_rpc.h"
#include "modapi/modrt.h"

#define LONGSHOT_DISCORD_APP_ID_DEFAULT "1570559772111933578"   /* (the Longshot application's id, digits) */

void hos_log(const char *fmt, ...);
int rx_option(int id, int otherwise);

enum { OP_HANDSHAKE = 0, OP_FRAME = 1, OP_CLOSE = 2, OP_PING = 3, OP_PONG = 4 };
#define ANSWER_CAP 8192
#define FRAME_CAP 6000          /* (an activity's frame: four texts of 128 bytes, each at worst escaped six times over) */
#define RETRY_MS 15000          /* a connection tried again, and a change sent at most once in this */
#define KEEP_ALIVE_MS 60000     /* the last activity written again */
#define REREAD_MS 15000         /* the options file read again (an id or a text typed in while the game runs) */

/* ---- the local connection: a named pipe on Windows, a Unix socket elsewhere ---- */
#ifdef _WIN32
typedef HANDLE Ipc;
#define IPC_NONE INVALID_HANDLE_VALUE
static uint64_t now_ms(void) { return GetTickCount64(); }
static void sleep_ms(unsigned ms) { Sleep(ms); }
static Ipc ipc_connect(int i) {
    /* (in the process sandbox's AppContainer, which cannot open Discord's pipe: through the broker, a stream it relays to
       Discord, the handshake and SET_ACTIVITY only (host/broker_windows.c); -1 when no Discord client is on that pipe) */
    if (hos_broker_running()) {
        const int h = hos_broker_discord_open(i);
        return h > 0 ? (HANDLE)(intptr_t)h : INVALID_HANDLE_VALUE;
    }
    char name[48];
    snprintf(name, sizeof name, "\\\\.\\pipe\\discord-ipc-%d", i);
    /* (identification only: another program that made a pipe of this name cannot act as this one) */
    return CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                       NULL);
}
static void ipc_close(Ipc p) { CloseHandle(p); }
static int ipc_write(Ipc p, const void *d, size_t n) {
    DWORD done = 0;
    return WriteFile(p, d, (DWORD)n, &done, NULL) && done == n;
}
/* bytes read (0: none came before the deadline), -1 broken */
static int ipc_read(Ipc p, void *d, size_t n, uint64_t deadline) {
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(p, NULL, 0, NULL, &avail, NULL)) return -1;
        if (avail) {
            DWORD got = 0;
            if (!ReadFile(p, d, (DWORD)(n < avail ? n : avail), &got, NULL)) return -1;
            return (int)got;
        }
        if (now_ms() >= deadline) return 0;
        Sleep(10);
    }
}
static unsigned long process_id(void) { return GetCurrentProcessId(); }
#else
typedef int Ipc;
#define IPC_NONE (-1)
static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}
static void sleep_ms(unsigned ms) { usleep(ms * 1000u); }
static Ipc ipc_connect(int i) {
    /* (in the process sandbox, through the broker: a stream it relays to Discord, the handshake and SET_ACTIVITY only
       (host/broker.c). It answers -1 when no Discord client is on that socket, and then this one is not tried directly) */
    if (hos_broker_running()) return hos_broker_discord_open(i);
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir) dir = getenv("TMPDIR");
    if (!dir) dir = "/tmp";
    /* (Flatpak and Snap Discord put theirs one folder down) */
    const char *subs[] = {"", "app/com.discordapp.Discord/", "snap.discord/"};
    for (size_t s = 0; s < sizeof subs / sizeof *subs; s++) {
        struct sockaddr_un a;
        memset(&a, 0, sizeof a);
        a.sun_family = AF_UNIX;
        snprintf(a.sun_path, sizeof a.sun_path, "%s/%sdiscord-ipc-%d", dir, subs[s], i);
        const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return IPC_NONE;
        if (!connect(fd, (struct sockaddr *)&a, sizeof a)) return fd;
        close(fd);
    }
    return IPC_NONE;
}
static void ipc_close(Ipc p) { close(p); }
static int ipc_write(Ipc p, const void *d, size_t n) {
    const char *c = d;
    while (n) {
        const ssize_t w = send(p, c, n, MSG_NOSIGNAL);
        if (w <= 0) return 0;
        c += w, n -= (size_t)w;
    }
    return 1;
}
static int ipc_read(Ipc p, void *d, size_t n, uint64_t deadline) {
    const uint64_t t = now_ms();
    struct pollfd f = {p, POLLIN, 0};
    const int r = poll(&f, 1, deadline > t ? (int)(deadline - t) : 0);
    if (r < 0) return errno == EINTR ? 0 : -1;
    if (!r) return 0;
    const ssize_t got = recv(p, d, n, 0);
    return got > 0 ? (int)got : -1;
}
static unsigned long process_id(void) { return (unsigned long)getpid(); }
#endif

/* ---- the activity the mod keeps (longshot/presence: presence.c, on the main thread), read by this thread ---- */

static char slot_lock;
static struct {
    int kept;               /* the mod set one or cleared since it started (0: nothing to send yet) */
    int cleared;            /* it cleared it: the frame says no activity */
    DiscordActivity a;
} slot;
static int connected;       /* (__atomic) a Discord client answers now */
static void take(void) { while (__atomic_test_and_set(&slot_lock, __ATOMIC_ACQUIRE)) {} }
static void give(void) { __atomic_clear(&slot_lock, __ATOMIC_RELEASE); }

static int presence_set(const DiscordActivity *a) {
    take();
    memcpy(&slot.a, a, sizeof slot.a);
    slot.kept = 1, slot.cleared = 0;
    give();
    return __atomic_load_n(&connected, __ATOMIC_ACQUIRE);
}
static void presence_clear(void) {
    take();
    memset(&slot.a, 0, sizeof slot.a);
    slot.kept = 1, slot.cleared = 1;
    give();
}

/* ---- settings ---- */
static int valid_app_id(const char *s) {
    const size_t n = strlen(s);
    if (!n || n > 20) return 0;
    for (; *s; s++)
        if (*s < '0' || *s > '9') return 0;
    return 1;
}
/* the application id: HOS_DISCORD_APP_ID, then longshot_options.ini's discord_app_id=, then the default; and the status's
   texts, its discord_*= lines (host/discord_activity.c), kept for the mod's presence.options() */
static DiscordLines lines;
static long long game_started;   /* (Unix seconds, at the thread's start: the time played) */
static void read_settings(char *out, size_t cap) {
    snprintf(out, cap, "%s", LONGSHOT_DISCORD_APP_ID_DEFAULT);
    DiscordLines l;
    memset(&l, 0, sizeof l);
    FILE *f = fopen(hos_options_file(), "r");   /* (host/options_path.c) */
    if (f) {
        char line[600];
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, "discord_app_id=", 15)) {
                line[strcspn(line, "\r\n")] = 0;
                if (valid_app_id(line + 15)) snprintf(out, cap, "%s", line + 15);
            } else {
                discord_lines_line(&l, line);
            }
        }
        fclose(f);
    }
    take();
    lines = l;
    give();
    const char *e = getenv("HOS_DISCORD_APP_ID");
    if (e && valid_app_id(e)) snprintf(out, cap, "%s", e);
    if (*out && !valid_app_id(out)) *out = 0;
}
static void presence_options(DiscordLines *out, long long *started) {
    take();
    *out = lines;
    give();
    *started = game_started;
}

static const ModRtPresence host = {presence_set, presence_clear, presence_options};

/* ---- frames ---- */
static void le32(uint8_t *at, uint32_t v) { at[0] = (uint8_t)v, at[1] = (uint8_t)(v >> 8), at[2] = (uint8_t)(v >> 16), at[3] = (uint8_t)(v >> 24); }
static int write_frame(Ipc p, uint32_t op, const char *json) {
    uint8_t head[8];
    le32(head, op), le32(head + 4, (uint32_t)strlen(json));
    return ipc_write(p, head, sizeof head) && ipc_write(p, json, strlen(json));
}
/* 1 a whole frame (buf NUL-terminated, a longer payload cut), 0 the deadline passed, -1 broken */
static int read_one_frame(Ipc p, uint32_t *op, char *buf, size_t cap, uint64_t deadline) {
    uint8_t head[8];
    size_t got = 0;
    while (got < sizeof head) {
        const int n = ipc_read(p, head + got, sizeof head - got, deadline);
        if (n < 0) return -1;
        if (!n) return 0;
        got += (size_t)n;
    }
    *op = head[0] | head[1] << 8 | head[2] << 16 | (uint32_t)head[3] << 24;
    const uint32_t len = head[4] | head[5] << 8 | head[6] << 16 | (uint32_t)head[7] << 24;
    size_t taken = 0, kept = 0;
    while (taken < len) {
        char tmp[512];
        size_t want = len - taken;
        if (want > sizeof tmp) want = sizeof tmp;
        const int n = ipc_read(p, tmp, want, deadline);
        if (n < 0) return -1;
        if (!n) return 0;
        for (int i = 0; i < n && kept + 1 < cap; i++) buf[kept++] = tmp[i];
        taken += (size_t)n;
    }
    buf[kept] = 0;
    return 1;
}
/* the next frame that is not a Ping (echoed as a Pong); a Close counts as broken */
static int read_frame(Ipc p, uint32_t *op, char *buf, size_t cap, unsigned ms) {
    const uint64_t deadline = now_ms() + ms;
    for (;;) {
        const int r = read_one_frame(p, op, buf, cap, deadline);
        if (r != 1) return r;
        if (*op == OP_PING) {
            if (!write_frame(p, OP_PONG, buf)) return -1;
            continue;
        }
        return *op == OP_CLOSE ? -1 : 1;
    }
}
static int connects;   /* (the tries made: the tests' count, and the log's) */
static Ipc connect_client(const char *app_id) {
    connects++;
    for (int i = 0; i < 10; i++) {
        const Ipc p = ipc_connect(i);
        if (p == IPC_NONE) continue;
        char json[96], answer[ANSWER_CAP];
        snprintf(json, sizeof json, "{\"v\":1,\"client_id\":\"%s\"}", app_id);
        uint32_t op = 0;
        if (write_frame(p, OP_HANDSHAKE, json) && read_frame(p, &op, answer, sizeof answer, 2000) == 1 && op == OP_FRAME) return p;
        ipc_close(p);
    }
    return IPC_NONE;
}
/* the frame of what the mod keeps now (nonce 0: for telling a change); 0 when it has set nothing yet */
static int frame_now(unsigned nonce, char *json, size_t cap) {
    static DiscordActivity a;   /* (this thread's copy: 4 KiB, off the stack) */
    take();
    const int kept = slot.kept, cleared = slot.cleared;
    if (kept && !cleared) memcpy(&a, &slot.a, sizeof a);
    give();
    if (!kept) return 0;
    return discord_activity_json(cleared ? NULL : &a, nonce, process_id(), json, cap) != 0;
}
static int send_activity(Ipc p) {
    static unsigned nonce;
    char json[FRAME_CAP], answer[ANSWER_CAP];
    if (!frame_now(++nonce, json, sizeof json)) return 1;
    if (!write_frame(p, OP_FRAME, json)) return 0;
    {   /* (each new text once in the log: what the status says) */
        static char said_text[400];
        const char *d = strstr(json, "\"details\":\""), *st = strstr(json, "\"state\":\"");
        char text[400];
        snprintf(text, sizeof text, "%.*s / %.*s", d ? (int)strcspn(d + 11, "\"") : 1, d ? d + 11 : "-",
                 st ? (int)strcspn(st + 9, "\"") : 1, st ? st + 9 : "-");
        if (strcmp(text, said_text)) snprintf(said_text, sizeof said_text, "%s", text), hos_log("discord: the status: %s", text);
    }
    uint32_t op = 0;
    const int r = read_frame(p, &op, answer, sizeof answer, 2000);
    static int said;
    if (r == 1 && !said) {   /* (Discord's answer, once: an ERROR event says why it took no status) */
        said = 1;
        if (strstr(answer, "\"evt\":\"ERROR\"")) hos_log("discord: the status was refused: %.300s", answer);
        else hos_log("discord: status set");
    }
    return r >= 0;
}

/* ---- the presence thread's steps ---- */
static struct {
    int ready;              /* the settings read once */
    char app_id[24];
    Ipc ipc;
    uint64_t retry_at, send_at, sent_at, reread_at;
    char sent[FRAME_CAP];   /* (the frame last sent, with nonce 0) */
    int said_no_client, said_no_app, mod_on;
} t = {.ipc = IPC_NONE};

/* the mod switched (loader.c modrt_presence_switch: started at the next frame, or stopped), and what it kept with it */
static void mod_switch(int on) {
    if (t.mod_on == on) return;
    t.mod_on = on;
    take();
    memset(&slot, 0, sizeof slot);   /* (a started mod's first set is the next activity, never a stale one) */
    give();
    t.sent[0] = 0;
    modrt_presence_switch(on);
}
static void disconnect(void) {
    if (t.ipc != IPC_NONE) ipc_close(t.ipc), t.ipc = IPC_NONE;
    __atomic_store_n(&connected, 0, __ATOMIC_RELEASE);
}

void hos_discord_step(uint64_t now) {
    if (!t.ready) {
        t.ready = 1;
        read_settings(t.app_id, sizeof t.app_id);
        t.reread_at = now + REREAD_MS;
    }
    if (now >= t.reread_at) {   /* (an id typed into the options file while the game runs) */
        char was[24];
        memcpy(was, t.app_id, sizeof was);
        read_settings(t.app_id, sizeof t.app_id);
        if (strcmp(was, t.app_id)) {
            disconnect();
            t.retry_at = 0, t.said_no_app = 0;
        }
        t.reread_at = now + REREAD_MS;
    }
    if (!rx_option(HOS_OPT_DISCORD, 1)) {   /* the Insert menu's row, off: no connection, no mod (gate 5) */
        disconnect();
        mod_switch(0);
        return;
    }
    if (!t.app_id[0]) {
        if (!t.said_no_app)
            hos_log("discord: no application id: discord_app_id= in longshot_options.ini or HOS_DISCORD_APP_ID (the "
                    "Discord application named Longshot); the status stays off");
        t.said_no_app = 1;
        mod_switch(0);
        return;
    }
    if (t.ipc == IPC_NONE && now >= t.retry_at) {
        t.ipc = connect_client(t.app_id);
        if (t.ipc == IPC_NONE) {
            t.retry_at = now + RETRY_MS;
            if (!t.said_no_client) hos_log("discord: no Discord client is running; trying again every 15 s");
            t.said_no_client = 1;
            mod_switch(0);   /* (Discord is not there: the mod costs nothing until it is) */
        } else {
            hos_log("discord: connected (application %s)", t.app_id);
            __atomic_store_n(&connected, 1, __ATOMIC_RELEASE);
            t.send_at = 0, t.sent_at = 0, t.sent[0] = 0, t.said_no_client = 0;
            mod_switch(1);
        }
    }
    if (t.ipc == IPC_NONE) return;
    {   /* (what the mod keeps now: a change goes out within 15 s, and never sooner than 15 s after the last) */
        char now_json[FRAME_CAP];
        if (frame_now(0, now_json, sizeof now_json) && strcmp(now_json, t.sent) && now >= t.sent_at + RETRY_MS) t.send_at = 0;
    }
    if (now >= t.send_at) {
        char now_json[FRAME_CAP];
        if (!frame_now(0, now_json, sizeof now_json)) return;   /* (the mod has set nothing yet: nothing to say) */
        if (send_activity(t.ipc)) {
            snprintf(t.sent, sizeof t.sent, "%s", now_json);
            t.sent_at = now;
            t.send_at = now + KEEP_ALIVE_MS;
        } else {
            hos_log("discord: the connection broke; connecting again");
            disconnect();
            mod_switch(0);
            t.retry_at = now + RETRY_MS;
        }
    }
}

int hos_discord_connects(void) { return connects; }

static void presence_main(void) {
    for (;;) {
        hos_discord_step(now_ms());
        sleep_ms(500);
    }
}
#ifdef _WIN32
static DWORD WINAPI presence_thread(LPVOID arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    presence_main();
    return 0;
}
#else
static void *presence_thread(void *arg) {
    (void)arg;
    presence_main();
    return NULL;
}
#endif

int hos_discord_wanted(void) { return env_on_or("HOS_DISCORD", 1); }

void hos_discord_hook(void) {
    if (!game_started) game_started = (long long)time(NULL);
    modrt_presence_hook(&host);
}

/* hos_main.c, once the game starts (not for --prepare-shaders). HOS_DISCORD=0: no thread at all */
void hos_discord_start(void) {
    if (!hos_discord_wanted()) return;
    hos_discord_hook();
#ifdef _WIN32
    HANDLE th = CreateThread(NULL, 256u << 10, presence_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);
    else hos_log("discord: cannot start the presence thread");
#else
    pthread_t th;
    if (!pthread_create(&th, NULL, presence_thread, NULL)) pthread_detach(th);
    else hos_log("discord: cannot start the presence thread");
#endif
}
