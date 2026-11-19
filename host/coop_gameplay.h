// One route-A gameplay owner. Callers serialize publication, ticketing and dispatch with their existing game lock.
// This is an in-process capability boundary for reviewed adapters, not a sandbox or a wire ABI.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Version 5 (in-process only, no wire effect): ten writer slots. PROGRESS..KIT keep their numbers; SHOTS, EVENTS, DOWNED and one spare follow. A slot
// holds one writer with one capability and one fixed payload size (docs/coop.md, "Adding a layer"): SHOTS is meant for the temporary capability (which a normal save has only
// with rule 64), EVENTS (played room events, which reach the save), DOWNED (the life of a revive, which reaches the save) and WORLD (a broken pot, a killed enemy) for the durable one.
enum { COOP_GAMEPLAY_VERSION = 5, COOP_GAMEPLAY_MEMBERS = 8, COOP_GAMEPLAY_WRITERS = 10 };
enum { COOP_GAMEPLAY_PROGRESS, COOP_GAMEPLAY_BODIES, COOP_GAMEPLAY_WORLD, COOP_GAMEPLAY_CLOCK,
       COOP_GAMEPLAY_TRAVEL, COOP_GAMEPLAY_KIT, COOP_GAMEPLAY_SHOTS, COOP_GAMEPLAY_EVENTS, COOP_GAMEPLAY_DOWNED,
       COOP_GAMEPLAY_SPARE };
enum { COOP_GAMEPLAY_PRESENTATION = 1, COOP_GAMEPLAY_TEMPORARY = 2, COOP_GAMEPLAY_DURABLE = 4,
       COOP_GAMEPLAY_CAPS = 7 };
// terms: a number over the room's terms (the rules and permissions, the key that signs them, the save), which no member's arrival, acceptance or leave
// changes: what presentation and the temporary capability's journeys (Go to friend) are bound to. offer and rules_epoch (the whole offer's
// number, which covers the member list, and the charter's epoch) are set while the whole offer is accepted, and are needed, and bind, only for the durable capability.
typedef struct {
    uint32_t version, size;
    uint32_t capabilities, offer, rules_epoch, terms;
    uint64_t room_session, save_generation, area_generation;
    uint64_t accepted_session[COOP_GAMEPLAY_MEMBERS + 1];
} CoopGameplayContext;
typedef int (*CoopGameplayWrite)(void *game, const void *payload);
typedef struct {
    uint32_t version, size, slot, capability, payload_size;
    CoopGameplayWrite write;
} CoopGameplayWriter;
// generation: every change of the context. travel_generation: a change of what a journey is bound to (the temporary capability, the room's session, the
// terms, the save: not the area, the whole offer, the other members). presence_generation: a change of what presentation is bound to (the presentation
// capability, the room's session, the terms, the save and the area). member_generation[m]: a change of member m's own binding.
typedef struct {
    CoopGameplayContext context;
    CoopGameplayWriter writer[COOP_GAMEPLAY_WRITERS];
    uint64_t generation, travel_generation, presence_generation, member_generation[COOP_GAMEPLAY_MEMBERS + 1];
} CoopGameplay;
typedef struct {
    uint32_t version, size, slot, member;
    uint64_t generation, session;
    const CoopGameplay *owner;
    uint64_t member_generation;
} CoopGameplayTicket;

static inline int coop_gameplay_register(CoopGameplay *owner, const CoopGameplayWriter *writer) {
    if (!owner || !writer || writer->version != COOP_GAMEPLAY_VERSION || writer->size != sizeof *writer ||
        writer->slot >= COOP_GAMEPLAY_WRITERS || !writer->write || !writer->payload_size ||
        (writer->capability != COOP_GAMEPLAY_PRESENTATION && writer->capability != COOP_GAMEPLAY_TEMPORARY &&
         writer->capability != COOP_GAMEPLAY_DURABLE) || owner->writer[writer->slot].write) return 0;
    owner->writer[writer->slot] = *writer;
    return 1;
}

static inline int coop_gameplay_context_valid(const CoopGameplayContext *context) {
    return context && context->version == COOP_GAMEPLAY_VERSION && context->size == sizeof *context &&
           !(context->capabilities & ~COOP_GAMEPLAY_CAPS) && context->room_session && context->save_generation &&
           context->area_generation && context->terms &&
           (!(context->capabilities & COOP_GAMEPLAY_DURABLE) || (context->offer && context->rules_epoch));
}

