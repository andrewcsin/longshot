// The Link's colours page's maths and picker (gpu/vk/look_picker.h): HSV and RGB, the hex box, the lightness warnings, the presets,
// the state machine every input of the page goes through, and the rule that decides when the renderer is told. No ImGui, no Vulkan.
// tests/test_link_look_picker.py
#include "../gpu/vk/look_picker.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>

using namespace mkwvk::look_picker;

static int failures = 0, checks = 0;
#define CHECK(x)                                                    \
    do {                                                            \
        checks++;                                                   \
        if (!(x)) {                                                 \
            failures++;                                             \
            std::printf("FAIL line %d: %s\n", __LINE__, #x);        \
        }                                                           \
    } while (0)
static bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

// ---- HSV and RGB ----
static void test_round_trips() {
    // (every channel on steps of 17: 4096 colours, each through HSV and back)
    int bad = 0;
    for (int r = 0; r < 256; r += 17)
        for (int g = 0; g < 256; g += 17)
            for (int b = 0; b < 256; b += 17) {
                const Rgb in{r, g, b};
                const Rgb out = to_rgb(to_hsv(in, 123.0f));
                bad += out.r != r || out.g != g || out.b != b;
            }
    CHECK(bad == 0);
    // (the six sectors' edges: the pure colours at 0, 60, 120, 180, 240 and 300 degrees, and 360 is red again)
    const struct { float h; int rgb; } edges[] = {{0, 0xFF0000}, {60, 0xFFFF00}, {120, 0x00FF00},
                                                  {180, 0x00FFFF}, {240, 0x0000FF}, {300, 0xFF00FF}};
    for (const auto& e : edges) {
        CHECK(pack(to_rgb({e.h, 1, 1})) == e.rgb);
        const Hsv back = to_hsv(unpack(e.rgb));
        CHECK(near(back.h, e.h) && near(back.s, 1) && near(back.v, 1));
    }
    CHECK(pack(to_rgb({360, 1, 1})) == 0xFF0000);
    CHECK(pack(to_rgb({-60, 1, 1})) == 0xFF00FF);
    CHECK(pack(to_rgb({720 + 120, 1, 1})) == 0x00FF00);
    // (just inside each sector's far edge, the colour has not moved on to the next)
    CHECK(unpack(pack(to_rgb({59.9f, 1, 1}))).g == 255 && unpack(pack(to_rgb({59.9f, 1, 1}))).b == 0);
    CHECK(unpack(pack(to_rgb({179.9f, 1, 1}))).b == 255);
    // (a grid of HSV values comes back within a degree of its hue)
    int off = 0;
    for (float h = 0; h < 360; h += 7.5f)
        for (float s = 0.25f; s <= 1.0f; s += 0.25f)
            for (float v = 0.25f; v <= 1.0f; v += 0.25f) {
                const Hsv back = to_hsv(to_rgb({h, s, v}));
                float dh = std::fabs(back.h - h);
                dh = std::min(dh, 360 - dh);
                off += dh > 1.0f;
            }
    CHECK(off == 0);
    // (a known colour: the mockup's #1FA67A is H 160, S 81 %, V 65 %)
    const Hsv teal = to_hsv(unpack(0x1FA67A));
    CHECK(near(teal.h, 160.44f, 0.01f) && near(teal.s, 0.8133f, 0.001f) && near(teal.v, 0.6510f, 0.001f));
    CHECK(pack(unpack(0x1FA67A)) == 0x1FA67A && unpack(0x1FA67A).g == 0xA6);
}

static void test_greys_keep_the_hue() {
    for (const int grey : {0x000000, 0x808080, 0xFFFFFF, 0x0F0F0F}) {
        const Hsv h = to_hsv(unpack(grey), 200.0f);
        CHECK(h.h == 200.0f && h.s == 0);
    }
    CHECK(to_hsv(unpack(0x000000), 77).v == 0);
    CHECK(near(to_hsv(unpack(0xFFFFFF), 77).v, 1));
    CHECK(near(to_hsv(unpack(0x808080)).v, 0.502f, 0.001f));
    // (a saturation of 0 is a grey, whatever the hue)
    for (const float h : {0.0f, 90.0f, 200.0f, 359.0f}) CHECK(pack(to_rgb({h, 0, 0.5f})) == 0x808080);
    CHECK(pack(to_rgb({123, 0.7f, 0})) == 0x000000);
    CHECK(pack(to_rgb({123, 0, 1})) == 0xFFFFFF);
    // (and a colour that is nearly grey keeps its own hue)
    CHECK(near(to_hsv(unpack(0x808081), 5).h, 240, 0.01f));
}

// ---- the hex box and the options file ----
static void test_hex() {
    int rgb = -7;
    for (const char* ok : {"#1FA67A", "1FA67A", "1fa67a", "#1fA67a", "  #1FA67A", "1FA67A  ", "\t#1FA67A\n", " 1FA67A\r\n"}) {
        rgb = -7;
        CHECK(parse_hex(ok, &rgb) == kHexOk && rgb == 0x1FA67A);
    }
    rgb = -7;
    CHECK(parse_hex("#000000", &rgb) == kHexOk && rgb == 0);
    CHECK(parse_hex("FFFFFF", &rgb) == kHexOk && rgb == 0xFFFFFF);
    // (six digits only: #abc is refused, as every other length; each refusal says why and leaves the answer alone)
    rgb = -7;
    CHECK(parse_hex("#abc", &rgb) == kHexLength && rgb == -7);
    CHECK(parse_hex("abc", &rgb) == kHexLength);
    CHECK(parse_hex("#1FA67", &rgb) == kHexLength);
    CHECK(parse_hex("#1FA67AB", &rgb) == kHexLength);
    CHECK(parse_hex("##1FA67A", &rgb) == kHexLength);
    CHECK(parse_hex("0x1FA67A", &rgb) == kHexLength);
    CHECK(parse_hex("1FA6 7A", &rgb) == kHexLength);   // (a space inside makes seven)
    CHECK(parse_hex("1FA 67", &rgb) == kHexDigit);     // (six characters, one of them a space)
    CHECK(parse_hex("#GGGGGG", &rgb) == kHexDigit);
    CHECK(parse_hex("12345G", &rgb) == kHexDigit);
    CHECK(parse_hex("-1FA67", &rgb) == kHexDigit);
    CHECK(parse_hex("", &rgb) == kHexEmpty);
    CHECK(parse_hex("   ", &rgb) == kHexEmpty);
    CHECK(parse_hex("#", &rgb) == kHexEmpty);
    CHECK(parse_hex(" # ", &rgb) == kHexEmpty);
    CHECK(parse_hex(nullptr, &rgb) == kHexEmpty);
    CHECK(rgb == -7);
    char text[8];
    format_hex(0x1FA67A, text);
    CHECK(!std::strcmp(text, "#1FA67A"));
    format_hex(0, text);
    CHECK(!std::strcmp(text, "#000000"));
    format_hex(0xFFFFFF, text);
    CHECK(!std::strcmp(text, "#FFFFFF"));
    format_hex(0x00000F, text);
    CHECK(!std::strcmp(text, "#00000F"));
    // (what the box shows always parses back)
    int bad = 0;
    for (int v = 0; v <= 0xFFFFFF; v += 4099) {
        format_hex(v, text);
        int back = -1;
        bad += parse_hex(text, &back) != kHexOk || back != v;
    }
    CHECK(bad == 0);
}

static void test_ini_value() {
    // (link_tunic=RRGGBB; off the game's own; a bad value is read as off)
    char text[8];
    format_ini(kGameColour, text);
    CHECK(!std::strcmp(text, "off"));
    format_ini(0x1FA67A, text);
    CHECK(!std::strcmp(text, "1FA67A"));
    format_ini(0x0000FF, text);
    CHECK(!std::strcmp(text, "0000FF"));
    format_ini(0, text);
    CHECK(!std::strcmp(text, "000000"));
    IniValue v = parse_ini("1FA67A\n");
    CHECK(v.ok && v.rgb == 0x1FA67A);
    v = parse_ini("off\n");
    CHECK(v.ok && v.rgb == kGameColour);
    v = parse_ini("OFF");
    CHECK(v.ok && v.rgb == kGameColour);
    v = parse_ini("");
    CHECK(v.ok && v.rgb == kGameColour);   // (the environment's empty: the game's own)
    v = parse_ini("  \r\n");
    CHECK(v.ok && v.rgb == kGameColour);
    v = parse_ini("#1fa67a");
    CHECK(v.ok && v.rgb == 0x1FA67A);
    for (const char* bad : {"1FA67", "1FA67AB", "GGGGGG", "red", "-1", "0x1FA67A", "1", "off off", "of", "none", "#abc"}) {
        v = parse_ini(bad);
        CHECK(!v.ok && v.rgb == kGameColour);
    }
    v = parse_ini(nullptr);
    CHECK(v.ok && v.rgb == kGameColour);
    // (a colour written is the colour read: every steps of 4099 of the whole range, and the game's own)
    int wrong = 0;
    for (int c = kGameColour; c <= 0xFFFFFF; c += c < 0 ? 1 : 4099) {
        format_ini(c, text);
        const IniValue back = parse_ini(text);
        wrong += !back.ok || back.rgb != c;
    }
    CHECK(wrong == 0);
}

// ---- the lightness warnings ----
static void test_lightness() {
    CHECK(near(lightness(0x000000), 0, 0.01f));
    CHECK(near(lightness(0xFFFFFF), 100, 0.01f));
    CHECK(near(lightness(0x808080), 53.585f, 0.01f));
    CHECK(near(lightness(0x1A1A1A), 9.263f, 0.01f));
    CHECK(near(lightness(0x1F1F1F), 11.758f, 0.01f));
    CHECK(near(lightness(0xEEEEEE), 94.098f, 0.01f));
    CHECK(near(lightness(0xF2F2F2), 95.494f, 0.01f));
    CHECK(near(lightness(0x1FA67A), 60.752f, 0.01f));
    CHECK(near(lightness(0xFF0000), 53.241f, 0.01f));
    CHECK(near(lightness(0x00FF00), 87.735f, 0.01f));
    CHECK(near(lightness(0x0000FF), 32.297f, 0.01f));
    CHECK(lightness_class(0x000000) == kTooDark);
    CHECK(lightness_class(0x0A0A0A) == kTooDark);
    CHECK(lightness_class(0x1A1A1A) == kTooDark);    // (9.3: below 10)
    CHECK(lightness_class(0x1F1F1F) == kLightnessOk); // (11.8)
    CHECK(lightness_class(0x808080) == kLightnessOk);
    CHECK(lightness_class(0x1FA67A) == kLightnessOk);
    CHECK(lightness_class(0xF0F0F0) == kLightnessOk); // (94.8)
    CHECK(lightness_class(0xF2F2F2) == kTooBright);   // (95.5: above 95)
    CHECK(lightness_class(0xF5F5F5) == kTooBright);
    CHECK(lightness_class(0xFFFFFF) == kTooBright);
    CHECK(lightness_class(kGameColour) == kLightnessOk);   // (the game's own is never warned about)
    CHECK(lightness_percent(0x1A1A1A) == 9 && lightness_percent(0xF2F2F2) == 95 && lightness_percent(0x000000) == 0 &&
          lightness_percent(0xFFFFFF) == 100);
    CHECK(kDarkBelow == 10 && kBrightAbove == 95);
}

// ---- the presets ----
static void test_presets() {
    CHECK(kPresetCount >= 13);   // (the game's own and at least twelve named colours)
    CHECK(kPresetCount == kPresetColumns * kPresetRows);   // (the grid is full)
    CHECK(kPresets[0].rgb == kGameColour && !std::strcmp(kPresets[0].name, "Game's own"));
    std::set<std::string> names;
    std::set<int> colours;
    int bad_hex = 0, warned = 0;
    for (int i = 0; i < kPresetCount; i++) {
        const Preset& p = kPresets[i];
        CHECK(p.name && *p.name);
        names.insert(p.name);
        colours.insert(p.rgb);
        if (i == 0) continue;
        char text[8];
        int back = -1;
        CHECK(p.rgb >= 0 && p.rgb <= 0xFFFFFF);
        format_hex(p.rgb, text);
        bad_hex += parse_hex(text, &back) != kHexOk || back != p.rgb;
        warned += lightness_class(p.rgb) != kLightnessOk;   // (no preset needs a warning)
    }
    CHECK((int)names.size() == kPresetCount);    // (unique names)
    CHECK((int)colours.size() == kPresetCount);  // (and unique colours)
    CHECK(bad_hex == 0 && warned == 0);
    for (const char* want : {"Zora blue", "Goron red", "Pink", "Purple", "White", "Black", "Gold"}) CHECK(names.count(want) == 1);
    CHECK(preset_index(kGameColour) == 0);
    CHECK(preset_index(0x2E6FD0) > 0 && !std::strcmp(kPresets[preset_index(0x2E6FD0)].name, "Zora blue"));
    CHECK(preset_index(0x123456) == -1);
    for (int i = 0; i < kPresetCount; i++) CHECK(preset_index(kPresets[i].rgb) == i);
}

// ---- the picker ----
static Picker opened(int colour, int parts = 1) {
    Picker p;
    int colours[kMaxParts];
    for (int i = 0; i < kMaxParts; i++) colours[i] = i == 0 ? colour : kGameColour;
    open_picker(p, colours, parts);
    return p;
}
static Input pad(int dx, int dy = 0) {
    Input in;
    in.dx = dx, in.dy = dy;
    return in;
}

static void test_open() {
    Picker p = opened(kGameColour);
    CHECK(p.parts == 1 && p.part == 0 && p.colour[0] == kGameColour && p.before[0] == kGameColour && p.cursor == 0);
    CHECK(!p.compare && live_colour(p, 0) == kGameColour);
    p = opened(0x2E6FD0);
    CHECK(p.colour[0] == 0x2E6FD0 && p.before[0] == 0x2E6FD0);
    CHECK(p.cursor == preset_index(0x2E6FD0) && p.cursor > 0);   // (the cursor on its swatch)
    CHECK(pack(to_rgb(p.hsv[0])) == 0x2E6FD0);
    p = opened(0x123456);
    CHECK(p.cursor == 0 && pack(to_rgb(p.hsv[0])) == 0x123456);   // (no swatch of that colour: the first)
    p = opened(0x7F7F7F);
    CHECK(p.hsv[0].s == 0);
    // (parts: as many as the page lists, at most kMaxParts)
    int colours[kMaxParts] = {1, 2, 3, 4, 5, 6, 7, 8};
    open_picker(p, colours, 99);
    CHECK(p.parts == kMaxParts);
    open_picker(p, colours, 0);
    CHECK(p.parts == 1);
}

static void test_nothing_changes() {
    Picker p = opened(0x2E6FD0);
    const Picker was = p;
    Result r = feed(p, Input{});
    CHECK(!r.changed && !r.close && !r.edit_hex);
    CHECK(p.colour[0] == was.colour[0] && p.cursor == was.cursor && p.part == was.part);
    Input in;
    in.dt = 0.016f;
    r = feed(p, in);   // (time passing alone)
    CHECK(!r.changed && p.colour[0] == was.colour[0]);
    in = Input{};
    in.hue_dir = 1, in.held_x = 1, in.held_y = -1, in.shift = true;   // (directions held, but no time passes)
    r = feed(p, in);
    CHECK(!r.changed && !r.smooth && p.colour[0] == was.colour[0]);
    in = Input{};
    in.dt = 0.1f, in.held_x = 1, in.held_y = 1;   // (the arrows held with neither Shift nor L3: the cursor's, not the square's)
    r = feed(p, in);
    CHECK(!r.changed && !r.smooth && p.colour[0] == was.colour[0]);
}

static void test_dpad_cursor() {
    Picker p = opened(kGameColour);
    Result r = feed(p, pad(1));
    CHECK(p.cursor == 1 && !r.changed);   // (a step moves the cursor; it does not use the swatch)
    CHECK(p.colour[0] == kGameColour);
    feed(p, pad(-1));
    CHECK(p.cursor == 0);
    feed(p, pad(-1));
    CHECK(p.cursor == kPresetCount - 1);   // (the list is one ring: left from the first is the last)
    feed(p, pad(1));
    CHECK(p.cursor == 0);
    // (down a row, the column kept)
    for (int i = 0; i < 3; i++) feed(p, pad(1));
    CHECK(p.cursor == 3);
    feed(p, pad(0, 1));
    CHECK(p.cursor == 3 + kPresetColumns);
    feed(p, pad(0, 1));   // (past the last row: the hex box)
    CHECK(p.cursor == kHexCell);
    feed(p, pad(1));      // (left and right do nothing on the box: the caret is the text field's)
    CHECK(p.cursor == kHexCell);
    feed(p, pad(0, 1));   // (and on round to the first row, the column it left)
    CHECK(p.cursor == 3);
    feed(p, pad(0, -1));  // (up from the first row: the box again)
    CHECK(p.cursor == kHexCell);
    feed(p, pad(0, -1));  // (and up from it: the last row, the column kept)
    CHECK(p.cursor == 3 + kPresetColumns);
    feed(p, pad(0, -1));
    CHECK(p.cursor == 3);
    // (every swatch is reached by D-pad steps alone)
    p = opened(kGameColour);
    std::set<int> seen;
    for (int i = 0; i < kPresetCount; i++) seen.insert(p.cursor), feed(p, pad(1));
    CHECK((int)seen.size() == kPresetCount);
}

static void test_use_and_click() {
    Picker p = opened(kGameColour);
    feed(p, pad(1));
    Input use;
    use.use = true;
    Result r = feed(p, use);
    CHECK(r.changed && p.colour[0] == kPresets[1].rgb && !r.close);
    CHECK(pack(to_rgb(p.hsv[0])) == kPresets[1].rgb);   // (the square and the bar follow it)
    r = feed(p, use);   // (the same again: nothing changed)
    CHECK(!r.changed);
    feed(p, pad(-1));   // (the game's own)
    r = feed(p, use);
    CHECK(r.changed && p.colour[0] == kGameColour);
    // (A on the hex box does not choose a colour: it asks for the text field)
    feed(p, pad(0, 1));
    feed(p, pad(0, 1));
    CHECK(p.cursor == kHexCell);
    r = feed(p, use);
    CHECK(r.edit_hex && !r.changed);
    // (a click on a swatch: the cursor goes there and the swatch is used)
    Input click;
    click.click_swatch = 5;
    r = feed(p, click);
    CHECK(r.changed && p.cursor == 5 && p.colour[0] == kPresets[5].rgb);
    click.click_swatch = kPresetCount + 3;   // (not a swatch: ignored)
    p.cursor = 2;
    r = feed(p, click);
    CHECK(!r.changed && p.cursor == 2);
    // (Tab: the hex box)
    Input tab;
    tab.hex_focus = true;
    r = feed(p, tab);
    CHECK(r.edit_hex && p.cursor == kHexCell);
}

// (seconds of a direction held at 60 frames a second until the square's saturation (axis 0) or value (1) has crossed its range, or the
// hue (2) has gone once round)
static float seconds_to_sweep(int axis) {
    Picker p = opened(0x2E6FD0);
    p.hsv[0] = axis == 2 ? Hsv{0, 0.8f, 0.8f} : Hsv{200, axis == 0 ? 0.0f : 0.8f, axis == 1 ? 0.0f : 0.8f};
    Input in;
    in.dt = 1.0f / 60;
    in.shift = true;
    in.held_x = axis == 0, in.held_y = axis == 1 ? -1 : 0, in.hue_dir = axis == 2;
    float total = 0, t = 0;
    for (; t < 10 && total < (axis == 2 ? 360.0f : 1.0f) - 0.002f; t += in.dt) {
        const Hsv before = p.hsv[0];
        feed(p, in);
        float d = axis == 0 ? p.hsv[0].s - before.s : axis == 1 ? p.hsv[0].v - before.v : p.hsv[0].h - before.h;
        if (d < -180) d += 360;
        total += d;
    }
    return t;
}

static void test_held_directions_move_in_the_square() {
    Picker p = opened(0x2E6FD0);
    const Hsv start = p.hsv[0];
    Input in;
    in.shift = true;   // (Shift and the arrows: the square, as L3 does for the D-pad)
    in.dt = 0.1f;
    in.held_x = 1;     // (right: more colour)
    Result r = feed(p, in);
    CHECK(r.changed && r.smooth && p.hsv[0].s > start.s && near(p.hsv[0].h, start.h));
    const float after_right = p.hsv[0].s;
    in.held_x = -1;    // (left: greyer)
    feed(p, in);
    feed(p, in);
    CHECK(p.hsv[0].s < after_right);
    in = Input{};
    in.shift = true, in.dt = 0.1f;
    in.held_y = -1;    // (up: brighter)
    const float v0 = p.hsv[0].v;
    feed(p, in);
    CHECK(p.hsv[0].v > v0);
    in.held_y = 1;     // (down: darker)
    feed(p, in);
    feed(p, in);
    CHECK(p.hsv[0].v < v0);
    CHECK(p.colour[0] == pack(to_rgb(p.hsv[0])));
    // (the end of the square holds: a held direction never goes past it)
    in = Input{};
    in.shift = true, in.dt = 0.1f, in.held_x = 1, in.held_y = -1;
    for (int i = 0; i < 100; i++) feed(p, in);
    CHECK(near(p.hsv[0].s, 1) && near(p.hsv[0].v, 1));
    in.held_x = -1, in.held_y = 1;
    for (int i = 0; i < 100; i++) feed(p, in);
    CHECK(near(p.hsv[0].s, 0) && near(p.hsv[0].v, 0));
    CHECK(p.colour[0] == 0x000000);
    CHECK(near(p.hsv[0].h, start.h));   // (and the hue is still there when the colour is black)
    // (a tap is a fine step: one frame moves under 1 %; and it is the same in a long frame as in a short one, no jump)
    Picker tap = opened(0x2E6FD0), slow = opened(0x2E6FD0), quick = opened(0x2E6FD0);
    in = Input{};
    in.shift = true, in.held_x = -1, in.dt = 1.0f / 60;
    feed(tap, in);
    CHECK(start.s - tap.hsv[0].s > 0 && start.s - tap.hsv[0].s < 0.01f);
    in.dt = 5.0f;
    feed(slow, in);
    in.dt = 0.1f;
    feed(quick, in);
    CHECK(near(slow.hsv[0].s, quick.hsv[0].s));
    // (the longer it is held the faster it goes: a whole sweep of the square takes between a half and two seconds, the hue's whole circle too)
    for (int axis = 0; axis < 3; axis++) {
        const float t = seconds_to_sweep(axis);
        CHECK(t > 0.5f && t < 2.0f);
    }
    // (let go, it starts slow again; and so it does turned the other way)
    Picker q = opened(kGameColour);
    q.hsv[0] = {200, 0.0f, 0.5f};
    in = Input{};
    in.shift = true, in.held_x = 1, in.dt = 1.0f / 60;
    for (int i = 0; i < 40; i++) feed(q, in);
    const float fast = q.hsv[0].s;
    feed(q, in);
    const float one_fast_frame = q.hsv[0].s - fast;
    CHECK(one_fast_frame > 0.01f);   // (a frame at speed: well over a tap's)
    in.held_x = 0;
    feed(q, in);
    in.held_x = 1;
    const float before = q.hsv[0].s;
    feed(q, in);
    CHECK(q.hsv[0].s - before < 0.01f);
    for (int i = 0; i < 40; i++) feed(q, in);
    in.held_x = -1;
    const float turned = q.hsv[0].s;
    feed(q, in);
    CHECK(turned - q.hsv[0].s < 0.01f);
    // (from the game's own: the first move makes a colour of the picker's start)
    p = opened(kGameColour);
    in = Input{};
    in.shift = true, in.dt = 0.1f, in.held_x = 1;
    r = feed(p, in);
    CHECK(r.changed && p.colour[0] != kGameColour && r.smooth);
}

static void test_hue_turns() {
    Picker p = opened(0xC8321E);   // (red, hue about 7)
    const float h0 = p.hsv[0].h;
    Input in;
    in.dt = 0.1f, in.hue_dir = 1;   // (RT)
    Result r = feed(p, in);
    CHECK(r.changed && r.smooth && near(p.hsv[0].h, h0 + kHueSlow * 0.1f, 0.01f) && near(p.hsv[0].s, to_hsv(unpack(0xC8321E)).s));
    in.hue_dir = -1;   // (LT: the other way starts slow again, then speeds up)
    feed(p, in);
    feed(p, in);
    const float second = kHueSlow + (kHueFast - kHueSlow) * (0.1f / kRampTime);
    CHECK(near(p.hsv[0].h, wrap_hue(h0 + kHueSlow * 0.1f - kHueSlow * 0.1f - second * 0.1f), 0.01f));
    // (it goes round: 350 degrees and more is past 0, and a little under 0 is just under 360)
    p = opened(kGameColour);
    p.hsv[0] = {350, 0.8f, 0.8f};
    in = Input{};
    in.dt = 0.1f, in.hue_dir = 1;
    for (int i = 0; i < 5; i++) feed(p, in);
    CHECK(p.hsv[0].h >= 0 && p.hsv[0].h < 100);
    p.hsv[0] = {1, 0.8f, 0.8f};
    in = Input{};
    in.dt = 0.1f, in.hue_dir = -1;
    feed(p, in);
    CHECK(p.hsv[0].h > 300 && p.hsv[0].h < 360);
    // (grey: the hue still turns, though the colour does not change: no change is told)
    p = opened(0x808080);
    p.hsv[0].h = 40;
    in = Input{};
    in.dt = 0.1f, in.hue_dir = 1;
    r = feed(p, in);
    CHECK(!r.changed && r.smooth && p.hsv[0].h > 40 && p.colour[0] == 0x808080);
    // (and that hue is the one the next colour has)
    in = Input{};
    in.shift = true, in.dt = 0.1f, in.held_x = 1;
    const float hue = p.hsv[0].h;
    feed(p, in);
    CHECK(near(p.hsv[0].h, hue) && p.colour[0] != 0x808080);
}

static void test_pointer() {
    Picker p = opened(0x2E6FD0);
    Input in;
    in.square_on = true, in.square_x = 0.25f, in.square_y = 0.5f;
    Result r = feed(p, in);
    CHECK(r.changed && r.smooth && near(p.hsv[0].s, 0.25f) && near(p.hsv[0].v, 0.5f));
    in.square_x = 7, in.square_y = -3;   // (dragged outside: held to the square's edge)
    feed(p, in);
    CHECK(near(p.hsv[0].s, 1) && near(p.hsv[0].v, 1));
    in.square_x = -1, in.square_y = 2;
    feed(p, in);
    CHECK(near(p.hsv[0].s, 0) && near(p.hsv[0].v, 0));
    in = Input{};
    in.bar_on = true, in.bar_y = 0.5f;   // (the bar: red at the top, round to red at the foot)
    feed(p, in);
    CHECK(near(p.hsv[0].h, 180));
    in.bar_y = 0;
    feed(p, in);
    CHECK(near(p.hsv[0].h, 0));
    in.bar_y = 1;
    feed(p, in);
    CHECK(p.hsv[0].h < 360 && p.hsv[0].h > 359);
    in.bar_y = -5;
    feed(p, in);
    CHECK(near(p.hsv[0].h, 0));
    // (the wheel turns the hue; with Shift the brightness)
    p = opened(0x2E6FD0);
    p.hsv[0] = {100, 0.5f, 0.5f};
    in = Input{};
    in.wheel = 2;
    r = feed(p, in);
    CHECK(near(p.hsv[0].h, 100 + 2 * kWheelHue) && near(p.hsv[0].s, 0.5f) && near(p.hsv[0].v, 0.5f) && r.changed);
    in.wheel = -4;
    feed(p, in);
    CHECK(near(p.hsv[0].h, 100 - 2 * kWheelHue));
    in = Input{};
    in.wheel = 3, in.shift = true;
    const float h = p.hsv[0].h;
    feed(p, in);
    CHECK(near(p.hsv[0].v, 0.5f + 3 * kWheelValue) && near(p.hsv[0].h, h));
    in.wheel = -100;
    feed(p, in);
    CHECK(near(p.hsv[0].v, 0));
}

static void test_hex_applied() {
    Picker p = opened(kGameColour);
    Input in;
    in.hex_rgb = 0x1FA67A;
    Result r = feed(p, in);
    CHECK(r.changed && p.colour[0] == 0x1FA67A && pack(to_rgb(p.hsv[0])) == 0x1FA67A && !r.smooth);
    r = feed(p, in);   // (the same colour again)
    CHECK(!r.changed);
    in.hex_rgb = 0x000000;   // (black, and a hex of 000000 is a colour: not the game's own, not "none")
    r = feed(p, in);
    CHECK(r.changed && p.colour[0] == 0x000000);
    in.hex_rgb = 0x808080;
    p.hsv[0].h = 222;
    feed(p, in);
    CHECK(near(p.hsv[0].h, 222) && p.hsv[0].s == 0 && p.colour[0] == 0x808080);   // (a grey keeps the hue the picker had)
}

static void test_reset() {
    Picker p = opened(0x2E6FD0);
    feed(p, pad(1));
    Input in;
    in.reset = true;
    Result r = feed(p, in);
    CHECK(r.changed && p.colour[0] == kGameColour && p.cursor == 0 && !r.close);
    r = feed(p, in);   // (already the game's own)
    CHECK(!r.changed);
    CHECK(p.before[0] == 0x2E6FD0);   // (B can still go back to it)
}

static void test_compare() {
    Picker p = opened(0x2E6FD0);
    Input in;
    in.compare = true;
    Result r = feed(p, in);
    CHECK(r.changed && p.compare && live_colour(p, 0) == kGameColour && p.colour[0] == 0x2E6FD0 && !r.smooth);
    r = feed(p, in);   // (held: nothing more)
    CHECK(!r.changed && live_colour(p, 0) == kGameColour);
    in.compare = false;
    r = feed(p, in);
    CHECK(r.changed && !p.compare && live_colour(p, 0) == 0x2E6FD0);
    r = feed(p, in);
    CHECK(!r.changed);
    // (held over a game's own colour: nothing to show, nothing told)
    p = opened(kGameColour);
    in.compare = true;
    r = feed(p, in);
    CHECK(!r.changed && p.compare);
    // (every part shows its game colour while it is held)
    p = opened(0x2E6FD0, 3);
    p.colour[1] = 0xC8321E, p.colour[2] = 0x7A2FBF;
    r = feed(p, in);
    CHECK(live_colour(p, 0) == kGameColour && live_colour(p, 1) == kGameColour && live_colour(p, 2) == kGameColour);
    // (a colour picked while it is held is picked: the picture shows the game's until X is let go)
    in = Input{};
    in.compare = true, in.hex_rgb = 0x123456;
    feed(p, in);
    CHECK(p.colour[0] == 0x123456 && live_colour(p, 0) == kGameColour);
    in.compare = false, in.hex_rgb = -2;
    feed(p, in);
    CHECK(live_colour(p, 0) == 0x123456);
}

static void test_cancel_and_keep() {
    Picker p = opened(0x2E6FD0);
    Input in;
    in.hex_rgb = 0x1FA67A;
    feed(p, in);
    feed(p, pad(2));
    in = Input{};
    in.use = true;
    feed(p, in);
    CHECK(p.colour[0] != 0x2E6FD0);
    in = Input{};
    in.cancel = true;
    Result r = feed(p, in);
    CHECK(r.close && r.changed && p.colour[0] == 0x2E6FD0 && live_colour(p, 0) == 0x2E6FD0);
    CHECK(pack(to_rgb(p.hsv[0])) == 0x2E6FD0);
    // (cancel with nothing changed closes, and tells nothing)
    p = opened(0x2E6FD0);
    r = feed(p, in);
    CHECK(r.close && !r.changed);
    // (from the game's own: back to it, and with X held too)
    p = opened(kGameColour);
    Input pick;
    pick.hex_rgb = 0xC8321E;
    pick.compare = true;
    feed(p, pick);
    in.compare = true;
    r = feed(p, in);
    CHECK(r.close && p.colour[0] == kGameColour && live_colour(p, 0) == kGameColour);
    // (all parts go back)
    p = opened(0x2E6FD0, 3);
    p.colour[1] = 0xC8321E;
    p.colour[2] = 0x7A2FBF;
    for (int i = 0; i < kMaxParts; i++) p.before[i] = p.colour[i];
    p.colour[0] = 1, p.colour[1] = 2, p.colour[2] = kGameColour;
    in = Input{};
    in.cancel = true;
    r = feed(p, in);
    CHECK(p.colour[0] == 0x2E6FD0 && p.colour[1] == 0xC8321E && p.colour[2] == 0x7A2FBF && r.changed);
    // (keep: the colours stay, the page closes)
    p = opened(0x2E6FD0);
    Input set;
    set.hex_rgb = 0x1FA67A;
    feed(p, set);
    in = Input{};
    in.keep = true;
    r = feed(p, in);
    CHECK(r.close && !r.changed && p.colour[0] == 0x1FA67A && p.before[0] == 0x2E6FD0);
    CHECK(differs(p));   // (a change to save)
    p = opened(0x2E6FD0);
    CHECK(!differs(p));
    feed(p, set);
    CHECK(differs(p));
    set.hex_rgb = 0x2E6FD0;
    feed(p, set);
    CHECK(!differs(p));   // (put back by hand: nothing to save)
    // (B wins over everything else in its frame)
    p = opened(0x2E6FD0);
    in = Input{};
    in.cancel = true, in.hex_rgb = 0x111111, in.use = true, in.keep = true;
    r = feed(p, in);
    CHECK(r.close && p.colour[0] == 0x2E6FD0);
}

static void test_parts() {
    Picker p = opened(0x2E6FD0, 3);
    p.colour[1] = 0xC8321E, p.colour[2] = 0x7A2FBF;
    p.hsv[1] = to_hsv(unpack(0xC8321E)), p.hsv[2] = to_hsv(unpack(0x7A2FBF));
    Input in;
    in.part_step = 1;
    feed(p, in);
    CHECK(p.part == 1);
    feed(p, in);
    CHECK(p.part == 2);
    feed(p, in);
    CHECK(p.part == 0);   // (round)
    in.part_step = -1;
    feed(p, in);
    CHECK(p.part == 2);
    // (a colour goes to the part chosen, and only to it)
    in = Input{};
    in.hex_rgb = 0x111111;
    Result r = feed(p, in);
    CHECK(r.changed && p.colour[2] == 0x111111 && p.colour[0] == 0x2E6FD0 && p.colour[1] == 0xC8321E);
    // (the square shows the part's own colour)
    in = Input{};
    in.part_step = 1;
    feed(p, in);
    in = Input{};
    in.part_step = 1;
    feed(p, in);
    CHECK(p.part == 1 && pack(to_rgb(p.hsv[1])) == 0xC8321E);
    // (one part: the part keys do nothing)
    p = opened(kGameColour, 1);
    in = Input{};
    in.part_step = 1;
    feed(p, in);
    CHECK(p.part == 0);
    in.part_step = -1;
    feed(p, in);
    CHECK(p.part == 0);
    // (the biggest list a page can have)
    p = opened(kGameColour, kMaxParts);
    for (int i = 0; i < kMaxParts; i++) {
        in = Input{};
        in.part_step = 1;
        feed(p, in);
    }
    CHECK(p.part == 0);
    // (the cursor is the part's own: the swatch of its colour)
    p = opened(0x2E6FD0, 2);
    p.colour[1] = kPresets[4].rgb;
    in = Input{};
    in.part_step = 1;
    feed(p, in);
    CHECK(p.cursor == 4);
}

static void test_square_mode() {
    // (L3 turns it on and off: the D-pad then moves in the square, held, and the swatches' cursor stays)
    Picker p = opened(0x2E6FD0);
    const Hsv start = p.hsv[0];
    Input in;
    in.square_toggle = true;
    feed(p, in);
    CHECK(p.square_mode);
    const int cursor = p.cursor;
    in = Input{};
    in.dt = 0.1f, in.held_x = -1, in.dx = -1;   // (left held, and the press that comes with it: not a step of the cursor)
    Result r = feed(p, in);
    CHECK(r.changed && r.smooth && p.hsv[0].s < start.s && p.cursor == cursor);
    in = Input{};
    in.dt = 0.1f, in.held_y = -1, in.dy = -1;   // (up: brighter)
    feed(p, in);
    CHECK(p.hsv[0].v > start.v && p.cursor == cursor);
    in = Input{};
    in.square_toggle = true;
    feed(p, in);
    CHECK(!p.square_mode);
    const float s_now = p.hsv[0].s;
    in = Input{};
    in.dt = 0.1f, in.held_x = 1, in.dx = 1;   // (back on the swatches: the press steps the cursor, the held direction does nothing)
    r = feed(p, in);
    CHECK(p.cursor == cursor + 1 && !r.changed && near(p.hsv[0].s, s_now));
}

// ---- when the renderer is told ----
static void test_applier() {
    constexpr int64_t ms = 1000000;
    CHECK(kLiveGapNs == 125 * ms);   // (the renderer's repaint of the tunic costs about 85 ms of CPU: at most eight a second while dragging)
    // (nothing changed: never)
    Applier a(0x2E6FD0);
    CHECK(!due(a, 0x2E6FD0, 5 * ms, false) && !due(a, 0x2E6FD0, 500 * ms, true));
    // (the first change goes at once)
    CHECK(due(a, 0x111111, 1000 * ms, false));
    CHECK(a.applied == 0x111111);
    // (a burst of a hundred in the next 100 ms: none until the gap has passed)
    int told = 0;
    for (int i = 0; i < 100; i++) told += due(a, 0x200000 + i, 1000 * ms + (i + 1) * ms, false);
    CHECK(told == 0 && a.applied == 0x111111);
    CHECK(!due(a, 0x200063, 1124 * ms, false));   // (not yet: 124 ms)
    // (then one, with the last colour asked for)
    CHECK(due(a, 0x200063, 1125 * ms, false));
    CHECK(a.applied == 0x200063);
    CHECK(!due(a, 0x200063, 1126 * ms, false));
    // (the trailing change: asked once, then offered every frame until the gap is over, it goes once and then no more)
    CHECK(due(a, 0x300000, 1300 * ms, false));
    told = 0;
    for (int64_t t = 1301; t < 1500; t += 16) told += due(a, 0x300001, t * ms, false);
    CHECK(told == 1 && a.applied == 0x300001);
    // (a long drag at 60 frames a second: eight changes a second, never one a frame)
    Applier d(kGameColour);
    int sent = 0;
    for (int frame = 0; frame < 600; frame++) sent += due(d, 0x100000 + frame, (int64_t)(2000 * ms + frame * 16.6667 * ms), false);
    CHECK(sent >= 70 && sent <= 81);
    // (a press goes at once, whatever the gap)
    Applier e(kGameColour);
    CHECK(due(e, 0x111111, 100 * ms, false));
    CHECK(due(e, 0x222222, 101 * ms, true));
    // (but two in one frame (the same instant) are one)
    CHECK(!due(e, 0x333333, 101 * ms, true));
    CHECK(due(e, 0x333333, 102 * ms, true));
    // (the game's own is a colour like any: going back to it is a change)
    CHECK(due(e, kGameColour, 103 * ms, true));
    CHECK(!due(e, kGameColour, 104 * ms, true));
    // (leaving: what the picker settled on goes now, the gap or not, and only when it differs)
    Applier f(0x111111);
    CHECK(due(f, 0x222222, 10 * ms, false));
    CHECK(flush(f, 0x333333, 11 * ms) && f.applied == 0x333333);
    CHECK(!flush(f, 0x333333, 12 * ms));
}

static void test_picker_and_applier_together() {
    // (a hundred inputs in one burst, the way a script or a stuck key can send them: the renderer is told once)
    Picker p = opened(0x2E6FD0);
    Applier a(live_colour(p, 0));
    int told = 0;
    for (int i = 0; i < 100; i++) {
        Input in;
        in.dt = 0.0001f, in.wheel = 1;
        const Result r = feed(p, in);
        CHECK(r.smooth);
        told += due(a, live_colour(p, 0), 5000 * 1000000LL + i * 1000LL, !r.smooth);
    }
    CHECK(told == 1);
    // (the stream ends: the burst's last colour goes at once, and then every frame with no input tells nothing)
    for (int i = 0; i < 100; i++) {
        const Result r = feed(p, Input{});
        CHECK(!r.changed && !r.smooth);
        told += due(a, live_colour(p, 0), 6000 * 1000000LL + i * 16LL * 1000000LL, !r.smooth);
        CHECK(i > 0 || told == 2);
    }
    CHECK(told == 2);
    CHECK(a.applied == live_colour(p, 0));
}

static void test_drag_for_a_second() {
    constexpr int64_t ms = 1000000;
    const auto at = [&](int frame) { return 5000 * ms + (int64_t)(frame * 16.6667 * ms); };   // (60 frames a second)
    Picker p = opened(0x2E6FD0);
    Applier a(live_colour(p, 0));
    int applies = 0, frame = 0;
    for (; frame < 60; frame++) {   // (the mouse dragging in the square for a second: every frame moves it)
        Input in;
        in.square_on = true, in.square_x = 0.2f + 0.01f * (float)frame, in.square_y = 0.3f + 0.005f * (float)frame;
        const Result r = feed(p, in);
        CHECK(r.smooth && r.changed);
        applies += due(a, live_colour(p, 0), at(frame), !r.smooth);
    }
    CHECK(applies >= 6 && applies <= 9);   // (not one a frame: 8)
    const int last = live_colour(p, 0);
    CHECK(a.applied != last);   // (the last frames were held back)
    // (let go: the last colour lands at once)
    Result r = feed(p, Input{});
    CHECK(!r.smooth && !r.changed);
    CHECK(due(a, live_colour(p, 0), at(frame++), !r.smooth) && a.applied == last);
    // (X held: the game's own at once, the gap or not; and let go, the colour back at once)
    Input x;
    x.compare = true;
    r = feed(p, x);
    CHECK(r.changed && !r.smooth && due(a, live_colour(p, 0), at(frame++), !r.smooth) && a.applied == kGameColour);
    x.compare = false;
    r = feed(p, x);
    CHECK(r.changed && due(a, live_colour(p, 0), at(frame++), !r.smooth) && a.applied == last);
    // (B: the colour from before the picker opened, at once)
    Input b;
    b.cancel = true;
    r = feed(p, b);
    CHECK(r.close && r.changed && !r.smooth && due(a, live_colour(p, 0), at(frame++), !r.smooth) && a.applied == 0x2E6FD0);
    // (Y, A and the hex box likewise)
    Picker q = opened(0x2E6FD0);
    Applier c(live_colour(q, 0));
    Input pick;
    pick.hex_rgb = 0x1FA67A;
    r = feed(q, pick);
    CHECK(due(c, live_colour(q, 0), at(0), !r.smooth) && c.applied == 0x1FA67A);
    Input reset;
    reset.reset = true;
    r = feed(q, reset);
    CHECK(due(c, live_colour(q, 0), at(1), !r.smooth) && c.applied == kGameColour);   // (16 ms later: not throttled)
}

int main() {
    test_round_trips();
    test_greys_keep_the_hue();
    test_hex();
    test_ini_value();
    test_lightness();
    test_presets();
    test_open();
    test_nothing_changes();
    test_dpad_cursor();
    test_use_and_click();
    test_held_directions_move_in_the_square();
    test_hue_turns();
    test_pointer();
    test_hex_applied();
    test_reset();
    test_compare();
    test_cancel_and_keep();
    test_parts();
    test_square_mode();
    test_applier();
    test_picker_and_applier_together();
    test_drag_for_a_second();
    if (failures) {
        std::printf("%d of %d checks failed\n", failures, checks);
        return 1;
    }
    std::printf("PASS: %d checks (HSV and hex, lightness, presets, the picker's inputs, when the renderer is told)\n", checks);
    return 0;
}
