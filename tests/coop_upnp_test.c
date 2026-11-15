/* Author-written fixture for host/coop_upnp.c (compiled and driven by tests/test_coop_upnp.py): its pure parts fed a router's bytes
   (hex on stdin), and the mapper stepped on a clock the driver sets, against the driver's fake IGD on loopback. No game, no real router.

       coop_upnp_test SSDP_PORT MAP_PORT [multicast]      SSDP_PORT: where the search is sent, on 127.0.0.1; 0 with the pure parts

   One command a line on stdin, answered by the lines it prints and then DONE:
       url TEXT | location HEX | reply EOF HEX | service IP PORT BASEPATH HEX | text NAME HEX | fault HEX | ipv4 TEXT
       new | step NOW_MS | release NOW_MS | finish BUDGET_MS | free | state
   Every log line of the mapper is printed as LOG <line>. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "coop_upnp.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void hos_log(const char *fmt, ...) {
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    printf("LOG %s\n", text);
}

/* (the rule of coop_portmap.c's pm_public, for the cases a test makes: private, shared and unset addresses) */
static int is_public(const uint8_t ip[4]) {
    return ip[0] && ip[0] != 10 && ip[0] != 127 && !(ip[0] == 100 && (ip[1] & 0xc0) == 64) && !(ip[0] == 172 && (ip[1] & 0xf0) == 16) &&
           !(ip[0] == 192 && ip[1] == 168) && !(ip[0] == 169 && ip[1] == 254);
}

static size_t unhex(const char *text, char *out, size_t cap) {
    size_t n = 0;
    while (text[0] && text[1] && text[0] != '\n' && n < cap) {
        unsigned v;
        if (sscanf(text, "%2x", &v) != 1) break;
        out[n++] = (char)v;
        text += 2;
    }
    return n;
}
static void hex(const char *p, size_t n) {
    for (size_t i = 0; i < n; i++) printf("%02x", (unsigned char)p[i]);
}

static char line[400000], buffer[200000];

