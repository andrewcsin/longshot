// The map editor's look (gpu/vk/vk_editor_look.h): a press over the picture starts a look, over the panel or with no pointer does not, the host's look ends it, a press
// while one is under way asks for nothing more, no pick while looking, the ask lapses when the host ignores it, the editor off resets everything, text fields swallow the keys.
#include "../gpu/vk/vk_editor_look.h"

#include <cstdio>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_look;

static Input over_picture() {
    Input in;
    in.editor_on = true, in.right_pressed = true, in.pointer_have = true;
    return in;
}

int main() {
    State s;
    // a press over the picture asks the host
    CHECK("ask", step(&s, over_picture()) == Action::kAsk && s.asked && !picking_allowed(s));
    // (no second ask while one waits)
    CHECK("one ask", step(&s, over_picture()) == Action::kNone);
    // the host takes it: a look is under way, the ask is spent, picking is blocked
    Input looking = over_picture();
    looking.right_pressed = false, looking.pointer_have = false, looking.host_looking = true;
    CHECK("looking", step(&s, looking) == Action::kNone && s.looking && !s.asked && !picking_allowed(s));
    // a press while looking asks for nothing
    looking.right_pressed = true;
    CHECK("no ask while looking", step(&s, looking) == Action::kNone);
    // the host ends the look at the release: the state follows, picking is back
    Input released;
    released.editor_on = true, released.pointer_have = true;
    CHECK("released", step(&s, released) == Action::kNone && !s.looking && picking_allowed(s));
    // a press over the panel does not start one
    State p;
    Input panel = over_picture();
    panel.over_panel = true;
    CHECK("over the panel", step(&p, panel) == Action::kNone && !p.asked && picking_allowed(p));
    // a press with no pointer (the cursor outside the window) does not
    Input outside = over_picture();
    outside.pointer_have = false;
    CHECK("no pointer", step(&p, outside) == Action::kNone && !p.asked);
    // no press, no ask
    Input none;
    none.editor_on = true, none.pointer_have = true;
    CHECK("no press", step(&p, none) == Action::kNone);
    // the host ignores an ask (the button was up already): the editor stops waiting and can ask again
    State q;
    CHECK("ask again", step(&q, over_picture()) == Action::kAsk);
    Input idle;
    idle.editor_on = true, idle.pointer_have = true;
    for (int i = 0; i < kFramesToWait + 1; i++) step(&q, idle);
    CHECK("lapsed", !q.asked && picking_allowed(q));
    CHECK("asks again", step(&q, over_picture()) == Action::kAsk);
    // the editor off resets everything, even a look under way
    State r;
    step(&r, over_picture());
    Input off;
    off.editor_on = false, off.host_looking = true;
    CHECK("editor off", step(&r, off) == Action::kNone && !r.asked && !r.looking && picking_allowed(r));
    // the text fields swallow the camera keys
    CHECK("keys", camera_key_allowed(false) && !camera_key_allowed(true));
    std::puts("ok");
    return 0;
}
