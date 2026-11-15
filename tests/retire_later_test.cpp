// No game or GPU: the retirement rule of gpu/vk/retire_later.h, and the frame-stamped holders of vk_reactive.cpp,
// vk_fsr3_inputs.cpp and vk_temporal.cpp as they are written there (HOLDER_SOURCE).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <utility>
#include <vector>
#include "retire_later.h"

using Frees = std::vector<int>;
static Frees freed;

static void need(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); }
}

#ifdef HOLDER_SOURCE
static uint64_t frame = 0;
static uint64_t texture_frame_no() { return frame; }
static uint64_t retirement = 1, completed = 1;   // (the timeline past everything, until a case says otherwise)
static uint64_t vk_retirement_value() { return retirement; }
static uint64_t vk_timeline_completed() { return completed; }
namespace {
struct State { retire_later::Held<std::function<void()>> dead; };
State& st() { static State s; return s; }
// HOLDER_SOURCE
}
#endif

static void rule_cases() {
    need(retire_later::kFrameAge == 4, "frames are held for 4");
    need(!retire_later::frame_aged(14, 10) && retire_later::frame_aged(15, 10), "aged once more than 4 frames on");
    need(!retire_later::frame_aged(10, 10), "not aged the frame it was retired");
    need(!retire_later::value_reached(100, 0), "stamp 0 is never reached");
    need(!retire_later::value_reached(9, 10) && retire_later::value_reached(10, 10) && retire_later::value_reached(11, 10),
         "a value is reached at and past it");

    const auto record = [](int& id) { freed.push_back(id); };

    {   // nothing before its stamp is past, and exactly once after
        retire_later::Held<int> h;
        freed.clear();
        h.hold(10, 1, 1);
        h.free_aged(14, 1, record); need(freed.empty() && h.size() == 1, "kept at 4 frames");
        h.free_aged(15, 1, record); need(freed == Frees{1} && h.empty(), "freed at 5 frames");
        h.free_aged(100, 1, record); need(freed == Frees{1}, "freed once");
    }
    {
        retire_later::Held<int> h;
        freed.clear();
        h.hold(21, 1);
        h.free_reached(20, record); need(freed.empty(), "kept below its value");
        h.free_reached(21, record); need(freed == Frees{1} && h.empty(), "freed at its value");
        h.free_reached(99, record); need(freed == Frees{1}, "freed once");
    }
    {   // no ticket: held for good, except by free_all
        retire_later::Held<int> h;
        freed.clear();
        h.hold(0, 1);
        h.free_reached(UINT64_MAX, record); need(freed.empty() && h.size() == 1, "no ticket: kept");
        h.free_all(record); need(freed == Frees{1} && h.empty(), "free_all frees whatever the stamp");
    }
    {   // free_all skips no one
        retire_later::Held<int> h;
        freed.clear();
        h.hold(100, 1, 1); h.hold(100, 1, 2);
        h.free_aged(100, 1, record); need(freed.empty(), "not aged");
        h.free_all(record); need(freed == (Frees{1, 2}) && h.empty(), "all freed");
    }
    {   // order is swap-and-pop: [1 2 3 4], 1 and 2 due: 1 freed, 4 takes its slot (not due), 2 freed, 3 takes its slot
        retire_later::Held<int> h;
        freed.clear();
        h.hold(1, 1, 1); h.hold(1, 1, 2); h.hold(8, 1, 3); h.hold(8, 1, 4);
        h.free_aged(10, 1, record);
        need(freed == (Frees{1, 2}) && h.size() == 2, "due items in swap-and-pop order, the rest held");
        freed.clear();
        h.free_all(record);
        need(freed == (Frees{4, 3}), "the rest in swap-and-pop order");
    }
    {   // [1 2 3 4 5], 1..3 due: 1 freed (5 takes slot 0), 2 freed (4 takes slot 1), 3 freed (it is last)
        retire_later::Held<int> h;
        freed.clear();
        for (int i = 1; i <= 5; i++) h.hold(i <= 3 ? 1 : 8, 1, i);
        h.free_aged(10, 1, record);
        need(freed == (Frees{1, 2, 3}), "order with several due");
        freed.clear();
        h.free_all(record);
        need(freed == (Frees{5, 4}), "remaining in swap-and-pop order");
    }
    {   // a free that retires another item: the new one is held with its stamp, and the list stays whole
        retire_later::Held<int> h;
        freed.clear();
        h.hold(1, 1, 1); h.hold(1, 1, 2);
        h.free_aged(10, 1, [&](int& id) {
            freed.push_back(id);
            if (id == 1) h.hold(10, 1, 3);
        });
        need(freed == (Frees{1, 2}) && h.size() == 1, "a retirement made while freeing is held");
        h.free_aged(14, 1, record); need(freed.size() == 2, "and not freed before its age");
        h.free_aged(15, 1, record); need(freed == (Frees{1, 2, 3}) && h.empty(), "and freed after it");
    }
    {   // the list growing while an item is freed is safe
        retire_later::Held<int> h;
        freed.clear();
        h.hold(1, 1, 0);
        h.free_aged(10, 1, [&](int& id) {
            freed.push_back(id);
            for (int i = 1; i <= 100; i++) h.hold(10, 1, i);
        });
        need(freed == Frees{0} && h.size() == 100, "growth while freeing");
    }
    {   // a frame-stamped item waits for its timeline value as well as its frames, and never frees on a value of 0
        retire_later::Held<int> h;
        freed.clear();
        h.hold(10, 20, 1);
        h.free_aged(15, 19, record); need(freed.empty(), "aged, the timeline not past it: kept");
        h.free_aged(14, 20, record); need(freed.empty(), "the timeline past it, not aged: kept");
        h.free_aged(15, 20, record); need(freed == Frees{1} && h.empty(), "freed once both have passed");
        h.hold(10, 0, 2);
        h.free_aged(5000, UINT64_MAX, record); need(freed == Frees{1} && h.size() == 1, "no ticket: kept whatever its frames");
        h.free_all(record); need(freed == (Frees{1, 2}), "but by free_all");
    }
}

