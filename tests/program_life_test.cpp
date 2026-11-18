// program_life (gpu/vk/program_life.h): the states of what the game's programs need loaded. A unit is queued once when the game
// first makes a program of its stages, a first use waits only for a load that is under way, a unit is let go only by count, only
// when the game has freed every program of it and it was drawn, the longest freed first, and is loaded again by the next create.
// And the census of the table (Table::stock, stock_lines): what the loads hold, how much of it the game freed, how much the release
// rule would pick, how long ago the game freed it and how often it made it again. No game, no GPU.
#include "../gpu/vk/program_life.h"

#include <cstdio>
#include <string>

namespace {

using program_life::State;
using program_life::Table;
using program_life::Use;
using program_life::Held;
using program_life::Lists;
using program_life::Stock;

int failures = 0;
void expect(bool ok, const char* what) {
    if (!ok) std::printf("FAIL: %s\n", what), failures++;
}

void create_and_use() {
    Table t;
    expect(t.use(7) == Use::Miss, "a unit no create call named is a miss: the first-use path as before");
    expect(t.create(1, 7, true), "the first program of prepared stages queues a load");
    expect(t.find(7)->state == State::Created, "created until the job is queued");
    expect(t.use(7) == Use::Miss, "not queued yet: a draw does not wait for a job that does not exist");
    t.loading(7);
    expect(!t.create(2, 7, true), "a second program of the same stages does not queue a second load");
    expect(t.use(7) == Use::Wait, "a draw while the job runs waits for it");
    t.loaded(7, true);
    expect(t.find(7)->state == State::Ready && !t.find(7)->drawn, "loaded: ready, not drawn yet");
    expect(!t.create(3, 7, true), "a program of stages already loaded queues nothing");
    expect(t.use(7) == Use::Ready && t.find(7)->drawn, "a draw of a ready unit goes ahead, and it counts as drawn");
    expect(t.find(7)->live == 3 && t.programs() == 3 && t.units() == 1, "three programs, one unit");
    expect(t.unit_of(2) == 7 && t.unit_of(9) == 0, "a serial's unit; none for a serial never created");
}

void nothing_prepared() {
    Table t;
    expect(!t.create(1, 5, false), "stages the prepare kept nothing for queue no load: never a translation at create");
    t.loading(5);
    expect(t.find(5)->state == State::Loading, "(loading is the caller's to call only after a true create)");
    Table u;
    expect(!u.create(1, 5, false) && u.use(5) == Use::Miss, "and their first draw is a miss: translated there, as before");
    expect(u.create(2, 5, true), "once something is prepared for them (learned), the next create queues it");
}

void failed_job() {
    Table t;
    expect(t.create(1, 5, true), "queued");
    t.loading(5);
    t.loaded(5, false);
    expect(t.find(5)->state == State::Created && t.use(5) == Use::Miss, "a job that loaded nothing leaves the first-use path");
    expect(!t.create(2, 5, false), "and is not queued again for the same stages");
    expect(t.find(5)->loads == 0, "nothing was loaded");
}

void set_shaders_again() {
    Table t;
    t.create(1, 5, true);
    t.loading(5), t.loaded(5, true);
    expect(t.create(1, 6, true), "the same program given other shaders, with no free call: the new stages queue");
    expect(t.find(5)->live == 0 && t.find(6)->live == 1 && t.unit_of(1) == 6, "the old stages' unit lost that program");
    t.free(1);
    t.free(1);
    expect(t.find(6)->live == 0 && t.programs() == 0, "a free call counts once");
}

void release_by_count() {
    Table t;
    for (uint64_t u = 1; u <= 6; u++) {
        t.create(u, 100 + u, true);
        t.loading(100 + u), t.loaded(100 + u, true);
    }
    for (uint64_t u = 1; u <= 5; u++) t.use(100 + u);   // (106 is loaded and never drawn)
    expect(t.release_candidates(0).empty(), "nothing is let go while the game still has the programs");
    t.free(3), t.free(1), t.free(6), t.free(2);   // (freed in this order; 104 and 105 are still alive)
    expect(t.release_candidates(3).empty(), "three freed and drawn units, three kept: none let go");
    const auto one = t.release_candidates(2);
    expect(one.size() == 1 && one[0] == 103, "above the count only the excess goes, the longest freed first");
    const auto all = t.release_candidates(0);
    expect(all.size() == 3 && all[0] == 103 && all[1] == 101 && all[2] == 102, "oldest first, in the order they were freed");
    for (const uint64_t u : all) expect(u != 106, "a unit loaded and never drawn is not let go early");
    for (const uint64_t u : all) expect(u != 104 && u != 105, "a unit the game still has a program of is never let go");
    t.released(103);
    expect(t.find(103)->state == State::Released && t.use(103) == Use::Miss, "let go: a use finds nothing loaded");
    t.released(104);
    expect(t.find(104)->state == State::Ready, "released() refuses a unit that is still alive");
    expect(t.release_candidates(0).size() == 2, "a released unit is not a candidate again");
    // the game makes a program of the released stages again (back and forth between two areas)
    expect(t.create(7, 103, true), "a create of released stages queues the load again, from prepared data");
    t.loading(103), t.loaded(103, true);
    expect(t.find(103)->loads == 2 && t.find(103)->state == State::Ready && !t.find(103)->drawn, "loaded a second time: a reload");
    expect(t.release_candidates(0).size() == 2, "alive again: not a candidate");
    // a unit freed and made again before any release keeps what it has
    t.free(4);
    expect(!t.create(8, 104, true) && t.find(104)->state == State::Ready, "freed and made again without a release: nothing is reloaded");
    expect(t.count(State::Ready) == 6 && t.count(State::Released) == 0, "the counts by state");
}

// a unit k loaded with k programs, 2k pipelines and k MB read, one program (serial k - 100) of its own
void load_unit(Table& t, uint64_t unit, uint64_t at) {
    const uint64_t k = unit - 100;
    expect(t.create(k, unit, true, at), "a prepared unit queues a load");
    t.loading(unit);
    t.loaded(unit, true, Held{k, 2 * k, k << 20});
}

void held_by_a_load() {
    Table t;
    expect(t.create(1, 7, true), "a unit to load");
    t.loading(7);
    t.loaded(7, true, Held{3, 4, 5});
    expect(t.find(7)->held.programs == 3 && t.find(7)->held.pipelines == 4 && t.find(7)->held.bytes == 5, "a load's programs, pipelines and bytes are the unit's");
    t.free(1);
    t.released(7);   // (the unit goes back to Created, and made again it loads again)
    expect(t.create(2, 7, true) && t.find(7)->state == State::Created, "made again after a release: to be loaded");
    t.loading(7);
    t.loaded(7, false, Held{9, 9, 9});
    expect(t.find(7)->held.programs == 0 && t.find(7)->held.bytes == 0, "a load that failed holds nothing");
    t.loaded(7, true, Held{1, 1, 1});
    expect(t.find(7)->held.programs == 0, "a load nobody queued again changes nothing");
}

void stock_census() {
    Table t;
    for (uint64_t unit = 101; unit <= 106; unit++) load_unit(t, unit, 10);
    expect(t.create(7, 107, true, 10), "unit 107: a load queued");
    t.loading(107);
    expect(!t.create(8, 107, true, 10), "its second program queues no second load");
    t.loaded(107, true, Held{7, 14, 7u << 20});
    expect(!t.create(9, 108, false, 10), "unit 108: nothing kept for its stages, never loaded");
    expect(t.create(10, 109, true, 10), "unit 109: a load queued");
    t.loading(109);
    for (uint64_t unit = 101; unit <= 104; unit++) t.use(unit);   // (105, 106 and 107 are loaded and never drawn)
    t.free(1, 100), t.free(2, 4000), t.free(3, 5000), t.free(4, 5050), t.free(5, 5090), t.free(7, 5090);   // (107 keeps serial 8)
    t.free(99, 5090);   // (a serial the game never made: not a free of ours)

    const Stock s = t.stock(0, 5100);
    expect(s.units == 9 && s.ready == 7 && s.loading == 1 && s.created == 1 && s.released == 0, "units by state");
    expect(s.programs_alive == 4 && s.programs_alive == t.programs(), "the programs the game still holds: 6, 8, 9 and 10");
    expect(s.freed_programs == 6, "six free calls reached a program; the one for a serial never made did not");
    expect(s.ready_in_use == 2 && s.ready_freed == 5 && s.ready_in_use + s.ready_freed == s.ready,
           "of the ready units the game holds 106 and 107 and freed every program of 101 to 105");
    expect(s.freed_drawn == 4 && s.freed_undrawn == 1, "four of the freed units were drawn, the fifth never");
    expect(s.ready_held.programs == 28 && s.ready_held.pipelines == 56 && s.ready_held.bytes == (28u << 20),
           "what the seven ready units hold: 1 + ... + 7 programs, twice as many pipelines, 28 MB");
    expect(s.freed_held.programs == 15 && s.freed_held.pipelines == 30 && s.freed_held.bytes == (15u << 20),
           "what the freed units hold: 101 to 105");
    expect(s.rule == 4 && s.rule_held.programs == 10 && s.rule_held.pipelines == 20 && s.rule_held.bytes == (10u << 20),
           "the rule picks the four freed and drawn units, and what they hold");
    expect(s.rule == t.release_candidates(0).size(), "the census and the rule's own function agree");
    expect(t.stock(2, 5100).rule == 2 && t.stock(2, 5100).rule_held.programs == 3,
           "with two kept back the rule picks the two freed longest ago (101 and 102)");
    expect(t.stock(4, 5100).rule == 0 && t.stock(9, 5100).rule == 0, "with as many kept as there are: none");
    expect(s.freed_for[0] == 3 && s.freed_for[1] == 2 && s.freed_for[2] == 1,
           "freed at least 60, 600 and 3600 presents ago: 101 to 103, 101 and 102, 101");
    expect(s.freed_for_held[0].programs == 6 && s.freed_for_held[1].programs == 3 && s.freed_for_held[2].programs == 1,
           "and what those hold");
    expect(t.stock(0, 50).freed_for[0] == 0 && t.stock(0, 50).freed_for[2] == 0, "a clock before the frees counts no age (no wrap)");
    expect(s.remade == 0, "nothing was made again yet");

    // counting changes nothing
    const Stock again = t.stock(0, 5100);
    expect(again.rule == s.rule && again.freed_for[1] == s.freed_for[1] && again.ready_freed == s.ready_freed &&
           t.find(101)->state == State::Ready && t.find(101)->drawn && t.release_candidates(0).size() == 4,
           "a census twice gives the same numbers and changes no unit");

    // the game makes freed units again: by the presents since the free (101: 5000, 102: 1100, 103: 100, 104: 50)
    expect(!t.create(21, 101, true, 5100) && !t.create(23, 102, true, 5100) && !t.create(20, 103, true, 5100) &&
           !t.create(22, 104, true, 5100), "a ready unit made again queues no load");
    const Stock back = t.stock(0, 5100);
    expect(back.remade == 4 && back.remade_within[0] == 1 && back.remade_within[1] == 1 && back.remade_within[2] == 1 &&
           back.remade_within[3] == 1, "made again: under 60 presents after the free (104), under 600 (103), under 3600 (102), later (101)");
    expect(back.ready_in_use == 6 && back.ready_freed == 1 && back.rule == 0 && back.freed_drawn == 0 && back.freed_undrawn == 1,
           "a unit the game holds again is no longer a freed one, and the rule picks nothing");
    // the same stages again for the serial it has (a program given its shaders twice): not a free, not made again
    expect(!t.create(6, 106, true, 5100) && t.stock(0, 5100).remade == 4, "the same serial given the same stages again is not a remake");
    // 105 was freed, never drawn, and is made again within 60 presents
    t.create(25, 105, true, 5110);
    expect(t.stock(0, 5110).remade == 5 && t.stock(0, 5110).remade_within[0] == 2, "a freed unit made again within 60 presents");
    // a unit with nothing loaded made again is not counted: a release could not have undone it
    t.free(9, 5120);
    t.create(26, 108, false, 5130);
    expect(t.stock(0, 5130).remade == 5, "a unit that held nothing made again is not a remake");
}

// the edges of the ages and of the gaps: a unit freed at present 1000, counted at 59 and 60, 599 and 600, 3599 and 3600 presents later
void stock_edges() {
    const uint64_t edges[][2] = {{59, 0}, {60, 1}, {599, 1}, {600, 2}, {3599, 2}, {3600, 3}};   // (presents since the free, bucket)
    for (const auto& edge : edges) {
        Table t;
        load_unit(t, 101, 10);
        t.free(1, 1000);
        const Stock s = t.stock(0, 1000 + edge[0]);
        for (size_t i = 0; i < program_life::kAges; i++)
            expect(s.freed_for[i] == (edge[1] > i ? 1u : 0u), "a unit is counted by an age from exactly that many presents after its free");
        expect(t.create(2, 101, true, 1000 + edge[0]) == false && t.stock(0, 1000 + edge[0]).remade == 1 &&
               t.stock(0, 1000 + edge[0]).remade_within[edge[1]] == 1, "made again exactly that many presents after the free: the same bucket");
    }
}

void stock_text() {
    Table t;
    for (uint64_t unit = 101; unit <= 106; unit++) load_unit(t, unit, 10);
    for (uint64_t unit = 101; unit <= 104; unit++) t.use(unit);
    t.free(1, 100), t.free(2, 4000), t.free(3, 5000), t.free(4, 5050), t.free(5, 5090);
    t.create(20, 101, true, 5100);   // (101 made again: 5000 presents after its free)
    Lists lists;
    lists.variants = 123, lists.keys = 45, lists.pipelines_built = 678;
    const Stock s = t.stock(0, 5100);
    const auto seen = program_life::stock_lines("play", s, true, lists);
    expect(seen.size() == 3, "three lines");
    if (seen.size() == 3) {
        expect(seen[0] == "vk: shader stock (play) units: 6 (6 ready, 0 loading, 0 with nothing loaded, 0 released); the game holds 2 "
                          "programs and has freed 5; of the ready units the game holds a program of 2 and has freed every program of 4 "
                          "(3 drawn since loaded, 1 never drawn); the lists hold 123 program variants of 45 keys, and 678 pipelines "
                          "were built or made from a cache since the start",
               "the first line: units by state, what the game holds and freed, the lists");
        expect(seen[1] == "vk: shader stock (play) held: ready units hold 21 programs, 42 pipelines, 21.0 MB read from the caches; of them "
                          "the units the game freed every program of: 14 programs, 28 pipelines, 14.0 MB; the release rule with nothing "
                          "kept back would pick 3 units (9 programs, 18 pipelines, 9.0 MB); freed at least 60 presents ago: 2 units "
                          "(5.0 MB), 600: 1 (2.0 MB), 3600: 0 (0.0 MB)",
               "the second line: what the units hold, what the game freed, the rule's pick, how long ago");
        expect(seen[2] == "vk: shader stock (play) remade: create calls that found a ready unit the game had freed every program of (a "
                          "release at the free call would have loaded it again): 1 in all; within 60 presents of the free 0, within 600 0, "
                          "within 3600 0, later 1",
               "the third line: made again");
    }
    const auto untracked = program_life::stock_lines("close", s, false, Lists{});
    const auto has = [](const std::string& line, const char* part) { return line.find(part) != std::string::npos; };
    expect(untracked.size() == 3 && has(untracked[0], "(first draws are not noted: RX_VK_LOG_PROGRAM_LIFE=1 notes them)") &&
           !has(untracked[0], "never drawn") && has(untracked[0], "the lists hold not read (the lock was busy)") &&
           has(untracked[1], "would pick not known;"),
           "without the first-draw log nothing says how many were drawn or what the rule would pick");
    // the largest numbers: no line is cut, and each is short of what the log keeps (1,023 bytes with its tag)
    Stock big;
    big.units = big.created = big.loading = big.ready = big.released = big.programs_alive = big.ready_in_use = big.ready_freed = ~size_t(0);
    big.freed_drawn = big.freed_undrawn = big.rule = big.freed_for[0] = big.freed_for[1] = big.freed_for[2] = ~size_t(0);
    big.freed_programs = big.remade = ~uint64_t(0);
    for (auto& r : big.remade_within) r = ~uint64_t(0);
    const Held top{~uint64_t(0), ~uint64_t(0), ~uint64_t(0)};
    big.ready_held = big.freed_held = big.rule_held = top;
    for (auto& h : big.freed_for_held) h = top;
    Lists most;
    most.variants = most.keys = most.pipelines_built = 9223372036854775807ll;
    const auto widest = program_life::stock_lines("close", big, true, most);
    expect(widest.size() == 3, "three lines at the widest too");
    for (const std::string& line : widest) expect(line.size() < 960, "the widest line is short of what the log keeps");
    expect(widest.size() == 3 && has(widest[2], "later 18446744073709551615"), "the last words of the widest line are not cut");
    expect(widest.size() == 3 && has(widest[1], "3600: 18446744073709551615 (17592186044416.0 MB)"),
           "the last words of the widest second line are not cut");
}

}   // namespace

int main() {
    create_and_use();
    nothing_prepared();
    failed_job();
    set_shaders_again();
    release_by_count();
    held_by_a_load();
    stock_census();
    stock_edges();
    stock_text();
    if (failures) return std::printf("%d checks failed\n", failures), 1;
    std::printf("program_life: ok\n");
    return 0;
}