static inline void coop_gameplay_publish(CoopGameplay *owner, const CoopGameplayContext *context) {
    CoopGameplayContext closed = {0};
    if (!coop_gameplay_context_valid(context)) context = &closed;
    if (memcmp(&owner->context, context, sizeof *context)) {
        // A presentation ticket is bound to what presentation needs only (the room's terms, this save and area, its own member's binding): another
        // member's arrival, acceptance or leave, the whole offer's number and the charter's epoch change nothing for it. A travel ticket (Go to friend; a
        // locally confirmed journey crosses one area boundary) is bound to what a journey needs: the temporary capability, the room, the terms, this save, and
        // its own friend's binding. Only these end it, including revoke and reaccept; the area, a newcomer and the whole offer's acceptance do not.
        const CoopGameplayContext *old = &owner->context;
        unsigned wrapped = 0;
        const int terms_moved = old->room_session != context->room_session || old->terms != context->terms || old->save_generation != context->save_generation;
        if (((old->capabilities ^ context->capabilities) & COOP_GAMEPLAY_PRESENTATION) || terms_moved || old->area_generation != context->area_generation)
            wrapped |= !++owner->presence_generation;
        if ((((old->capabilities ^ context->capabilities) & COOP_GAMEPLAY_TEMPORARY) || terms_moved) && owner->travel_generation != UINT64_MAX)
            owner->travel_generation++;
        for (unsigned m = 1; m <= COOP_GAMEPLAY_MEMBERS; m++)
            if (old->accepted_session[m] != context->accepted_session[m]) wrapped |= !++owner->member_generation[m];
        owner->context = *context;
        owner->generation++;
        // Exhausted epochs never wrap and revive ancient queued work.
        if (!owner->generation || wrapped) owner->generation = UINT64_MAX, memset(&owner->context, 0, sizeof owner->context);
    }
}

static inline int coop_gameplay_permitted(const CoopGameplay *owner, unsigned slot, unsigned member, uint64_t session) {
    if (!owner || owner->generation == UINT64_MAX || slot >= COOP_GAMEPLAY_WRITERS || member > COOP_GAMEPLAY_MEMBERS ||
        (slot == COOP_GAMEPLAY_TRAVEL && owner->travel_generation == UINT64_MAX)) return 0;
    const CoopGameplayWriter *writer = &owner->writer[slot];
    if (!writer->write || !(owner->context.capabilities & writer->capability)) return 0;
    return member ? session && owner->context.accepted_session[member] == session : session == owner->context.room_session;
}

// The generations a ticket of this slot and member is valid for: a presentation writer's are the presentation generation and, for a member, its own; the
// travel slot's are its own and, for a member, its own; every other slot's is the generation of every change of the context. (permitted checked the slot.)
static inline uint64_t coop_gameplay_bound(const CoopGameplay *owner, unsigned slot, unsigned member, uint64_t *member_generation) {
    const int presentation = owner->writer[slot].capability == COOP_GAMEPLAY_PRESENTATION;
    *member_generation = (presentation || slot == COOP_GAMEPLAY_TRAVEL) && member ? owner->member_generation[member] : 0;
    return slot == COOP_GAMEPLAY_TRAVEL ? owner->travel_generation : presentation ? owner->presence_generation : owner->generation;
}

static inline int coop_gameplay_ticket(const CoopGameplay *owner, unsigned slot, unsigned member, uint64_t session,
                                      CoopGameplayTicket *ticket) {
    if (!ticket) return 0;
    memset(ticket, 0, sizeof *ticket);
    if (!coop_gameplay_permitted(owner, slot, member, session)) return 0;
    uint64_t member_generation;
    const uint64_t generation = coop_gameplay_bound(owner, slot, member, &member_generation);
    *ticket = (CoopGameplayTicket){COOP_GAMEPLAY_VERSION, sizeof *ticket, slot, member, generation, session, owner, member_generation};
    return 1;
}

static inline int coop_gameplay_dispatch(const CoopGameplay *owner, const CoopGameplayTicket *ticket,
                                        const void *payload, size_t size, void *game) {
    if (!owner || !ticket || !payload || ticket->version != COOP_GAMEPLAY_VERSION || ticket->size != sizeof *ticket ||
        ticket->owner != owner || !coop_gameplay_permitted(owner, ticket->slot, ticket->member, ticket->session)) return 0;
    uint64_t member_generation;
    if (ticket->generation != coop_gameplay_bound(owner, ticket->slot, ticket->member, &member_generation) ||
        ticket->member_generation != member_generation) return 0;
    const CoopGameplayWriter *writer = &owner->writer[ticket->slot];
    if (size != writer->payload_size) return 0;
    return writer->write(game, payload);
}
