// The editor's time of day (gpu/vk/vk_editor_time.h): frozen by default at 12:00 when none was set, at the last slider time otherwise, released on leaving with nothing restored,
// the box and the slider acting only while the editor is on, the text hh:mm.
#include "../gpu/vk/vk_editor_time.h"

#include <cstdio>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_time;

int main() {
    State s;
    CHECK("frozen by default", s.freeze);
    CHECK("12:00 when none was set", held_minutes(s) == 720 && held_seconds(s) == 43200);
    Call c = on_enter(&s);
    CHECK("entering applies and holds 12:00", c.make && c.freeze == 1 && c.seconds == 43200 && c.apply_now == 1 && c.line.find("12:00") != std::string::npos && c.line.find("no time was set") != std::string::npos);
    c = on_slider(&s, 18 * 60 + 30);
    CHECK("the slider sets at once and is kept", c.make && c.seconds == 66600 && c.apply_now == 1 && c.freeze == 1 && s.minutes == 1110);
    c = on_leave(&s);
    CHECK("leaving releases, restores nothing", c.make && c.freeze == 0 && c.apply_now == 0 && c.line.find("released") != std::string::npos && !s.on);
    c = on_enter(&s);
    CHECK("the next entry holds the last time set", c.make && c.seconds == 66600 && c.line.find("18:30") != std::string::npos && c.line.find("last time set") != std::string::npos);
    c = on_freeze_changed(&s, false);
    CHECK("the box off releases", c.make && c.freeze == 0 && c.line.find("released") != std::string::npos);
    c = on_slider(&s, 6 * 60);
    CHECK("the slider acts with the box off, once", c.make && c.freeze == 0 && c.apply_now == 1 && c.seconds == 21600);
    c = on_leave(&s);
    CHECK("leaving with the box off asks nothing", !c.make);
    c = on_enter(&s);
    CHECK("entering with the box off says so and asks nothing", !c.make && !c.line.empty());
    State off;
    CHECK("outside the editor nothing is asked", !on_slider(&off, 100).make && !on_freeze_changed(&off, false).make && !on_leave(&off).make);
    CHECK("slider clamps", on_slider(&off, -5).seconds == 0 && off.minutes == 0 && (on_slider(&off, 99999), off.minutes == 1439));
    CHECK("hh:mm", hhmm(0) == "00:00" && hhmm(1439) == "23:59" && hhmm(725) == "12:05");
    CHECK("tooltip names the cost", std::string(freeze_tooltip()).find("once a second") != std::string::npos);
    std::printf("PASS: the editor's time of day\n");
    return 0;
}
