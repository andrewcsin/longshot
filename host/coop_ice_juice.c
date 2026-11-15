// Co-op's ICE backend (coop_ice.h) on libjuice (third_party/libjuice, built as it is: nx2/build.py juice_jobs). One libjuice agent
// per pair of players, with these choices, each of which tests/test_libjuice_ice.py and tests/test_coop_direct.py exercise:
//
//   - JUICE_CONCURRENCY_MODE_MUX with the one port range co-op gives: all of a player's agents share one UDP socket and so one
//     local port, which is the address a router's mapping is made for (an agent asked for no range, port_count 0, has a socket
//     and a thread of its own). The agents tell each other apart by their ICE credentials, which are therefore our own,
//     random for every agent: 4 and 22 characters of A-Za-z0-9 (juice_set_local_ice_attributes), sent to the other player in
//     the CANDIDATES message, so no SDP text is ever exchanged.
//   - The role is chosen by who describes first: the controlling agent (the lower member's) asks for its local description
//     before anything, the controlled agent is given the controlling side's credentials before it is asked.
//   - Candidates are fields in the message (coop_proto.h CoopCand) and become libjuice's candidate lines only here, after the
//     path layer has checked them; only UDP host and server-reflexive candidates of the one component pass either way.
//   - The STUN server is a numeric address the path layer was given (never a name), TURN is not used: the relay is the fallback.
//   - libjuice calls the sink on its own thread; the sink only queues. juice_destroy returns when no callback can run any more.
//   - Nothing of libjuice's logging reaches the game: it is switched off (an address could be in it).
#include "coop_ice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_net.h"
#include "juice/juice.h"

struct CoopIce {
    juice_agent_t *agent;
    CoopIceSink sink;
    uint32_t tag;
    unsigned foundation;        // the next candidate line's (the session's thread)
    int up_told;                // the state callbacks only: UP was reported
};

static void on_candidate(juice_agent_t *agent, const char *sdp, void *user) {
    (void)agent;
    CoopIce *ice = user;
    CoopCand c;
    unsigned component, priority, port;
    char transport[16], ip[JUICE_MAX_ADDRESS_STRING_LEN], type[16];
    const char *p = strstr(sdp, "candidate:");
    if (!p || sscanf(p + 10, "%*s %u %15s %u %63s %u typ %15s", &component, transport, &priority, ip, &port, type) != 6) return;
    if (component != 1 || port < 1 || port > 65535 || (strcmp(transport, "UDP") && strcmp(transport, "udp"))) return;
    memset(&c, 0, sizeof c);
    if (!strcmp(type, "host")) c.type = COOP_CAND_HOST;
    else if (!strcmp(type, "srflx")) c.type = COOP_CAND_SRFLX;
    else return;   // (peer-reflexive and relayed candidates are not offered)
    CoopAddr a;
    if (!coop_net_resolve(ip, (uint16_t)port, &a)) return;   // (a numeric address: no lookup happens)
    int mapped = a.ip[10] == 0xff && a.ip[11] == 0xff;
    for (int i = 0; i < 10; i++) mapped &= a.ip[i] == 0;
    c.family = mapped ? 4 : 6;
    if (mapped) memcpy(c.ip, a.ip + 12, 4);
    else memcpy(c.ip, a.ip, 16);
    c.port = (uint16_t)port, c.priority = priority;
    ice->sink.candidate(ice->sink.user, ice->tag, &c);
}

static void on_done(juice_agent_t *agent, void *user) {
    (void)agent;
    CoopIce *ice = user;
    ice->sink.gathering_done(ice->sink.user, ice->tag);
}

static void on_state(juice_agent_t *agent, juice_state_t state, void *user) {
    (void)agent;
    CoopIce *ice = user;
    if (state == JUICE_STATE_CONNECTING) {
        ice->sink.state(ice->sink.user, ice->tag, COOP_ICE_CHECKING);
    } else if ((state == JUICE_STATE_CONNECTED || state == JUICE_STATE_COMPLETED) && !ice->up_told) {
        ice->up_told = 1;
        ice->sink.state(ice->sink.user, ice->tag, COOP_ICE_UP);
    } else if (state == JUICE_STATE_FAILED) {
        ice->sink.state(ice->sink.user, ice->tag, COOP_ICE_FAILED);
    }
}

static void on_recv(juice_agent_t *agent, const char *data, size_t size, void *user) {
    (void)agent;
    CoopIce *ice = user;
    ice->sink.data(ice->sink.user, ice->tag, (const uint8_t *)data, size);
}

// 4 and 22 characters from the 62 of A-Za-z0-9 (what libjuice takes: at least that many of A-Za-z0-9+/); 1 when random bytes came
static int make_credentials(char ufrag[8], char pwd[32]) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    uint8_t r[COOP_PATH_UFRAG + COOP_PATH_PWD];
    if (!coop_random(r, sizeof r)) return 0;
    for (int i = 0; i < COOP_PATH_UFRAG; i++) ufrag[i] = alphabet[r[i] % 62];
    ufrag[COOP_PATH_UFRAG] = 0;
    for (int i = 0; i < COOP_PATH_PWD; i++) pwd[i] = alphabet[r[COOP_PATH_UFRAG + i] % 62];
    pwd[COOP_PATH_PWD] = 0;
    return 1;
}

