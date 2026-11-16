"""Route-A gameplay owner: exact ABI, one writer, off path and revocable queued tickets."""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
FIXTURE = r'''
#include <assert.h>
#include <stdio.h>
#include "coop_gameplay.h"
static int calls, other_calls;
static int kept;
static int write_state(void *game, const void *payload) { calls++; *(int *)game = *(const int *)payload; return 1; }
static int keep_write(void *game, const void *payload) { (void)game; (void)payload; kept++; return 1; }
static int other_write(void *game, const void *payload) { (void)game; (void)payload; other_calls++; return 1; }
static CoopGameplayContext context(void) {
    CoopGameplayContext c = {0};
    c.version = COOP_GAMEPLAY_VERSION; c.size = sizeof c;
    c.capabilities = COOP_GAMEPLAY_PRESENTATION | COOP_GAMEPLAY_DURABLE;
    c.offer = 9; c.rules_epoch = 3; c.terms = 7; c.room_session = 101; c.save_generation = 4; c.area_generation = 5;
    c.accepted_session[2] = 202;
    return c;
}
int main(void) {
    CoopGameplay owner = {0};
    CoopGameplayWriter writer = {COOP_GAMEPLAY_VERSION, sizeof writer, COOP_GAMEPLAY_BODIES,
                                COOP_GAMEPLAY_PRESENTATION, sizeof(int), write_state};
    CoopGameplayWriter bad = writer;
    bad.version++; assert(!coop_gameplay_register(&owner, &bad));
    bad = writer; bad.size--; assert(!coop_gameplay_register(&owner, &bad));
    assert(coop_gameplay_register(&owner, &writer));
    bad = writer; bad.write = other_write;
    assert(!coop_gameplay_register(&owner, &bad) && !coop_gameplay_register(&owner, &writer));
    CoopGameplayTicket ticket;
    int value = 0, payload = 17;
    assert(!coop_gameplay_ticket(&owner, COOP_GAMEPLAY_BODIES, 2, 202, &ticket));
    assert(!coop_gameplay_dispatch(&owner, &ticket, &payload, sizeof payload, &value));
    assert(!calls && !other_calls && !value); // disabled means no guest callback, not a hidden no-op guest write
    CoopGameplayContext c = context(); coop_gameplay_publish(&owner, &c);
    assert(!coop_gameplay_ticket(&owner, COOP_GAMEPLAY_BODIES, 2, 203, &ticket));
    assert(!coop_gameplay_ticket(&owner, COOP_GAMEPLAY_BODIES, 3, 202, &ticket));
    assert(coop_gameplay_ticket(&owner, COOP_GAMEPLAY_BODIES, 2, 202, &ticket));
    CoopGameplayTicket wrong = ticket;
    wrong.version++; assert(!coop_gameplay_dispatch(&owner, &wrong, &payload, sizeof payload, &value));
    wrong = ticket; wrong.size--; assert(!coop_gameplay_dispatch(&owner, &wrong, &payload, sizeof payload, &value));
    assert(!coop_gameplay_dispatch(&owner, &ticket, &payload, sizeof payload - 1, &value));
    assert(!calls && !other_calls);
    assert(coop_gameplay_dispatch(&owner, &ticket, &payload, sizeof payload, &value));
    assert(value == 17 && calls == 1 && other_calls == 0);
    for (int change = 0; change < 6; change++) {
        c = context(); coop_gameplay_publish(&owner, &c);
        assert(coop_gameplay_ticket(&owner, COOP_GAMEPLAY_BODIES, 2, 202, &ticket));
        switch (change) {
        case 0: c.accepted_session[2] = 0; break;
        case 1: c.room_session++; break;
        case 2: c.terms++; break;   /* the room's terms (rules, key, save), not the charter's epoch */
        case 3: c.save_generation++; break;
        case 4: c.area_generation++; break;
        default: c.capabilities = 0; break;
        }
        coop_gameplay_publish(&owner, &c);
        assert(!coop_gameplay_dispatch(&owner, &ticket, &payload, sizeof payload, &value));
        c = context(); coop_gameplay_publish(&owner, &c);
        assert(!coop_gameplay_dispatch(&owner, &ticket, &payload, sizeof payload, &value)); // reaccept cannot revive it
    }
    assert(calls == 1);
    assert(coop_gameplay_ticket(&owner, COOP_GAMEPLAY_BODIES, 2, 202, &ticket));
    c.version++; coop_gameplay_publish(&owner, &c);
    assert(!coop_gameplay_dispatch(&owner, &ticket, &payload, sizeof payload, &value));
    c = context(); c.size--; coop_gameplay_publish(&owner, &c);
    assert(!coop_gameplay_ticket(&owner, COOP_GAMEPLAY_BODIES, 2, 202, &ticket));
    c = context(); c.capabilities = 8; coop_gameplay_publish(&owner, &c);
    assert(!coop_gameplay_ticket(&owner, COOP_GAMEPLAY_BODIES, 2, 202, &ticket));
    assert(calls == 1 && !other_calls);
    /* A presentation ticket is bound to the room's terms, this save and area and its own member, not to the whole
       context: a newcomer, another member's acceptance, leave or restart, an admission (the charter's epoch) and the
       whole offer's acceptance change nothing for it. A ticket of any other slot is bound to everything. */
    {
        CoopGameplay room = {0};
        const CoopGameplayWriter bodies = {COOP_GAMEPLAY_VERSION, sizeof bodies, COOP_GAMEPLAY_BODIES, COOP_GAMEPLAY_PRESENTATION, sizeof(int), keep_write};
        const CoopGameplayWriter progress = {COOP_GAMEPLAY_VERSION, sizeof progress, COOP_GAMEPLAY_PROGRESS, COOP_GAMEPLAY_DURABLE, sizeof(int), keep_write};
        assert(coop_gameplay_register(&room, &bodies) && coop_gameplay_register(&room, &progress));
        CoopGameplayTicket friend2, friend3, strict;
        for (int change = 0; change < 9; change++) {
            c = context(); c.accepted_session[3] = change == 4 || change == 5 ? 303 : 0;
            coop_gameplay_publish(&room, &c);
            assert(coop_gameplay_ticket(&room, COOP_GAMEPLAY_BODIES, 2, 202, &friend2));
            assert(coop_gameplay_ticket(&room, COOP_GAMEPLAY_PROGRESS, 0, 101, &strict));
            const int has3 = coop_gameplay_ticket(&room, COOP_GAMEPLAY_BODIES, 3, 303, &friend3);
            assert(has3 == (change == 4 || change == 5));
            CoopGameplayContext next = c;
            switch (change) {
            case 0: next.accepted_session[3] = 303; break;                    /* a newcomer is accepted */
            case 1: next.rules_epoch++; break;                                /* the maker admits it: the charter's epoch */
            case 2: next.offer++; break;                                      /* the offer's number covers the member list */
            case 3: next.capabilities = COOP_GAMEPLAY_PRESENTATION; break;    /* the whole offer is not accepted now */
            case 4: next.accepted_session[3] = 0; break;                      /* member 3 leaves */
            case 5: next.accepted_session[3] = 404; break;                    /* a member that is not 2 changes session */
            case 6: next.accepted_session[4] = 505; break;                    /* a fourth is accepted */
            case 7: next.offer = 0; next.rules_epoch = 0; next.capabilities = COOP_GAMEPLAY_PRESENTATION; break;
            default: next.accepted_session[3] = 303, next.rules_epoch += 5, next.offer += 5; break;
            }
            coop_gameplay_publish(&room, &next);
            int pose = 0;
            assert(coop_gameplay_dispatch(&room, &friend2, &pose, sizeof pose, NULL));   /* member 2's ticket is untouched */
            assert(!coop_gameplay_dispatch(&room, &strict, &pose, sizeof pose, NULL));   /* every change of the context ends a strict ticket */
            if (change == 4) assert(!coop_gameplay_dispatch(&room, &friend3, &pose, sizeof pose, NULL));   /* member 3's own binding ended */
            if (change == 5) assert(!coop_gameplay_dispatch(&room, &friend3, &pose, sizeof pose, NULL));
        }
        /* a member's own binding: a ticket minted before it changed or ended never works again, also when it is given back */
        c = context(); c.accepted_session[3] = 303; coop_gameplay_publish(&room, &c);
        assert(coop_gameplay_ticket(&room, COOP_GAMEPLAY_BODIES, 3, 303, &friend3));
        c.accepted_session[3] = 0; coop_gameplay_publish(&room, &c);
        c.accepted_session[3] = 303; coop_gameplay_publish(&room, &c);
        int pose = 0;
        assert(!coop_gameplay_dispatch(&room, &friend3, &pose, sizeof pose, NULL));
        assert(coop_gameplay_ticket(&room, COOP_GAMEPLAY_BODIES, 3, 303, &friend3) && coop_gameplay_dispatch(&room, &friend3, &pose, sizeof pose, NULL));
        /* what presentation is bound to still ends everyone's ticket: terms, room, save, area, capability */
        for (int change = 0; change < 5; change++) {
            c = context(); c.accepted_session[3] = 303; coop_gameplay_publish(&room, &c);
            assert(coop_gameplay_ticket(&room, COOP_GAMEPLAY_BODIES, 2, 202, &friend2) && coop_gameplay_ticket(&room, COOP_GAMEPLAY_BODIES, 3, 303, &friend3));
            CoopGameplayContext next = c;
            if (change == 0) next.terms++;
            if (change == 1) next.room_session++;
            if (change == 2) next.save_generation++;
            if (change == 3) next.area_generation++;
            if (change == 4) next.capabilities = COOP_GAMEPLAY_DURABLE;
            coop_gameplay_publish(&room, &next);
            assert(!coop_gameplay_dispatch(&room, &friend2, &pose, sizeof pose, NULL) && !coop_gameplay_dispatch(&room, &friend3, &pose, sizeof pose, NULL));
        }
        /* a context with no terms is no context; one with no offer is a presentation context only */
        c = context(); c.terms = 0; coop_gameplay_publish(&room, &c);
        assert(!coop_gameplay_ticket(&room, COOP_GAMEPLAY_BODIES, 2, 202, &friend2));
        c = context(); c.capabilities = COOP_GAMEPLAY_PRESENTATION; c.offer = c.rules_epoch = 0; coop_gameplay_publish(&room, &c);
        assert(coop_gameplay_ticket(&room, COOP_GAMEPLAY_BODIES, 2, 202, &friend2));
        c = context(); c.offer = 0; coop_gameplay_publish(&room, &c);   /* a durable capability needs its offer */
        assert(!coop_gameplay_ticket(&room, COOP_GAMEPLAY_BODIES, 2, 202, &friend2) && !coop_gameplay_ticket(&room, COOP_GAMEPLAY_PROGRESS, 0, 101, &strict));
        assert(kept > 0);
    }
    /* The travel slot's ticket is bound to what a journey needs: the temporary capability, the room, the terms (the rules, the key, the save), this
       save, and the friend's own binding. A newcomer, another member's acceptance, leave or restart, the whole offer's acceptance (the durable
       capability, the offer's number and the charter's epoch that come with it) and the area change nothing for it. */
    CoopGameplay travel = {0};
    writer.slot = COOP_GAMEPLAY_TRAVEL, writer.capability = COOP_GAMEPLAY_TEMPORARY;
    assert(coop_gameplay_register(&travel, &writer));
    c = context(); c.capabilities |= COOP_GAMEPLAY_TEMPORARY; coop_gameplay_publish(&travel, &c);
    assert(coop_gameplay_ticket(&travel, COOP_GAMEPLAY_TRAVEL, 2, 202, &ticket));
    c.area_generation++; coop_gameplay_publish(&travel, &c);
    assert(coop_gameplay_dispatch(&travel, &ticket, &payload, sizeof payload, &value));
    for (int change = 0; change < 12; change++) {
        c = context(); c.capabilities |= COOP_GAMEPLAY_TEMPORARY; coop_gameplay_publish(&travel, &c);
        assert(coop_gameplay_ticket(&travel, COOP_GAMEPLAY_TRAVEL, 2, 202, &ticket));
        CoopGameplayContext altered = c;
        int ends = 1;
        switch (change) {
        case 0: altered.accepted_session[2]++; break;                        /* the friend's own binding */
        case 1: altered.room_session++; break;
        case 2: altered.terms++; break;                                      /* the rules, a permission, the key or the save */
        case 3: altered.save_generation++; break;
        case 4: altered.capabilities = 0; break;
        case 5: altered.capabilities &= ~COOP_GAMEPLAY_TEMPORARY; break;     /* the temporary capability is gone, the others are not */
        case 6: altered.offer++, ends = 0; break;                            /* the whole offer's number covers the member list: a newcomer */
        case 7: altered.rules_epoch++, ends = 0; break;                      /* an admission */
        case 8: altered.accepted_session[3] = 303, ends = 0; break;          /* another member is accepted */
        case 9: altered.accepted_session[3] = 404, altered.accepted_session[4] = 505, ends = 0; break;
        case 10: altered.capabilities &= ~COOP_GAMEPLAY_DURABLE, altered.offer = altered.rules_epoch = 0, ends = 0; break;   /* the whole offer is not accepted */
        default: altered.area_generation++, ends = 0; break;
        }
        coop_gameplay_publish(&travel, &altered);
        assert(coop_gameplay_dispatch(&travel, &ticket, &payload, sizeof payload, &value) == !ends);
        if (!ends) continue;
        coop_gameplay_publish(&travel, &c);
        assert(!coop_gameplay_dispatch(&travel, &ticket, &payload, sizeof payload, &value));   /* reaccepting cannot revive it */
    }
    /* a friend's binding that ended and came back is another binding */
    c = context(); c.capabilities |= COOP_GAMEPLAY_TEMPORARY; coop_gameplay_publish(&travel, &c);
    assert(coop_gameplay_ticket(&travel, COOP_GAMEPLAY_TRAVEL, 2, 202, &ticket));
    c.accepted_session[2] = 0; coop_gameplay_publish(&travel, &c);
    c.accepted_session[2] = 202; coop_gameplay_publish(&travel, &c);
    assert(!coop_gameplay_dispatch(&travel, &ticket, &payload, sizeof payload, &value));
    /* the temporary capability stands alone: no offer, no charter epoch, no durable capability */
    c = context(); c.capabilities = COOP_GAMEPLAY_PRESENTATION | COOP_GAMEPLAY_TEMPORARY; c.offer = c.rules_epoch = 0; coop_gameplay_publish(&travel, &c);
    assert(coop_gameplay_ticket(&travel, COOP_GAMEPLAY_TRAVEL, 2, 202, &ticket) && coop_gameplay_dispatch(&travel, &ticket, &payload, sizeof payload, &value));
    c.terms = 0; coop_gameplay_publish(&travel, &c);
    assert(!coop_gameplay_ticket(&travel, COOP_GAMEPLAY_TRAVEL, 2, 202, &ticket));   /* and it needs the terms */
    c = context(); c.capabilities |= COOP_GAMEPLAY_TEMPORARY; c.offer = 0; coop_gameplay_publish(&travel, &c);
    assert(!coop_gameplay_ticket(&travel, COOP_GAMEPLAY_TRAVEL, 2, 202, &ticket));   /* the durable one still needs its offer and epoch */
    c = context(); c.capabilities |= COOP_GAMEPLAY_TEMPORARY; c.rules_epoch = 0; coop_gameplay_publish(&travel, &c);
    assert(!coop_gameplay_ticket(&travel, COOP_GAMEPLAY_TRAVEL, 2, 202, &ticket));
    assert(calls == 9);   /* the first dispatch, the area's, six that no change ended, and the one with no offer */
    travel.travel_generation = UINT64_MAX;
    assert(!coop_gameplay_ticket(&travel, COOP_GAMEPLAY_TRAVEL, 2, 202, &ticket));
    // Version 5: ten writer slots. SHOTS, EVENTS, DOWNED and one spare follow KIT, so no existing slot number moves.
    assert(COOP_GAMEPLAY_VERSION == 5 && COOP_GAMEPLAY_WRITERS == 10);
    assert(COOP_GAMEPLAY_PROGRESS == 0 && COOP_GAMEPLAY_BODIES == 1 && COOP_GAMEPLAY_WORLD == 2 && COOP_GAMEPLAY_CLOCK == 3);
    assert(COOP_GAMEPLAY_TRAVEL == 4 && COOP_GAMEPLAY_KIT == 5);
    assert(COOP_GAMEPLAY_SHOTS == 6 && COOP_GAMEPLAY_EVENTS == 7 && COOP_GAMEPLAY_DOWNED == 8 && COOP_GAMEPLAY_SPARE == 9);
    {
        // Every slot takes exactly one writer, with the one capability it was registered with; slot 10 does not exist.
        static const unsigned caps[COOP_GAMEPLAY_WRITERS] = {
            COOP_GAMEPLAY_DURABLE, COOP_GAMEPLAY_PRESENTATION, COOP_GAMEPLAY_DURABLE, COOP_GAMEPLAY_DURABLE,
            COOP_GAMEPLAY_TEMPORARY, COOP_GAMEPLAY_TEMPORARY, COOP_GAMEPLAY_TEMPORARY, COOP_GAMEPLAY_DURABLE,
            COOP_GAMEPLAY_TEMPORARY, COOP_GAMEPLAY_PRESENTATION};
        CoopGameplay wide = {0};
        CoopGameplayWriter w = {COOP_GAMEPLAY_VERSION, sizeof w, 0, 0, sizeof(int), write_state};
        for (unsigned slot = 0; slot < COOP_GAMEPLAY_WRITERS; slot++) {
            w.slot = slot, w.capability = caps[slot];
            assert(coop_gameplay_register(&wide, &w));
            assert(!coop_gameplay_register(&wide, &w));
        }
        w.slot = COOP_GAMEPLAY_WRITERS, w.capability = COOP_GAMEPLAY_DURABLE;
        assert(!coop_gameplay_register(&wide, &w));
        w.slot = COOP_GAMEPLAY_SPARE, w.version = 4;   // a writer built for version 4 (six slots) is refused on every slot
        CoopGameplay old = {0};
        assert(!coop_gameplay_register(&old, &w));
        c = context(); c.capabilities = COOP_GAMEPLAY_DURABLE;
        coop_gameplay_publish(&wide, &c);
        for (unsigned slot = 0; slot < COOP_GAMEPLAY_WRITERS; slot++)
            assert(coop_gameplay_ticket(&wide, slot, 2, 202, &ticket) == (caps[slot] == COOP_GAMEPLAY_DURABLE));
        assert(!coop_gameplay_ticket(&wide, COOP_GAMEPLAY_WRITERS, 2, 202, &ticket));
        c = context(); c.capabilities = COOP_GAMEPLAY_TEMPORARY;   // durable progression is not granted by a temporary copy
        coop_gameplay_publish(&wide, &c);
        for (unsigned slot = 0; slot < COOP_GAMEPLAY_WRITERS; slot++)
            assert(coop_gameplay_ticket(&wide, slot, 2, 202, &ticket) == (caps[slot] == COOP_GAMEPLAY_TEMPORARY));
        assert(coop_gameplay_ticket(&wide, COOP_GAMEPLAY_SHOTS, 2, 202, &ticket));
        c.accepted_session[2] = 0;   // an accepted member gone: the SHOTS ticket dies like every other
        coop_gameplay_publish(&wide, &c);
        assert(!coop_gameplay_dispatch(&wide, &ticket, &payload, sizeof payload, &value));
    }
    puts("PASS: owner off makes no guest calls; identity/room/rules/save/area revoke queued work; version/size fail closed; exactly one writer");
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--source-root", type=Path, default=ROOT)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="coop-gameplay-") as name:
        folder = Path(name)
        source, exe = folder / "fixture.c", folder / "fixture.exe"
        source.write_text(FIXTURE)
        subprocess.run([args.cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(args.source_root / "host"),
                        str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
