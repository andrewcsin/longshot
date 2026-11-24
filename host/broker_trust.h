/* (longshot) A confined game's change of the trust file, asked of the broker (BROKER_TRUST, host/broker_frame.h;
   docs/dev/reference/sandbox.md#the-trust-file): the request's payload, "<id>\0<key>\0<value>\0", as the game side's
   api::loader::trust::request makes it. The broker keeps it through game/game.h's game_trust_record, which writes the file
   only for a change that narrows it (a grant taken back). Plain C, no state. */
#pragma once
#include <stddef.h>
#include <string.h>

#define BROKER_TRUST_RECORDS_MAX 256   /* records the broker keeps a run, at most (api::loader::trust::RECORDS_MAX) */

/* The request's payload for id, key and value into out: its bytes, 0 when it does not fit */
static inline size_t broker_trust_request(char *out, size_t cap, const char *id, const char *key, const char *value) {
    const size_t a = strlen(id) + 1, b = strlen(key) + 1, c = strlen(value) + 1;
    if (a + b + c > cap) return 0;
    memcpy(out, id, a), memcpy(out + a, key, b), memcpy(out + a + b, value, c);
    return a + b + c;
}
