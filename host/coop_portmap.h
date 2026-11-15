/* One opt-in IPv4 gateway mapping of one UDP port. No game memory. Two owners, never both in one game (a hosting maker opens no
   ICE agent): the hosted relay's thread maps the relay's port; the session's thread maps the one port the direct paths' ICE
   agents are bound to (host/coop_path.h, host/coop.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct CoopPortmap CoopPortmap;

/* Off: NULL, without allocation, route lookup, socket or thread. Environment wins over the options file. */
CoopPortmap *coop_portmap_new(uint16_t relay_port);
/* The same switch, for the direct paths' socket: the lines say "direct paths", carry no address (the router's returned port is all
   they say) and advise no manual forwarding (the relay carries the game); the status is not the Co-op tab's. Stepped by the
   session's thread. */
CoopPortmap *coop_portmap_new_direct(uint16_t ice_port);
void coop_portmap_step(CoopPortmap *p, uint64_t now_ms);
/* A bounded copy for the session/menu thread. Empty when mapping is off. */
void coop_portmap_status(CoopPortmap *p, char *out, size_t cap);
/* The stepping thread: 1 and the router's external IPv4 address and port while a public lease is held (granted, not run out, not
   given up, not being removed). A private, shared or non-public answer is never one. */
int coop_portmap_external(const CoopPortmap *p, uint8_t ip[4], uint16_t *port);
/* The stepping thread, without waiting: request deletion (including an unacknowledged create); coop_portmap_step then reads the
   gateway's answer until it matches or 100 ms have passed, and coop_portmap_done says so. */
void coop_portmap_release(CoopPortmap *p, uint64_t now_ms);
int coop_portmap_done(const CoopPortmap *p);   /* 1 for NULL, and once a release or finish is over: only then free */
/* The relay thread: request deletion (including unacknowledged creates), at most 100 ms, then close. */
void coop_portmap_finish(CoopPortmap *p);
/* Only after the relay thread has joined. */
void coop_portmap_free(CoopPortmap *p);
