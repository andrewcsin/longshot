/* PCP MAP (RFC 6887) and NAT-PMP (RFC 6886), deliberately no SSDP/HTTP, third-party mapping or public service.
   One numeric default gateway, one UDP port, bounded datagrams and timers; no allocation in step/receive. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "coop_net.h"
#include "coop_portmap.h"
#include "../gpu/vk/compat/longshot_env.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void hos_log(const char *fmt, ...);
int hos_ini_option(const char *key, int otherwise);

enum { PM_NEW, PM_PCP, PM_ADDRESS, PM_PMP, PM_ACTIVE, PM_FAILED };
enum { PM_USE_PCP = 1, PM_USE_PMP = 2, PM_LEASE = 300 };
struct CoopPortmap {
    CoopUdp *socket;
    CoopAddr gateway, local, external;
    CoopLock lock; /* status only; all other fields belong to the relay thread */
    char status[96], test_gateway[64];
    uint8_t nonce[12];
    uint16_t port;
    unsigned stage, protocol, requested, attempts;
    uint64_t due, expires;
    int test_override;
};
static uint16_t pm_u16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] << 8 | p[1]); }
static uint32_t pm_u32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void pm_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void pm_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static int pm_v4(const uint8_t *ip) {
    static const uint8_t prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    return !memcmp(ip, prefix, sizeof prefix);
}
/* Not a reachability test. Refuse obvious non-public candidates, including RFC 6598 CGN space. */
static int pm_public(const uint8_t *ip) {
    if (!pm_v4(ip)) return 0;
    const uint8_t *a = ip + 12;
    return a[0] && a[0] != 10 && a[0] != 127 && a[0] < 224 &&
        !(a[0] == 100 && (a[1] & 0xc0) == 64) && !(a[0] == 169 && a[1] == 254) &&
        !(a[0] == 172 && (a[1] & 0xf0) == 16) && !(a[0] == 192 && a[1] == 168) &&
        !(a[0] == 192 && a[1] == 0 && (a[2] == 0 || a[2] == 2)) &&
        !(a[0] == 198 && (a[1] == 18 || a[1] == 19 || (a[1] == 51 && a[2] == 100))) &&
        !(a[0] == 203 && a[1] == 0 && a[2] == 113);
}
static void pm_status(CoopPortmap *p, const char *text) {
    coop_lock(&p->lock);
    int changed = strcmp(p->status, text) != 0;
    snprintf(p->status, sizeof p->status, "%s", text);
    coop_unlock(&p->lock);
    if (changed) hos_log("coop: %s", text);
}
void coop_portmap_status(CoopPortmap *p, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
    if (!p) return;
    coop_lock(&p->lock);
    snprintf(out, cap, "%s", p->status);
    coop_unlock(&p->lock);
}
CoopPortmap *coop_portmap_new(uint16_t port) {
    const char *on = getenv("HOS_COOP_PORTMAP");
    if (!(on ? !env_value_off(on) : hos_ini_option("coop_portmap", 0) != 0) || !port) return NULL;
    CoopPortmap *p = calloc(1, sizeof *p);
    if (!p) { hos_log("coop: hosting: cannot allocate the port mapper; use manual forwarding"); return NULL; }
    coop_lock_init(&p->lock);
    p->port = port;
    const char *test = getenv("HOS_COOP_PORTMAP_TEST_GATEWAY");
    p->test_override = test != NULL;
    if (test) snprintf(p->test_gateway, sizeof p->test_gateway, "%s", test);
    pm_status(p, "hosting: asking the local gateway for a UDP mapping");
    return p;
}
static void pm_fail(CoopPortmap *p, const char *why) {
    p->stage = PM_FAILED;
    pm_status(p, why);
}
static int pm_test_gateway(CoopPortmap *p) {
    /* A present but invalid test override must NEVER fall back to a real router. No DNS is consulted. */
    const char *s = p->test_gateway;
    if (strncmp(s, "127.0.0.1:", 10)) return 0;
    unsigned port = 0;
    s += 10;
    if (!*s) return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || port > 6553) return 0;
        port = port * 10 + (unsigned)(*s - '0');
    }
    if (!port || port > 65535) return 0;
    memset(&p->gateway, 0, sizeof p->gateway);
    p->gateway.ip[10] = p->gateway.ip[11] = 0xff;
    p->gateway.ip[12] = 127; p->gateway.ip[15] = 1;
    p->gateway.port = (uint16_t)port;
    return 1;
}
static int pm_send(CoopPortmap *p, unsigned protocol, uint32_t lifetime) {
    uint8_t bytes[60] = {0};
    size_t n;
    if (protocol == PM_USE_PCP) {
        bytes[0] = 2; bytes[1] = 1; /* MAP */
        pm_put32(bytes + 4, lifetime);
        memcpy(bytes + 8, p->local.ip, 16);
        memcpy(bytes + 24, p->nonce, 12);
        bytes[36] = 17; /* UDP only, never protocol/port wildcard */
        pm_put16(bytes + 40, p->port);
        pm_put16(bytes + 42, p->external.port ? p->external.port : p->port);
        memcpy(bytes + 44, p->external.ip, 16);
        n = 60;
    } else {
        bytes[1] = 1; /* NAT-PMP UDP */
        pm_put16(bytes + 4, p->port);
        pm_put16(bytes + 6, lifetime ? (p->external.port ? p->external.port : p->port) : 0);
        pm_put32(bytes + 8, lifetime);
        n = 12;
    }
    if (lifetime) p->requested |= protocol; /* A lost response may still leave a mapping: delete it on stop. */
    return coop_udp_send(p->socket, &p->gateway, bytes, n);
}
static void pm_begin(CoopPortmap *p, unsigned stage, uint64_t now) {
    p->stage = stage; p->attempts = 0; p->due = now;
}
static int pm_pcp_match(CoopPortmap *p, const uint8_t *b, size_t n) {
    return n == 60 && b[0] == 2 && b[1] == 129 && !memcmp(b + 24, p->nonce, 12) &&
        b[36] == 17 && pm_u16(b + 40) == p->port;
}
static int pm_pmp_match(CoopPortmap *p, const uint8_t *b, size_t n) {
    return n == 16 && b[0] == 0 && b[1] == 129 && pm_u16(b + 8) == p->port;
}
static void pm_mapped(CoopPortmap *p, unsigned protocol, uint32_t lifetime, uint64_t now) {
    if (!lifetime || !p->external.port || !pm_v4(p->external.ip)) {
        pm_fail(p, "hosting: gateway gave an unusable UDP mapping; use manual forwarding");
        pm_send(p, protocol, 0);
        return;
    }
    if (lifetime > PM_LEASE) {
        hos_log("coop: hosting: gateway granted %u seconds, above the %u-second limit; requesting removal",
                (unsigned)lifetime, PM_LEASE);
        pm_send(p, protocol, 0);
        pm_fail(p, "hosting: gateway refused a short lease; removal requested, see log");
        return;
    }
    p->protocol = protocol;
    p->stage = PM_ACTIVE;
    p->expires = now + (uint64_t)lifetime * 1000;
    /* PCP renewals are jittered in [1/2, 5/8]; NAT-PMP renews halfway. */
    p->due = now + (uint64_t)lifetime * (protocol == PM_USE_PCP ? 500 + p->nonce[0] * 125 / 255 : 500);
    p->attempts = 0;
    char address[64], status[96];
    coop_addr_str(&p->external, address, sizeof address);
    if (pm_public(p->external.ip))
        snprintf(status, sizeof status, "hosting: players on the internet can try %.40s", address);
    else
        snprintf(status, sizeof status, "hosting: %.21s is private/shared/non-public; internet forwarding will not work", address);
    pm_status(p, status);
    hos_log("coop: hosting: %s UDP mapping, lease %u seconds; renewed while hosting",
            protocol == PM_USE_PCP ? "PCP" : "NAT-PMP", (unsigned)lifetime);
}
static void pm_receive(CoopPortmap *p, const uint8_t *b, size_t n, uint64_t now) {
    if (p->stage == PM_PCP) {
        /* An old NAT-PMP gateway echoes the MAP opcode in its 8-byte unsupported-version reply. */
        if ((n == 8 && b[0] == 0 && b[1] == 129 && pm_u16(b + 2) == 1) ||
            (n == 24 && b[0] == 2 && b[1] == 129 && b[3] == 1)) {
            if (!p->protocol) p->requested &= ~PM_USE_PCP;
            pm_begin(p, PM_ADDRESS, now);
            return;
        }
        if (!pm_pcp_match(p, b, n)) return;
        if (b[3]) {
            if (b[3] == 1 || b[3] == 4) {
                if (!p->protocol) p->requested &= ~PM_USE_PCP;
                pm_begin(p, PM_ADDRESS, now);
                return;
            }
            hos_log("coop: hosting: PCP gateway refused the mapping (result %u)", (unsigned)b[3]);
            pm_fail(p, "hosting: gateway refused automatic mapping; use manual forwarding or a mesh VPN");
            return;
        }
        memcpy(p->external.ip, b + 44, 16);
        p->external.port = pm_u16(b + 42);
        pm_mapped(p, PM_USE_PCP, pm_u32(b + 4), now);
    } else if (p->stage == PM_ADDRESS) {
        if (n != 12 || b[0] != 0 || b[1] != 128) return;
        if (pm_u16(b + 2)) {
            hos_log("coop: hosting: NAT-PMP address request refused (result %u)", (unsigned)pm_u16(b + 2));
            pm_fail(p, "hosting: gateway refused automatic mapping; use manual forwarding or a mesh VPN");
            return;
        }
        memset(p->external.ip, 0, 16);
        p->external.ip[10] = p->external.ip[11] = 0xff;
        memcpy(p->external.ip + 12, b + 8, 4);
        pm_begin(p, PM_PMP, now);
    } else if (p->stage == PM_PMP) {
        if (!pm_pmp_match(p, b, n)) return;
        if (pm_u16(b + 2)) {
            hos_log("coop: hosting: NAT-PMP gateway refused the mapping (result %u)", (unsigned)pm_u16(b + 2));
            pm_fail(p, "hosting: gateway refused automatic mapping; use manual forwarding or a mesh VPN");
            return;
        }
        p->external.port = pm_u16(b + 10);
        pm_mapped(p, PM_USE_PMP, pm_u32(b + 12), now);
    }
}
void coop_portmap_step(CoopPortmap *p, uint64_t now) {
    if (!p || p->stage == PM_FAILED) return;
    if (p->stage == PM_NEW) {
        if (!(p->test_override ? pm_test_gateway(p) : coop_net_gateway(&p->gateway))) {
            pm_fail(p, p->test_override ? "hosting: invalid loopback test gateway; no mapping packets sent" :
                "hosting: no IPv4 default gateway found; use manual forwarding or a mesh VPN");
            return;
        }
        p->socket = coop_udp_open(0);
        if (!p->socket || !coop_udp_connect(p->socket, &p->gateway, &p->local) || !coop_random(p->nonce, 12)) {
            pm_fail(p, "hosting: cannot start the gateway mapper; use manual forwarding");
            return;
        }
        p->external.ip[10] = p->external.ip[11] = 0xff; /* IPv4 unspecified suggestion for PCP. */
        pm_begin(p, PM_PCP, now);
    }
    uint8_t bytes[60];
    CoopAddr from;
    for (unsigned i = 0; i < 8; i++) {
        int n = coop_udp_recv(p->socket, bytes, sizeof bytes, &from, 0);
        if (n <= 0) break;
        if (coop_addr_eq(&from, &p->gateway)) pm_receive(p, bytes, (size_t)n, now);
    }
    if (p->expires && now >= p->expires) {
        p->expires = 0;
        pm_status(p, "hosting: automatic mapping expired; internet address is no longer confirmed");
    }
    if (p->stage == PM_ACTIVE && now >= p->due)
        pm_begin(p, p->protocol == PM_USE_PCP ? PM_PCP : PM_ADDRESS, now);
    if (p->stage == PM_ACTIVE || p->stage == PM_FAILED || now < p->due) return;
    if (p->attempts == 3) {
        if (p->stage == PM_PCP && !p->protocol) {
            hos_log("coop: hosting: PCP did not answer; trying NAT-PMP on the same gateway");
            pm_begin(p, PM_ADDRESS, now);
        } else {
            pm_fail(p, "hosting: gateway mapping timed out; use manual forwarding or a mesh VPN");
            return;
        }
    }
    int sent;
    if (p->stage == PM_ADDRESS) {
        const uint8_t query[2] = {0, 0};
        sent = coop_udp_send(p->socket, &p->gateway, query, sizeof query);
    } else sent = pm_send(p, p->stage == PM_PCP ? PM_USE_PCP : PM_USE_PMP, PM_LEASE);
    if (!sent) { pm_fail(p, "hosting: gateway mapping send failed; use manual forwarding"); return; }
    uint64_t interval = p->stage == PM_PCP ? (3000u + p->nonce[1] * 600u / 255u) : 250u;
    if (p->protocol == PM_USE_PCP && interval < 4000) interval = 4000; /* RFC 6887 renewal minimum. */
    p->due = now + (interval << p->attempts++);
}
void coop_portmap_finish(CoopPortmap *p) {
    if (!p || !p->socket) return;
    unsigned pending = p->requested;
    if (pending & PM_USE_PCP) pm_send(p, PM_USE_PCP, 0);
    if (pending & PM_USE_PMP) pm_send(p, PM_USE_PMP, 0);
    uint64_t end = coop_now_ms() + 100;
    /* Keep shutdown bounded even while the gateway floods malformed replies. */
    for (unsigned i = 0; pending && i < 32; i++) {
        uint64_t now = coop_now_ms();
        if (now >= end) break;
        uint8_t bytes[60];
        CoopAddr from;
        int n = coop_udp_recv(p->socket, bytes, sizeof bytes, &from, (uint32_t)(end - now));
        if (n <= 0 || !coop_addr_eq(&from, &p->gateway)) continue;
        if (pm_pcp_match(p, bytes, (size_t)n) && !bytes[3] && !pm_u32(bytes + 4)) pending &= ~PM_USE_PCP;
        if (pm_pmp_match(p, bytes, (size_t)n) && !pm_u16(bytes + 2) && !pm_u32(bytes + 12) &&
            !pm_u16(bytes + 10)) pending &= ~PM_USE_PMP;
    }
    if (p->requested) hos_log("coop: hosting: UDP mapping removal %s", pending ?
        "requested; no confirmation, the gateway lease may remain until it expires" : "confirmed by the gateway");
    coop_udp_close(p->socket);
    p->socket = NULL;
}
void coop_portmap_free(CoopPortmap *p) {
    if (!p) return;
#ifndef _WIN32
    pthread_mutex_destroy(&p->lock.m);
#endif
    memset(p->nonce, 0, sizeof p->nonce);
    free(p);
}
