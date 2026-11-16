// The Ray tracing: show switch's rules (gpu/vk/rt_toggle.h), run on invented values. tests/test_rt_toggle.py builds and runs this.
// No Vulkan, no game.
#include "../gpu/vk/rt_toggle.h"

#include <cstdio>
#include <initializer_list>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rt = mkwvk::rt;

int main() {
    // hidden: only with a part on and the row Off
    for (int parts : {1, 2, 4, 8, 15}) {
        CHECK("shown: the traced picture", !rt::hidden(parts, 1));
        CHECK("hidden: the game's own", rt::hidden(parts, 0));
    }
    CHECK("no part on, row on: nothing to hide", !rt::hidden(0, 1));
    CHECK("no part on, row off: nothing to hide, the switch costs nothing", !rt::hidden(0, 0));
    // the key
    CHECK("flip to hidden", rt::flipped(15, 1) == 0);
    CHECK("flip back", rt::flipped(15, 0) == 1);
    CHECK("no part on: the key changes nothing", rt::flipped(0, 1) == 1 && rt::flipped(0, 0) == 0);
    int shown = 1;
    for (int i = 0; i < 5; i++) shown = rt::flipped(4, shown);
    CHECK("five presses", shown == 0);
    // the log's change detector: shown before the first call
    CHECK("first call, shown: no change", !rt::changed(1));
    CHECK("off is a change", rt::changed(0));
    CHECK("off again is not", !rt::changed(0));
    CHECK("any non-zero is on", rt::changed(7));
    CHECK("on again is not", !rt::changed(1));
    std::puts("ok");
    return 0;
}
