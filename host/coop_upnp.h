/* UPnP IGD mapping of one UDP port at the IPv4 default gateway, the fallback of host/coop_portmap.c when the gateway answers
   neither PCP nor NAT-PMP. Written from the UPnP Device Architecture and the Internet Gateway Device specifications; see the
   notice in coop_upnp.c for what is adapted from daurosk/oot-remake-multiplayer.

   Gateway only: the router is the one IPv4 address the caller names. The search goes to it first (unicast), and, only when it
   stayed silent and the caller allows it, to the multicast group; an answer counts only when the gateway sent it and its
   LOCATION is that gateway's numeric address (no name lookup, no redirect, no other host). The reply's XML and HTTP are
   bounded, and nothing a router says reaches a log line except numbers.

   A bounded state machine without a thread: coop_upnp_step never waits. The stepping thread is the one that steps the
   CoopPortmap that owns this (the hosted relay's thread, or the session's thread; never the game's thread), and every
   function here is called by that thread alone. One mapping, UDP only, a lease of COOP_UPNP_LEASE seconds renewed at half,
   a permanent lease only when the router answers error 725, and its removal when released. */
#pragma once
#include "coop_net.h"

typedef struct CoopUpnp CoopUpnp;

enum { COOP_UPNP_WORKING, COOP_UPNP_MAPPED, COOP_UPNP_FAILED, COOP_UPNP_DONE };
/* Why it stopped (coop_upnp_failure) */
enum {
    COOP_UPNP_OK,
    COOP_UPNP_NO_GATEWAY,   /* nothing the gateway sent answered the search */
    COOP_UPNP_NO_SERVICE,   /* the gateway has no WAN connection service this can use */
    COOP_UPNP_TIMEOUT,      /* the gateway stopped answering */
    COOP_UPNP_REFUSED,      /* the gateway said no (code: the UPnP error, or the HTTP status) */
    COOP_UPNP_NOT_PUBLIC,   /* the gateway's own address is private or shared (CGNAT): nothing was asked */
    COOP_UPNP_NO_ADDRESS,   /* the gateway has no internet address to tell */
    COOP_UPNP_ERROR         /* this PC could not make a socket, or the answer was not understandable */
};
enum { COOP_UPNP_LEASE = 600 };

typedef struct {
    CoopAddr gateway;   /* IPv4 (::ffff:a.b.c.d); its port is where the search is sent (1900) */
    uint16_t port;      /* the UDP port to map; asked as the external port too, another one only when the router says it is taken */
    uint32_t lease;     /* seconds asked (0: COOP_UPNP_LEASE) */
    int multicast;      /* after a silent unicast search, one multicast search too (answers still only from the gateway) */
    int (*is_public)(const uint8_t ip[4]);   /* NULL: every address; else the gateway's own address must pass before anything is mapped */
    const char *who;    /* the log's prefix after "coop: " ("hosting", "direct paths") */
} CoopUpnpConfig;

/* NULL when the gateway is not IPv4 or the search socket cannot be made. */
CoopUpnp *coop_upnp_new(const CoopUpnpConfig *config);
/* Never waits: sockets are read and written as far as they go. now_ms is the caller's clock. */
void coop_upnp_step(CoopUpnp *u, uint64_t now_ms);
int coop_upnp_state(const CoopUpnp *u);
/* The generation (0 until a mapping was granted; it grows with every grant and renewal) and what the router holds: its internet
   address, the external port and the lease in seconds (0: permanent). */
unsigned coop_upnp_mapping(const CoopUpnp *u, uint8_t ip[4], uint16_t *port, uint32_t *lease);
/* COOP_UPNP_FAILED: the reason, the UPnP error or HTTP status (0: none) and the router's internet address when it was read
   (zeros otherwise). */
int coop_upnp_failure(const CoopUpnp *u, int *code, uint8_t ip[4]);
/* Request deletion of every mapping asked for, including one whose answer never came; coop_upnp_step reads the answers. */
void coop_upnp_release(CoopUpnp *u, uint64_t now_ms);
int coop_upnp_done(const CoopUpnp *u);          /* the removal is over (1 for NULL) */
int coop_upnp_removed(const CoopUpnp *u);       /* every deletion that was asked for was answered (nothing asked: 1) */
/* The same, waiting: at most budget_ms of the caller's real clock. */
void coop_upnp_finish(CoopUpnp *u, uint32_t budget_ms);
void coop_upnp_free(CoopUpnp *u);

/* ---- the pure parts (the fixture feeds them a router's answers) */

/* "http://a.b.c.d[:port][/path]" and nothing else: numeric IPv4, port 1-65535 (80), a path of visible ASCII, at most 255 long. */
int coop_upnp_url(const char *text, uint8_t ip[4], uint16_t *port, char *path, size_t cap);
/* The LOCATION of an SSDP answer that is a 200; 1 and the text in out, else 0. */
int coop_upnp_ssdp_location(const char *datagram, size_t n, char *out, size_t cap);
typedef struct {
    int rank;           /* 3 WANIPConnection:2, 2 WANIPConnection:1, 1 WANPPPConnection:1 */
    char type[96];      /* the service type URN (one of ours, never the router's text) */
    uint8_t ip[4];
    uint16_t port;
    char path[256];     /* the control URL's path */
} CoopUpnpService;
/* The best WAN connection service of a device description fetched from gateway:base_port at base_path. A control URL counts when
   it is a path (on the gateway) or an absolute URL whose host is the gateway's number; URLBase is not used. 1 when found. */
int coop_upnp_find_service(const char *xml, size_t n, const uint8_t gateway[4], uint16_t base_port, const char *base_path,
                           CoopUpnpService *out);
/* One HTTP reply in raw[0..n): 1 whole (the status; the body at *body_at for *body_n bytes, a chunked body joined in place),
   0 more bytes needed, -1 no HTTP reply, a body above the limit or a truncated one (eof: nothing more will come). */
int coop_upnp_reply(char *raw, size_t n, int eof, int *status, size_t *body_at, size_t *body_n);
/* The text of the first element of that local name (namespace prefix ignored), trimmed; its length, or -1. */
int coop_upnp_xml_text(const char *xml, size_t n, const char *name, char *out, size_t cap);
/* A SOAP fault's errorCode; 0 when there is none. */
int coop_upnp_fault(const char *body, size_t n);
int coop_upnp_ipv4(const char *text, uint8_t ip[4]);   /* dotted decimal, nothing else around it */
