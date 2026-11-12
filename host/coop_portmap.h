/* One opt-in IPv4 gateway mapping, driven only by the hosted relay's thread. No game memory. */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct CoopPortmap CoopPortmap;

/* Off: NULL, without allocation, route lookup, socket or thread. Environment wins over the options file. */
CoopPortmap *coop_portmap_new(uint16_t relay_port);
void coop_portmap_step(CoopPortmap *p, uint64_t now_ms);
/* A bounded copy for the session/menu thread. Empty when mapping is off. */
void coop_portmap_status(CoopPortmap *p, char *out, size_t cap);
/* Relay thread: request deletion (including unacknowledged creates), at most 100 ms, then close. */
void coop_portmap_finish(CoopPortmap *p);
/* Only after the relay thread has joined. */
void coop_portmap_free(CoopPortmap *p);
