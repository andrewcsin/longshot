// The in-game relay (host/coop_relay.c) is not part of a session harness: the session asks it only to start, report and stop.
#include "../../host/coop_relay.h"

int coop_relay_enabled(void) { return 0; }
int coop_relay_stun_enabled(void) { return 1; }
CoopRelay *coop_relay_start(uint16_t port, const uint8_t locator[COOP_KEY_LEN], uint64_t maker, uint16_t maker_port) {
    (void)port, (void)locator, (void)maker, (void)maker_port;
    return 0;
}
uint16_t coop_relay_port(const CoopRelay *relay) { (void)relay; return 0; }
void coop_relay_status(CoopRelay *relay, char *out, size_t cap) {
    (void)relay;
    if (cap) out[0] = 0;
}
int coop_relay_stop(CoopRelay **relay) {
    if (relay) *relay = 0;
    return 1;
}
const char *coop_relay_host_start(CoopRelay **relay, const char *server, const uint8_t locator[COOP_KEY_LEN], uint64_t maker,
                                  uint16_t maker_port, uint16_t *port) {
    (void)relay, (void)server, (void)locator, (void)maker, (void)maker_port, (void)port;
    return "the fuzz harness has no relay";
}
