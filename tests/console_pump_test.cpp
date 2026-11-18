// tests/test_console_ui.py: gpu/vk/console_pump.h, the console's way to the registry, against a fake host
#include "../gpu/vk/console_pump.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace mkwvk::console_ui;
namespace cp = mkwvk::console_pump;

static int failures = 0;
#define CHECK(name, cond)                                                                \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s (line %d)\n", name, __LINE__);                 \
            failures++;                                                                  \
        }                                                                                \
    } while (0)

// ---- the fake host ----
struct Fake {
    std::vector<std::string> ran;
    int last_debug = -1;
    int next_ticket = 40;
    // ticket -> (status, text) once done; absent: pending
    struct Done { int ticket, status; std::string text; };
    std::vector<Done> done;
    std::vector<int> known;       // tickets that exist (pending until done)
    std::vector<std::string> feed;   // the other doors' lines, numbered from 1
    unsigned room = 0;
    int result_calls = 0, feed_calls = 0;
};
static Fake g;

static int fake_run(const char* line, int debug, int* ticket, char* text, int cap) {
    g.ran.push_back(line);
    g.last_debug = debug;
    *ticket = 0;
    const std::string l = line;
    auto say = [&](int st, const std::string& t) { snprintf(text, (size_t)cap, "%s", t.c_str()); return st; };
    if (!debug) return say(CS_REFUSED, "the console needs Debug tools: turn it on in the Insert menu's Debug tab");
    if (l == "age") return say(CS_OK, "child");
    if (l == "help") return say(CS_OK, "commands:\n  pos X Y Z\n  age");
    if (l.rfind("pos ", 0) == 0 || l == "mark") {
        *ticket = g.next_ticket++;
        g.known.push_back(*ticket);
        return say(CS_PENDING, "put Link at 1 2 3");
    }
    if (l == "give") return say(CS_USAGE, "missing argument ITEM\nusage: give ITEM [COUNT]");
    return say(CS_UNKNOWN, "no command " + l + ": help lists them");
}
static int fake_result(int ticket, char* text, int cap) {
    g.result_calls++;
    for (const auto& d : g.done)
        if (d.ticket == ticket) {
            snprintf(text, (size_t)cap, "%s", d.text.c_str());
            return d.status;
        }
    for (int t : g.known)
        if (t == ticket) {
            snprintf(text, (size_t)cap, "waiting for Link's update");
            return CS_PENDING;
        }
    snprintf(text, (size_t)cap, "no such ticket (an answer is kept for 30 s)");
    return CS_CANCELLED;
}
static int fake_name(void*, int, int, char*, int) { return 0; }
static const char* const kMaps[] = {"KokiriForest_Child", "KokiriForest_Adult", "Market_Child"};
static int fake_names(int kind, int index, char* out, int cap) {
    if (kind != CA_MAP || index >= 3) return 0;
    snprintf(out, (size_t)cap, "%s", kMaps[index]);
    return 1;
}
static int fake_feed(unsigned* seq, char* out, int cap) {   // (the host's rules: 0 from now on; the next after *seq)
    g.feed_calls++;
    const unsigned next = (unsigned)g.feed.size() + 1;
    if (*seq == 0 || *seq > next) *seq = next;
    if (*seq < next) {
        snprintf(out, (size_t)cap, "%s", g.feed[*seq - 1].c_str());
        (*seq)++;
        return 1;
    }
    return 0;
}
static unsigned fake_room() { return g.room; }

static std::string last(const Console& c) { return c.out.size() ? c.out.at(c.out.size() - 1).text : std::string("<none>"); }
static bool has(const Console& c, const std::string& t) {
    for (size_t i = 0; i < c.out.size(); i++)
        if (c.out.at(i).text == t) return true;
    return false;
}
static cp::Host host() {
    cp::Host h;
    h.run = fake_run, h.result = fake_result, h.name = fake_names, h.feed = fake_feed, h.room = fake_room;
    return h;
}