#ifdef HOLDER_SOURCE
static void holder_cases() {
    freed.clear();
    frame = 10;
    for (int i = 0; i < 3; i++) later([i] { freed.push_back(i); });
    frame = 14;
    free_dead(FREE_ARGS(false)); need(freed.empty(), "held through 4 frames");
    frame = 15;
    free_dead(FREE_ARGS(false)); need(freed == (Frees{0, 2, 1}), "freed after 5, in swap-and-pop order");
    free_dead(FREE_ARGS(false)); need(freed.size() == 3, "once");

    freed.clear();   // (each by the frame it was retired in)
    frame = 20; later([] { freed.push_back(1); });
    frame = 22; later([] { freed.push_back(2); });
    frame = 25; free_dead(FREE_ARGS(false)); need(freed == Frees{1}, "the earlier first");
    frame = 26; free_dead(FREE_ARGS(false)); need(freed == Frees{1}, "the later one not yet");
    frame = 27; free_dead(FREE_ARGS(false)); need(freed == (Frees{1, 2}), "the later one after its own age");

    freed.clear();   // (a free that retires another: it waits its own frames)
    frame = 30; later([] { later([] { freed.push_back(9); }); freed.push_back(8); });
    frame = 35; free_dead(FREE_ARGS(false)); need(freed == Frees{8}, "what was retired while freeing waits");
    frame = 39; free_dead(FREE_ARGS(false)); need(freed == Frees{8}, "and is not freed at 4 frames");
    frame = 40; free_dead(FREE_ARGS(false)); need(freed == (Frees{8, 9}) && st().dead.empty(), "and is freed after 5 frames");
    freed.clear();   // (and for the timeline value that followed it: tests/test_async_safe_frees.py runs the same on its own clock)
    frame = 50, retirement = 7, completed = 6; later([] { freed.push_back(5); });
    frame = 60; free_dead(FREE_ARGS(false)); need(freed.empty(), "aged, the timeline not past it: kept");
    completed = 7; free_dead(FREE_ARGS(false)); need(freed == Frees{5} && st().dead.empty(), "freed once the timeline is past it");
    retirement = 1, completed = 1;
#ifdef HAS_ALL
    freed.clear();
    frame = 70; later([] { freed.push_back(7); }); later([] { freed.push_back(8); });
    free_dead(true); need(freed == (Frees{7, 8}) && st().dead.empty(), "all: freed at once");
#endif
}
#endif

int main() {
    rule_cases();
#ifdef HOLDER_SOURCE
    holder_cases();
#endif
    std::puts("ok");
}