static void state(CoopUpnp *u, uint64_t elapsed_us) {
    uint8_t ip[4] = {0};
    uint16_t port = 0;
    uint32_t lease = 0;
    int code = 0;
    uint8_t fail_ip[4] = {0};
    const unsigned gen = coop_upnp_mapping(u, ip, &port, &lease);
    const int reason = coop_upnp_failure(u, &code, fail_ip);
    printf("STATE %d GEN %u EXT %u.%u.%u.%u:%u LEASE %u FAIL %d %d %u.%u.%u.%u DONE %d REMOVED %d ELAPSED_US %llu\n", coop_upnp_state(u), gen,
           ip[0], ip[1], ip[2], ip[3], (unsigned)port, (unsigned)lease, reason, code, fail_ip[0], fail_ip[1], fail_ip[2], fail_ip[3],
           coop_upnp_done(u), coop_upnp_removed(u), (unsigned long long)elapsed_us);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    const unsigned ssdp = (unsigned)atoi(argv[1]), map = (unsigned)atoi(argv[2]);
    const int multicast = argc > 3 && !strcmp(argv[3], "multicast");
    CoopUpnp *u = NULL;
    while (fgets(line, sizeof line, stdin)) {
        char *arg = strchr(line, ' ');
        if (arg) *arg++ = 0;
        else arg = line + strlen(line);
        char *eol = strchr(arg, '\n');
        if (eol) *eol = 0;
        char *cmd = line;
        if ((eol = strchr(cmd, '\n'))) *eol = 0;
        unsigned long long now = 0;
        if (!strcmp(cmd, "url")) {
            uint8_t ip[4];
            uint16_t port;
            char path[256];
            if (coop_upnp_url(arg, ip, &port, path, sizeof path)) printf("URL %u.%u.%u.%u %u %s\n", ip[0], ip[1], ip[2], ip[3], (unsigned)port, path);
            else printf("URL bad\n");
        } else if (!strcmp(cmd, "ipv4")) {
            uint8_t ip[4];
            if (coop_upnp_ipv4(arg, ip)) printf("IPV4 %u.%u.%u.%u\n", ip[0], ip[1], ip[2], ip[3]);
            else printf("IPV4 bad\n");
        } else if (!strcmp(cmd, "location")) {
            const size_t n = unhex(arg, buffer, sizeof buffer);
            char out[256];
            if (coop_upnp_ssdp_location(buffer, n, out, sizeof out)) printf("LOCATION %s\n", out);
            else printf("LOCATION none\n");
        } else if (!strcmp(cmd, "reply")) {
            const int eof = atoi(arg);
            const char *h = strchr(arg, ' ');
            const size_t n = h ? unhex(h + 1, buffer, sizeof buffer) : 0;
            int status = 0;
            size_t at = 0, len = 0;
            const int r = coop_upnp_reply(buffer, n, eof, &status, &at, &len);
            printf("REPLY %d %d ", r, r > 0 ? status : 0);
            if (r > 0) hex(buffer + at, len);
            printf("\n");
        } else if (!strcmp(cmd, "service")) {
            unsigned a[4], port;
            char path[256], *rest;
            int used = 0;
            if (sscanf(arg, "%u.%u.%u.%u %u %255s %n", &a[0], &a[1], &a[2], &a[3], &port, path, &used) < 6 || !used) {
                printf("SERVICE usage\n");
            } else {
                rest = arg + used;
                const uint8_t gw[4] = {(uint8_t)a[0], (uint8_t)a[1], (uint8_t)a[2], (uint8_t)a[3]};
                const size_t n = unhex(rest, buffer, sizeof buffer);
                CoopUpnpService s;
                if (coop_upnp_find_service(buffer, n, gw, (uint16_t)port, path, &s))
                    printf("SERVICE %d %u.%u.%u.%u %u %s %s\n", s.rank, s.ip[0], s.ip[1], s.ip[2], s.ip[3], (unsigned)s.port, s.path, s.type);
                else printf("SERVICE none\n");
            }
        } else if (!strcmp(cmd, "text")) {
            char name[64];
            int used = 0;
            if (sscanf(arg, "%63s %n", name, &used) < 1 || !used) {
                printf("TEXT usage\n");
            } else {
                const size_t n = unhex(arg + used, buffer, sizeof buffer);
                char out[128];
                const int r = coop_upnp_xml_text(buffer, n, name, out, sizeof out);
                if (r < 0) printf("TEXT none\n");
                else printf("TEXT %d %s\n", r, out);
            }
        } else if (!strcmp(cmd, "fault")) {
            const size_t n = unhex(arg, buffer, sizeof buffer);
            printf("FAULT %d\n", coop_upnp_fault(buffer, n));
        } else if (!strcmp(cmd, "new")) {
            CoopUpnpConfig config;
            memset(&config, 0, sizeof config);
            config.gateway.ip[10] = config.gateway.ip[11] = 0xff;
            config.gateway.ip[12] = 127, config.gateway.ip[15] = 1;
            config.gateway.port = (uint16_t)ssdp;
            config.port = (uint16_t)map;
            config.multicast = multicast;
            config.is_public = is_public;
            config.who = "hosting";
            u = coop_upnp_new(&config);
            printf("NEW %d\n", u != NULL);
        } else if (!strcmp(cmd, "step") && sscanf(arg, "%llu", &now) == 1 && u) {
            const uint64_t began = coop_now_ns();
            coop_upnp_step(u, now);
            state(u, (coop_now_ns() - began) / 1000);
        } else if (!strcmp(cmd, "release") && sscanf(arg, "%llu", &now) == 1 && u) {
            coop_upnp_release(u, now);
            state(u, 0);
        } else if (!strcmp(cmd, "finish") && sscanf(arg, "%llu", &now) == 1 && u) {
            const uint64_t began = coop_now_ns();
            coop_upnp_finish(u, (uint32_t)now);
            state(u, (coop_now_ns() - began) / 1000);
        } else if (!strcmp(cmd, "state") && u) {
            state(u, 0);
        } else if (!strcmp(cmd, "free")) {
            coop_upnp_free(u);
            u = NULL;
        } else if (!strcmp(cmd, "quit")) {
            break;
        } else {
            printf("UNKNOWN %s\n", cmd);
        }
        printf("DONE\n");
    }
    coop_upnp_free(u);
    return 0;
}
