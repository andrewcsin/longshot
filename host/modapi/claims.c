/* Claims at run time (Modding API spec 9.8): what only one mod may own at a time, taken by the call that needs it and given
   back when its handle is released or the mod stops. API 0.1 has two: `camera` (camera.override) and `input.pad` (an
   exclusive input.pad.intercept).

   A manifest's `claims` are the resolver's (host/mod_resolve.c): two loading mods that declare one claim are both kept off
   before the game starts. This registry is the run-time half: a mod may take a claim it did not declare while no other
   running mod holds it or declares it (a claim a mod declares is kept for it, so the first mod to call cannot take what
   another mod was promised), and a second claimant is refused with ClaimError naming the holder. A mod may take a claim it
   holds again (two exclusive filters of one mod): it is counted, and given back with its last release.

   Everything here runs on the game's main thread at the acquire phase, except modrt_claims_note, which the Mods tab reads
   from the renderer's thread: the note it copies is written under a small lock. With no mod taking a claim, nothing here
   is reached. */
#include "modrt_internal.h"

#include <stdio.h>
#include <string.h>

#define CLAIMS 16

typedef struct {
    char claim[MODRT_CLAIM_MAX];
    ModRt *holder;             /* NULL: free */
    char id[136];              /* the holder's id (for the Mods tab, which may outlive the runtime by a frame) */
    int count;
} Claim;

static Claim claims[CLAIMS];
/* The last claim each mod was refused, for its note in the Mods tab (kept for the session, newest over the oldest) */
static struct { char id[136]; char text[200]; } refused[CLAIMS];
static int nrefused;
static int note_lock;          /* (the Mods tab's copy: the renderer's thread reads it) */

static void lock(void) {
    while (__atomic_exchange_n(&note_lock, 1, __ATOMIC_ACQUIRE)) {
    }
}
static void unlock(void) { __atomic_store_n(&note_lock, 0, __ATOMIC_RELEASE); }

static Claim *find(const char *claim) {
    for (int i = 0; i < CLAIMS; i++)
        if (claims[i].holder && !strcmp(claims[i].claim, claim)) return &claims[i];
    return NULL;
}

int modrt_claim_take(ModRt *m, const char *claim, char *holder, size_t holder_cap) {
    if (holder_cap) holder[0] = 0;
    if (!m || !claim || strlen(claim) >= MODRT_CLAIM_MAX) return 0;
    Claim *c = find(claim);
    if (c && c->holder == m) {
        c->count++;
        return 1;
    }
    const char *who = c ? c->id : modrt_claim_declarer(claim, m->id);
    if (who) {
        snprintf(holder, holder_cap, "%s", who);
        lock();
        int k = 0;
        while (k < nrefused && strcmp(refused[k].id, m->id)) k++;
        if (k == nrefused) k = nrefused < CLAIMS ? nrefused++ : CLAIMS - 1;
        snprintf(refused[k].id, sizeof refused[k].id, "%s", m->id);
        snprintf(refused[k].text, sizeof refused[k].text, "Refused the claim %s: %s holds it.", claim, who);
        unlock();
        hos_log_at(MODRT_LOG_WARN, "script runtime: %s asked for the claim %s, which %s holds: refused", m->id, claim, who);
        return 0;
    }
    for (int i = 0; i < CLAIMS; i++) {
        if (claims[i].holder) continue;
        lock();
        snprintf(claims[i].claim, sizeof claims[i].claim, "%s", claim);
        snprintf(claims[i].id, sizeof claims[i].id, "%s", m->id);
        claims[i].count = 1;
        claims[i].holder = m;
        unlock();
        hos_log_at(MODRT_LOG_INFO, "script runtime: %s takes the claim %s", m->id, claim);
        return 1;
    }
    snprintf(holder, holder_cap, "%s", "(no room for another claim)");
    return 0;
}

void modrt_claim_release(ModRt *m, const char *claim) {
    Claim *c = claim ? find(claim) : NULL;
    if (!c || c->holder != m || --c->count > 0) return;
    lock();
    c->holder = NULL;
    c->count = 0;
    unlock();
    hos_log_at(MODRT_LOG_INFO, "script runtime: %s gives back the claim %s", m->id, claim);
}

const char *modrt_claim_holder(const char *claim) {
    const Claim *c = find(claim);
    return c ? c->id : NULL;
}

void modrt_claims_gone(ModRt *m) {
    for (int i = 0; i < CLAIMS; i++)
        if (claims[i].holder == m) {
            hos_log_at(MODRT_LOG_INFO, "script runtime: %s stopped: the claim %s is free", m->id, claims[i].claim);
            lock();
            claims[i].holder = NULL;
            claims[i].count = 0;
            unlock();
        }
}

void modrt_claims_note(const char *id, char *out, size_t cap) {
    size_t k = 0;
    if (cap) out[0] = 0;
    lock();
    for (int i = 0; i < CLAIMS && k < cap; i++)
        if (claims[i].holder && !strcmp(claims[i].id, id))
            k += (size_t)snprintf(out + k, cap - k, "%s%s", k ? ", " : "Holds the claim ", claims[i].claim);
    if (k && k < cap) k += (size_t)snprintf(out + k, cap - k, ".");
    for (int i = 0; i < nrefused && k < cap; i++)
        if (!strcmp(refused[i].id, id)) k += (size_t)snprintf(out + k, cap - k, "%s%s", k ? " " : "", refused[i].text);
    unlock();
}

int modrt_claims_held(const ModRt *m, const char **out, int cap) {
    int n = 0;
    for (int i = 0; i < CLAIMS && n < cap; i++)
        if (claims[i].holder == m) out[n++] = claims[i].claim;
    return n;
}
