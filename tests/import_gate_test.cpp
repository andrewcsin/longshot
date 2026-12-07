// gpu/vk/import_gate.h's turns (tests/test_import_gate.py): one import at a time, a synchronous one first. Real threads; each "not
// yet" is looked at after a pause, so a broken gate shows as a failure and a slow machine only as a slower pass.
#include "import_gate.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
int failures = 0;
#define CHECK(c) ((c) ? (void)0 : (void)(std::printf("FAIL line %d: %s\n", __LINE__, #c), failures++))

void pause() { std::this_thread::sleep_for(std::chrono::milliseconds(60)); }

std::mutex order_mu;
std::vector<std::string> order;
void took(const char* who) {
    std::lock_guard lk(order_mu);
    order.push_back(who);
}

// (the gate's test hook: the background thread has looked and found nobody asking, and holds the gate's lock until its turn.
// A replay import tries to ask right then; with the look and the turn one step, its ask cannot be in before that turn)
std::thread late_sync;
bool asked_between = false;
void ask_between(import_gate::Gate& g) {
    late_sync = std::thread([&g] {
        import_gate::Turn t(g, false, true);
        took("sync");
    });
    pause();                          // (time enough for it to ask, were the look and the turn apart)
    asked_between = g.asking != 0;    // (the gate's lock is held here)
}
}  // namespace

int main() {
    using import_gate::Gate;
    using import_gate::Turn;
    {   // (a background import waits while a synchronous one holds the turn)
        Gate g;
        std::atomic<bool> bg_in{false};
        auto sync = std::make_unique<Turn>(g, false, true);
        std::thread bg([&] {
            Turn t(g, true, true);
            bg_in = true;
        });
        pause();
        CHECK(!bg_in);
        sync.reset();
        bg.join();
        CHECK(bg_in);
    }
    {   // (a synchronous import that asks while the background's is under way waits for that one alone)
        Gate g;
        std::atomic<bool> sync_in{false};
        auto bg_turn = std::make_unique<Turn>(g, true, true);
        std::thread sync([&] {
            Turn t(g, false, true);
            sync_in = true;
        });
        pause();
        CHECK(!sync_in);
        bg_turn.reset();
        sync.join();
        CHECK(sync_in);
    }
    {   // (the background thread takes no turn while any synchronous import asks: the one holding it, then one waiting for it)
        Gate g;
        order.clear();
        auto a = std::make_unique<Turn>(g, false, true);
        took("a");
        std::thread bg([&] {
            Turn t(g, true, true);
            took("bg");
        });
        pause();   // (the background thread waits for none asking)
        std::thread b([&] {
            Turn t(g, false, true);
            took("b");
            pause();   // (held a while: the background thread must still wait)
        });
        pause();   // (b asks, and waits for a's turn)
        a.reset();
        b.join();
        bg.join();
        CHECK((order == std::vector<std::string>{"a", "b", "bg"}));
    }
    {   // (a replay import that asks just after the background thread looked: it waits for that one import, and was never
        // between the look and the turn, where it could ask and still lose the turn (BeanBot's L3 on #3412))
        Gate g;
        order.clear();
        g.after_background_look = ask_between;
        std::thread bg([&] {
            Turn t(g, true, true);
            took("bg");
            pause();   // (the import under way: the replay's waits for it)
        });
        bg.join();
        late_sync.join();
        CHECK(!asked_between);
        CHECK((order == std::vector<std::string>{"bg", "sync"}));
        CHECK(g.asking == 0 && !g.held);
    }
    {   // (off: no turn is taken, by either)
        Gate g;
        std::atomic<int> in{0};
        auto held = std::make_unique<Turn>(g, false, true);
        std::thread bg([&] {
            Turn t(g, true, false);
            in++;
        });
        std::thread sync([&] {
            Turn t(g, false, false);
            in++;
        });
        bg.join();
        sync.join();
        CHECK(in == 2);
        held.reset();
    }
    {   // (and the gate is left as it was found: a later background turn is not held by a count left over)
        Gate g;
        { Turn t(g, false, true); }
        { Turn t(g, false, true); }
        std::atomic<bool> bg_in{false};
        std::thread bg([&] {
            Turn t(g, true, true);
            bg_in = true;
        });
        bg.join();
        CHECK(bg_in && g.asking == 0 && !g.held);
    }
    if (failures) return 1;
    std::printf("import_gate: the background thread waits for the replay's imports; one import at a time; off takes no turn: ok\n");
    return 0;
}