int main() {
    (void)fake_name;
    // a line: its answer in the output, in the status' colour
    {
        g = Fake();
        Console c;
        cp::Pump p(c, host());
        p.run("age", true, 100);
        CHECK("an answer is printed, ink", last(c) == "child" && c.out.at(c.out.size() - 1).style == Style::kInk);
        CHECK("the line went to the host, Debug tools on", g.ran.size() == 1 && g.ran[0] == "age" && g.last_debug == 1);
        p.run("age", false, 101);
        CHECK("Debug tools off is passed on and refused with its reason, amber", g.last_debug == 0 && last(c).rfind("refused: the console needs Debug tools", 0) == 0 && c.out.at(c.out.size() - 1).style == Style::kWarn);
        p.run("help", true, 102);
        CHECK("a longer answer is a line each", has(c, "commands:") && has(c, "  pos X Y Z") && last(c) == "  age");
        p.run("give", true, 103);
        CHECK("usage: red, the headline with its word, the form after it", has(c, "usage: missing argument ITEM") && last(c) == "usage: give ITEM [COUNT]" && c.out.at(c.out.size() - 1).style == Style::kErr);
        p.run("frob", true, 104);
        CHECK("unknown: red", last(c) == "no command frob: help lists them" && c.out.at(c.out.size() - 1).style == Style::kErr);
        CHECK("nothing is waiting", p.waiting() == 0);
    }
    // a request that waits for Link's update: a dim line now, the result as a new line when it comes, once
    {
        g = Fake();
        Console c;
        cp::Pump p(c, host());
        p.run("pos 1 2 3", true, 100);
        CHECK("pending: dim, and followed", last(c) == "put Link at 1 2 3" && c.out.at(c.out.size() - 1).style == Style::kDim && p.waiting() == 1);
        const size_t n = c.out.size();
        p.poll(150);
        p.poll(200);
        CHECK("still waiting: nothing printed", c.out.size() == n && p.waiting() == 1 && g.result_calls == 2);
        g.done.push_back({40, CS_OK, "returned to 1.00 2.00 3.00"});
        p.poll(300);
        CHECK("the result is a new line, the pending one stays", last(c) == "returned to 1.00 2.00 3.00" && c.out.size() == n + 1 && has(c, "put Link at 1 2 3") && p.waiting() == 0);
        const int calls = g.result_calls;
        p.poll(400);
        CHECK("once: no more asking", c.out.size() == n + 1 && g.result_calls == calls);
        // it arrives while the console is closed: a notify line (a clock that runs)
        p.run("mark", true, 500);
        c.set_open(false, 500);
        g.done.push_back({41, CS_OK, "marked 1.00 2.00 3.00"});
        p.poll(600);
        CHECK("a result after the console closed has its clock", c.out.notify_alive(700, 5000) && last(c) == "marked 1.00 2.00 3.00");
    }
    // a request withdrawn, and one the host no longer knows
    {
        g = Fake();
        Console c;
        cp::Pump p(c, host());
        p.run("pos 1 2 3", true, 100);
        g.done.push_back({40, CS_TIMEOUT, "Link was not updated for 10 s: the request was withdrawn"});
        p.poll(200);
        CHECK("a timeout: amber, its word", last(c) == "timeout: Link was not updated for 10 s: the request was withdrawn" && c.out.at(c.out.size() - 1).style == Style::kWarn && p.waiting() == 0);
        p.run("pos 4 5 6", true, 300);
        g.known.clear();
        p.poll(400);
        CHECK("a ticket the host forgot: cancelled, dim, dropped", last(c).rfind("cancelled: ", 0) == 0 && c.out.at(c.out.size() - 1).style == Style::kDim && p.waiting() == 0);
    }
    // more requests than are followed: the oldest are let go
    {
        g = Fake();
        Console c;
        cp::Pump p(c, host());
        for (int i = 0; i < 20; i++) p.run("pos 1 2 3", true, 100 + i);
        CHECK("at most 16 followed", p.waiting() == 16);
        g.done.push_back({40, CS_OK, "the first"});   // (the first four were let go)
        const size_t n = c.out.size();
        p.poll(500);
        CHECK("a let-go ticket's answer is not asked for", c.out.size() == n);
    }
    // no host calls: it says so
    {
        g = Fake();
        Console c;
        cp::Host none;
        cp::Pump p(c, none);
        p.run("age", true, 1);
        CHECK("no run call: unavailable", last(c) == "unavailable: the host has no console");
        p.poll(2);
        CHECK("polling without calls is harmless", c.room == 0);
    }
    // the other doors' lines: from now on, at most 8 a frame, in order
    {
        g = Fake();
        Console c;
        cp::Pump p(c, host());
        g.feed = {"live: old -> ok", "live: older -> ok"};
        p.poll(100);
        CHECK("lines from before the first poll are not replayed", c.out.size() == 0);
        for (int i = 0; i < 20; i++) g.feed.push_back("live: line " + std::to_string(i) + " -> ok");
        p.poll(200);
        CHECK("8 in one frame", c.out.size() == 8 && c.out.at(0).text == "live: line 0 -> ok" && last(c) == "live: line 7 -> ok");
        p.poll(216);
        p.poll(232);
        CHECK("the rest in the next frames, in order", c.out.size() == 20 && last(c) == "live: line 19 -> ok");
        p.poll(248);
        CHECK("then no more", c.out.size() == 20);
        CHECK("shown as they are logged, ink (and, closed, they are notify lines)", c.out.at(0).style == Style::kInk && c.out.at(0).notify_at == 200);
        // Debug tools off: nothing mirrored, nothing replayed when it comes on again
        p.resync();
        g.feed.push_back("live: while off -> ok");
        p.poll(300);
        CHECK("after a resync the next poll starts from now: what ran while off is not shown", c.out.size() == 20);
        g.feed.push_back("bridge#2: age adult -> ok");
        p.poll(316);
        CHECK("and what comes after is", last(c) == "bridge#2: age adult -> ok");
        // Debug tools off drops the requests that were waiting, too
        p.run("pos 1 2 3", true, 400);
        CHECK("one waiting", p.waiting() == 1);
        p.resync();
        CHECK("a resync forgets it", p.waiting() == 0);
    }
    // the room
    {
        g = Fake();
        Console c;
        cp::Pump p(c, host());
        g.room = CON_ROOM_IN;
        p.poll(1);
        CHECK("the room's bits reach the console (the Tab tags, the badge)", c.room == (unsigned)CON_ROOM_IN);
        g.room = 0;
        p.poll(2);
        CHECK("and go", c.room == 0);
    }
    // completion's names come from the host
    {
        g = Fake();
        Console c;
        cp::Pump p(c, host());
        c.toggle(0);
        c.set_view(100, 16);
        for (char ch : std::string("teleport ")) c.type((unsigned char)ch);
        c.key(Key::kTab, {}, 1);
        CHECK("Tab on a map argument asks the host for names", has(c, "   KokiriForest_Adult") && has(c, "   KokiriForest_Child") && has(c, "   Market_Child"));
        CHECK("and puts in what they share", c.line.text() == "teleport ");
        for (char ch : std::string("Ma")) c.type((unsigned char)ch);
        c.key(Key::kTab, {}, 1);
        CHECK("one name: in the line", c.line.text() == "teleport Market_Child ");
    }
    if (failures) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::puts("console_pump: all checks passed");
    return 0;
}