static int set_remote_credentials(CoopIce *ice, const char *ufrag, const char *pwd) {
    char sdp[96];
    snprintf(sdp, sizeof sdp, "a=ice-ufrag:%s\r\na=ice-pwd:%s\r\n", ufrag, pwd);
    return juice_set_remote_description(ice->agent, sdp) == JUICE_ERR_SUCCESS;
}

static void quiet_log(void *arg) {
    (void)arg;
    juice_set_log_level(JUICE_LOG_LEVEL_NONE);
}

static CoopIce *j_open(const CoopIceCfg *cfg, const CoopIceSink *sink, uint32_t tag, int controlling, const char *remote_ufrag,
                       const char *remote_pwd, char ufrag[8], char pwd[32]) {
    static CoopOnce once = COOP_ONCE_INIT;
    coop_once(&once, quiet_log, NULL);
    if (!make_credentials(ufrag, pwd) || (!controlling && (!remote_ufrag || !remote_pwd))) return NULL;
    CoopIce *ice = calloc(1, sizeof *ice);
    if (!ice) return NULL;
    ice->sink = *sink, ice->tag = tag, ice->foundation = 1;
    juice_config_t c;
    memset(&c, 0, sizeof c);
    c.concurrency_mode = JUICE_CONCURRENCY_MODE_MUX;
    c.stun_server_host = cfg->stun_host[0] ? cfg->stun_host : NULL;
    c.stun_server_port = cfg->stun_port;
    if (cfg->port_count) {
        c.local_port_range_begin = cfg->port_first;
        c.local_port_range_end = (uint16_t)(cfg->port_first + cfg->port_count - 1);
    }
    c.cb_state_changed = on_state, c.cb_candidate = on_candidate, c.cb_gathering_done = on_done, c.cb_recv = on_recv;
    c.user_ptr = ice;
    ice->agent = juice_create(&c);
    if (!ice->agent) {
        free(ice);
        return NULL;
    }
    int ok = juice_set_local_ice_attributes(ice->agent, ufrag, pwd) == JUICE_ERR_SUCCESS;
    if (ok && controlling) {   // the one that describes first is the controlling side
        char description[JUICE_MAX_SDP_STRING_LEN];
        ok = juice_get_local_description(ice->agent, description, sizeof description) == JUICE_ERR_SUCCESS;
    } else if (ok) {           // the credentials of the controlling side given first make this one the controlled side
        ok = set_remote_credentials(ice, remote_ufrag, remote_pwd);
    }
    if (!ok) {
        juice_destroy(ice->agent);
        free(ice);
        return NULL;
    }
    return ice;
}

static int j_gather(CoopIce *ice) { return juice_gather_candidates(ice->agent) == JUICE_ERR_SUCCESS; }

static int j_set_remote(CoopIce *ice, const char *ufrag, const char *pwd) { return set_remote_credentials(ice, ufrag, pwd); }

static int j_add_remote(CoopIce *ice, const CoopCand *c) {
    CoopAddr a;
    memset(&a, 0, sizeof a);
    if (c->family == 4) {
        a.ip[10] = a.ip[11] = 0xff;
        memcpy(a.ip + 12, c->ip, 4);
    } else if (c->family == 6) {
        memcpy(a.ip, c->ip, 16);
    } else {
        return 0;
    }
    char host[JUICE_MAX_ADDRESS_STRING_LEN], line[JUICE_MAX_CANDIDATE_SDP_STRING_LEN];
    coop_addr_host(&a, host, sizeof host);
    snprintf(line, sizeof line, "a=candidate:%u 1 UDP %u %s %u typ %s", ice->foundation++, (unsigned)c->priority, host, (unsigned)c->port,
             c->type == COOP_CAND_SRFLX ? "srflx" : "host");
    return juice_add_remote_candidate(ice->agent, line) == JUICE_ERR_SUCCESS;
}

static int j_send(CoopIce *ice, const void *bytes, size_t n) { return juice_send(ice->agent, (const char *)bytes, n) == JUICE_ERR_SUCCESS; }

// "typ <kind>" of a candidate line
static int kind_of(const char *line, char *out, size_t cap) {
    const char *p = strstr(line, " typ ");
    if (!p) return 0;
    p += 5;
    size_t n = 0;
    while (p[n] && p[n] != ' ' && p[n] != '\r' && p[n] != '\n') n++;
    if (!n || n >= cap) return 0;
    memcpy(out, p, n), out[n] = 0;
    return 1;
}

static int j_selected(CoopIce *ice, char *out, size_t cap) {
    char local[JUICE_MAX_CANDIDATE_SDP_STRING_LEN], remote[JUICE_MAX_CANDIDATE_SDP_STRING_LEN], l[16], r[16];
    if (juice_get_selected_candidates(ice->agent, local, sizeof local, remote, sizeof remote) != JUICE_ERR_SUCCESS || !kind_of(local, l, sizeof l) ||
        !kind_of(remote, r, sizeof r))
        return 0;
    snprintf(out, cap, "%s/%s", l, r);
    return 1;
}

static void j_close(CoopIce *ice) {
    juice_destroy(ice->agent);   // returns when no callback of this agent is running or can run
    free(ice);
}

const CoopIceOps coop_ice_juice = {"libjuice", j_open, j_gather, j_set_remote, j_add_remote, j_send, j_selected, j_close};
