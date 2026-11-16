// The ray tracing's look settings (gpu/vk/rt_look.h, and their emitter side in gpu/vk/rt_emitters_policy.h and rt_light_grid.h) run on invented values: every setting's steps, defaults,
// clamping, text and switch, the options file's keys, the key selection, that a setting at its default changes nothing of #727's values, the window light's range rule, the warmth curve's
// luminance, and that the grid is rebuilt when a range moves and not when only a colour does. tests/test_rt_look.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_light_grid.h"
#include "../gpu/vk/rt_look.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace lk = mkwvk::rt::look;
namespace re = mkwvk::rt_emitters;
namespace rg = mkwvk::rt_grid;

namespace {
bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps * std::max(1.0f, std::fabs(b)); }

/// A window of 1 square metre whose own colour is weak, as the Market's are, with the range made for it at gain 1
re::Emitter window(const re::Tuning& t) {
    re::Emitter e;
    e.kind = re::kWindow, e.flat = true, e.area = 1.0f, e.radius = std::sqrt(1.0f / 3.14159265f), e.colour[0] = 0.46f, e.colour[1] = 0.40f, e.colour[2] = 0.30f;
    e.key = 77, e.place[0] = 3.0f;
    e.range = re::flat_range(e, t);
    return e;
}
re::Emitter bulb() {
    re::Emitter e;
    e.kind = re::kBulb, e.radius = 0.15f, e.colour[0] = 13.8f, e.colour[1] = 6.6f, e.colour[2] = 2.1f, e.range = 4.0f, e.key = 5;
    return e;
}
}  // namespace

int main() {
    // the list: keys are the menu's own rule (the name lower case with underscores), unique; defaults inside the steps
    std::set<std::string> keys;
    for (int i = 0; i < lk::kCount; i++) {
        const lk::Setting& s = lk::kSettings[i];
        std::string derived;
        for (const char* p = s.name; *p; p++) derived += *p == ' ' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
        CHECK("the key is the row's name as ini_key makes it", derived == s.key);
        CHECK("keys are unique", keys.insert(s.key).second);
        CHECK("the default is a step", s.lo == 0 && s.def >= s.lo && s.def <= s.hi);
        CHECK("each has a place it applies to", s.where && *s.where);
    }
    int steps[lk::kCount];
    lk::defaults(steps);
    const int expected[lk::kCount] = {13, 14, 6, 8, 3, 2, 4, 4, 10};
    for (int i = 0; i < lk::kCount; i++) CHECK("the defaults (vk_menu.h's literal list)", steps[i] == expected[i]);

    // the arithmetic of each
    CHECK("lantern: x0.328 at the default (1.25^-5)", near(lk::value(lk::kLantern, steps[lk::kLantern]), 0.32768f));
    CHECK("lantern: the middle is exactly 1", lk::value(lk::kLantern, 18) == 1.0f);
    CHECK("lantern: the ends", near(lk::value(lk::kLantern, 0), 0.018f, 2e-2f) && near(lk::value(lk::kLantern, 36), 55.5f, 2e-2f));
    CHECK("window: x2.44 at its default (1.25^4), x1 at its step 10, the ends x0.1 and x1000", near(lk::value(lk::kWindow, steps[lk::kWindow]), 2.44140625f) && lk::value(lk::kWindow, 10) == 1.0f && near(lk::value(lk::kWindow, 0), 0.107f, 2e-2f) &&
          near(lk::value(lk::kWindow, 41), 1008.0f, 1e-2f));
    CHECK("window: a factor 1.25 a step", near(lk::value(lk::kWindow, 11) / lk::value(lk::kWindow, 10), 1.25f) && near(lk::value(lk::kWindow, 3) / lk::value(lk::kWindow, 2), 1.25f));
    CHECK("reach: x1 in the middle, x0.25 to x4 at the ends, three steps double", lk::value(lk::kReach, 6) == 1.0f && near(lk::value(lk::kReach, 0), 0.25f) && near(lk::value(lk::kReach, 12), 4.0f) &&
          near(lk::value(lk::kReach, 9), 2.0f));
    CHECK("warmth: 0 at its default, 8 either side", lk::value(lk::kWarmth, 8) == 0.0f && lk::value(lk::kWarmth, 16) == 8.0f && lk::value(lk::kWarmth, 0) == -8.0f);
    CHECK("sun softness: #727's 0.5 at the default, 0 a hard edge, 2 the end", lk::value(lk::kSunSoft, 3) == 0.5f && lk::value(lk::kSunSoft, 0) == 0.0f && lk::value(lk::kSunSoft, 7) == 2.0f);
    CHECK("AO strength: 1 at the default, 0 to 3", lk::value(lk::kAo, 4) == 1.0f && lk::value(lk::kAo, 0) == 0.0f && lk::value(lk::kAo, 8) == 3.0f);
    CHECK("bounce: 1 at the default, 0 to 4", lk::value(lk::kBounce, 4) == 1.0f && lk::value(lk::kBounce, 0) == 0.0f && lk::value(lk::kBounce, 8) == 4.0f);
    CHECK("highlights: x1 at the default", lk::value(lk::kHighlights, 10) == 1.0f);
    CHECK("the smoothing's named steps are #727's FILTER 2 and HISTORY 12 at the default", lk::kSmooth[2].filter == 2.0f && lk::kSmooth[2].history == 12.0f && lk::kSmooth[0].filter == 0.0f &&
          lk::kSmooth[0].history == 1.0f && lk::kSmooth[3].filter > lk::kSmooth[2].filter && lk::kSmooth[1].filter < lk::kSmooth[2].filter);
    for (int i = 0; i < lk::kCount; i++) {
        CHECK("clamping: past the ends is the end", lk::value(i, -5) == lk::value(i, 0) && lk::value(i, 1000) == lk::value(i, lk::kSettings[i].hi));
        CHECK("stepping stops at the ends", lk::stepped(i, 0, -1) == 0 && lk::stepped(i, lk::kSettings[i].hi, 1) == lk::kSettings[i].hi);
        CHECK("a step moves one", lk::stepped(i, lk::kSettings[i].def, 1) == lk::kSettings[i].def + 1 || lk::kSettings[i].def == lk::kSettings[i].hi);
        for (int k = 0; k < lk::kSettings[i].hi; k++) CHECK("values rise with the steps (not the warmth's sign, not the names)", lk::kSettings[i].kind == lk::kNamed || lk::value(i, k + 1) > lk::value(i, k));
    }

    // text
    CHECK("text: lantern", !std::strcmp(lk::text(lk::kLantern, 13), "x0.328") && !std::strcmp(lk::text(lk::kLantern, 18), "x1") && !std::strcmp(lk::text(lk::kLantern, 16), "x0.64"));
    CHECK("text: window and reach", !std::strcmp(lk::text(lk::kWindow, 10), "x1") && !std::strcmp(lk::text(lk::kReach, 12), "x4") && !std::strcmp(lk::text(lk::kReach, 0), "x0.25"));
    CHECK("text: warmth", !std::strcmp(lk::text(lk::kWarmth, 8), "Neutral") && !std::strcmp(lk::text(lk::kWarmth, 11), "Warm 3") && !std::strcmp(lk::text(lk::kWarmth, 6), "Cool 2"));
    CHECK("text: sun softness, smoothing, AO", !std::strcmp(lk::text(lk::kSunSoft, 3), "0.5 deg") && !std::strcmp(lk::text(lk::kSunSmooth, 2), "Normal") && !std::strcmp(lk::text(lk::kSunSmooth, 3), "Strong") &&
          !std::strcmp(lk::text(lk::kAo, 4), "x1"));
    char line[64];
    lk::line(lk::kLantern, 13, line, sizeof line);
    CHECK("the line on the screen and in the log: the name and the value", !std::strcmp(line, "Lantern light x0.328"));
    CHECK("the line stays 2.5 seconds", lk::kNoticeNs == 2500000000LL);
    CHECK("the row's text function is the setting's", !std::strcmp(lk::row_text<lk::kLantern>(13), "x0.328") && !std::strcmp(lk::row_text<lk::kWarmth>(11), "Warm 3"));

    // the switches: the nearest step
    int step = -1;
    CHECK("env: lantern 0.328 is the default step", lk::step_from_env(lk::kLantern, "0.328", &step) && step == 13);
    CHECK("env: lantern 1 is the middle, 0 the first, nothing else a number", lk::step_from_env(lk::kLantern, "1", &step) && step == 18 && lk::step_from_env(lk::kLantern, "0", &step) && step == 0);
    CHECK("env: lantern 2 is the nearest by ratio", lk::step_from_env(lk::kLantern, "2", &step) && step == 21);
    CHECK("env: a bad, empty or missing one is none", !lk::step_from_env(lk::kLantern, "x", &step) && !lk::step_from_env(lk::kLantern, "", &step) && !lk::step_from_env(lk::kLantern, nullptr, &step) &&
          !lk::step_from_env(lk::kLantern, "-1", &step) && !lk::step_from_env(lk::kLantern, "nan", &step));
    CHECK("env: window 100 and past the end", lk::step_from_env(lk::kWindow, "100", &step) && lk::value(lk::kWindow, step) > 80.0f && lk::value(lk::kWindow, step) < 125.0f &&
          lk::step_from_env(lk::kWindow, "1e9", &step) && step == 41);
    CHECK("env: reach 2 and 0.25", lk::step_from_env(lk::kReach, "2", &step) && step == 9 && lk::step_from_env(lk::kReach, "0.25", &step) && step == 0);
    CHECK("env: warmth in steps from neutral, clamped", lk::step_from_env(lk::kWarmth, "3", &step) && step == 11 && lk::step_from_env(lk::kWarmth, "-2", &step) && step == 6 &&
          lk::step_from_env(lk::kWarmth, "99", &step) && step == 16);
    CHECK("env: #727's switches by the nearest table entry", lk::step_from_env(lk::kSunSoft, "0.5", &step) && step == 3 && lk::step_from_env(lk::kSunSoft, "0.6", &step) && step == 3 &&
          lk::step_from_env(lk::kSunSoft, "0", &step) && step == 0 && lk::step_from_env(lk::kAo, "1.4", &step) && step == 6 && lk::step_from_env(lk::kBounce, "2.2", &step) && step == 6);
    CHECK("env: the named steps have none", !lk::step_from_env(lk::kSunSmooth, "2", &step));

    // the key selection: F4 goes through every setting and round
    int sel = lk::kLantern;
    std::set<int> seen;
    for (int i = 0; i < lk::kCount; i++) seen.insert(sel), sel = lk::next_setting(sel);
    CHECK("F4 visits every setting once and comes round to the lantern light", sel == lk::kLantern && static_cast<int>(seen.size()) == lk::kCount);
    // F5 and F6 step the selected one only
    int now[lk::kCount];
    lk::defaults(now);
    now[lk::kWindow] = lk::stepped(lk::kWindow, now[lk::kWindow], 1);
    CHECK("a key changes the selected setting alone", now[lk::kWindow] == 15 && now[lk::kLantern] == 13 && now[lk::kReach] == 6);

    // the change detector (the log): the first call is told, a same step is not
    CHECK("changed: the first call", lk::changed(lk::kReach, 6));
    CHECK("changed: the same is not", !lk::changed(lk::kReach, 6));
    CHECK("changed: another is, once", lk::changed(lk::kReach, 7) && !lk::changed(lk::kReach, 7));

    // #727's tune: a setting at its default leaves its values (the parts ask for none), a changed one asks, the switches win
    const lk::MaskValues m0 = lk::mask_values(steps);
    CHECK("the mask part: nothing asked at the defaults", m0.ao_strength < 0.0f && m0.sun_soft < 0.0f && m0.filter < 0.0f && m0.history < 0.0f);
    int a[lk::kCount];
    lk::defaults(a);
    a[lk::kSunSoft] = 0;
    CHECK("the mask part: a hard edge is asked (0 is a value, not 'none')", lk::mask_values(a).sun_soft == 0.0f && lk::mask_values(a).ao_strength < 0.0f);
    lk::defaults(a);
    a[lk::kSunSmooth] = 3, a[lk::kAo] = 6;
    CHECK("the mask part: strong smoothing and AO x1.5", lk::mask_values(a).filter == lk::kSmooth[3].filter && lk::mask_values(a).history == lk::kSmooth[3].history && lk::mask_values(a).ao_strength == 1.5f);
    lk::defaults(a);
    a[lk::kSunSmooth] = 0;
    CHECK("the mask part: smoothing Off is FILTER 0 and HISTORY 1", lk::mask_values(a).filter == 0.0f && lk::mask_values(a).history == 1.0f);
    CHECK("GI: its own strength at the default, whatever it is", lk::gi_strength(steps, 1.0f, false) == 1.0f && lk::gi_strength(steps, 2.5f, false) == 2.5f);
    lk::defaults(a);
    a[lk::kBounce] = 6;
    CHECK("GI: the row's when it is not at the default and nothing names it", lk::gi_strength(a, 1.0f, false) == 2.0f);
    CHECK("GI: the switch's or the control file's wins over the row", lk::gi_strength(a, 3.0f, true) == 3.0f);
    const lk::EmitterValues ev = lk::emitter_values(steps);
    CHECK("emitter values at the defaults: the lantern x0.328, the window x2.44 and nothing else", near(ev.lantern, 0.32768f) && near(ev.window, 2.44140625f) && ev.reach == 1.0f && ev.warmth == 0);

    // the warmth curve: 6500 K at 0, 12 mired a step, kept inside 1700 to 25000 K
    CHECK("warmth: 6500 K at 0", near(lk::kelvin_of(0), 6500.0f));
    CHECK("warmth: +8 is 4000 K, -8 about 17300 K", near(lk::kelvin_of(8), 4000.0f, 1e-2f) && std::fabs(lk::kelvin_of(-8) - 17300.0f) < 300.0f);
    CHECK("warmth: warmer is lower, cooler higher, kept in range", lk::kelvin_of(1) < lk::kelvin_of(0) && lk::kelvin_of(-1) > lk::kelvin_of(0) && lk::kelvin_of(1000) >= 1700.0f && lk::kelvin_of(-1000) <= 25000.0f);
    {
        float c[3] = {13.8f, 6.6f, 2.1f};
        lk::tint(c, 0);
        CHECK("warmth 0 is the identity, exactly", c[0] == 13.8f && c[1] == 6.6f && c[2] == 2.1f);
        const float colours[3][3] = {{13.8f, 6.6f, 2.1f}, {0.46f, 0.40f, 0.30f}, {1.0f, 1.0f, 1.0f}};
        for (const auto& col : colours)
            for (int w = -8; w <= 8; w++) {
                float t[3] = {col[0], col[1], col[2]};
                lk::tint(t, w);
                CHECK("the luminance is kept", near(lk::luminance(t), lk::luminance(col), 1e-4f));
                CHECK("a colour stays a colour", t[0] > 0 && t[1] > 0 && t[2] > 0 && std::isfinite(t[0] + t[1] + t[2]));
            }
        float white[3] = {1, 1, 1}, warm[3] = {1, 1, 1}, cool[3] = {1, 1, 1};
        lk::tint(warm, 4), lk::tint(cool, -4);
        CHECK("warmer is redder (red over blue grows), cooler bluer", warm[0] / warm[2] > white[0] / white[2] && cool[0] / cool[2] < white[0] / white[2]);
        float zero[3] = {0, 0, 0};
        lk::tint(zero, 5);
        CHECK("black stays black", zero[0] == 0.0f && zero[1] == 0.0f && zero[2] == 0.0f);
    }

    // the window's range rule, and the reach: a function of the strengths; the lantern light never changes a range
    {
        const re::Tuning t;
        const re::Emitter w1 = window(t);
        lk::EmitterValues v;
        re::Emitter e = w1;
        re::apply_range(e, v, t);
        CHECK("all at their defaults: the range as made", e.range == w1.range);
        CHECK("the window's own range is 4 to 5 m, as the census has it", w1.range > 3.0f && w1.range < 6.0f);
        v.window = 100.0f;
        e = w1, re::apply_range(e, v, t);
        CHECK("a window at x100 reaches further", e.range > 2.0f * w1.range);
        v.window = 100.0f * 100.0f;
        e = w1, re::apply_range(e, v, t);
        CHECK("and no further than the range cap", e.range <= t.range_max && near(e.range, t.range_max, 1e-4f));
        v.window = 0.1f;
        e = w1, re::apply_range(e, v, t);
        CHECK("a weaker window reaches less, never under two radii", e.range < w1.range && e.range >= 2.0f * w1.radius);
        float last = 0.0f;
        for (int s = 0; s <= 41; s++) {
            v.window = lk::value(lk::kWindow, s);
            e = w1, re::apply_range(e, v, t);
            CHECK("the range grows with the strength (nothing pops: a function of it)", e.range >= last);
            last = e.range;
        }
        v = lk::EmitterValues{};
        v.window = 100.0f;
        e = w1, re::apply_range(e, v, t);
        const float far_range = e.range;
        v.lantern = 0.01f, v.warmth = 5;
        e = w1, re::apply_range(e, v, t);
        CHECK("the lantern light and the warmth never change a range", e.range == far_range);
        re::Emitter b = bulb();
        v = lk::EmitterValues{};
        v.window = 1000.0f, v.lantern = 0.5f;
        const float made = b.range;
        re::apply_range(b, v, t);
        CHECK("the window light is for windows only", b.range == made);
        v = lk::EmitterValues{};
        v.reach = 2.0f;
        b = bulb(), re::apply_range(b, v, t);
        CHECK("the reach scales a range", near(b.range, 2.0f * made));
        v.reach = 0.25f;
        b = bulb(), re::apply_range(b, v, t);
        CHECK("a quarter of the reach", near(b.range, 0.25f * made));
        v.reach = 0.01f;
        b = bulb(), re::apply_range(b, v, t);
        CHECK("never under the light's radius", b.range >= b.radius);
        v = lk::EmitterValues{};
        v.window = 100.0f, v.reach = 2.0f;
        e = w1, re::apply_range(e, v, t);
        CHECK("the reach is over the window's rule (past the cap too)", near(e.range, 2.0f * far_range) || e.range > far_range);
        // the colours: a window's is the lantern light's times its own, a bulb's the lantern light's; the fade is over both; warmth keeps the luminance
        v = lk::EmitterValues{};
        v.lantern = 0.2f, v.window = 10.0f;
        re::Emitter cw = w1, cb = bulb();
        re::apply_colour(cw, v, 0.5f), re::apply_colour(cb, v, 0.5f);
        CHECK("window colour: lantern x window x fade", near(cw.colour[0], w1.colour[0] * 0.2f * 10.0f * 0.5f));
        CHECK("bulb colour: lantern x fade", near(cb.colour[0], bulb().colour[0] * 0.2f * 0.5f));
        v.warmth = 4;
        cb = bulb(), re::apply_colour(cb, v, 1.0f);
        CHECK("warmth keeps the light as bright", near(lk::luminance(cb.colour), 0.2f * lk::luminance(bulb().colour), 1e-4f));
        CHECK("the identity values change no colour but the gain's", [&] {
            lk::EmitterValues id;
            re::Emitter x = bulb();
            re::apply_colour(x, id, 1.0f);
            return x.colour[0] == bulb().colour[0] && x.colour[1] == bulb().colour[1] && x.colour[2] == bulb().colour[2];
        }());
    }

    // the grid: a range that moves rebuilds it, a colour alone does not
    {
        const re::Tuning t;
        rg::Book book;
        std::vector<re::Emitter> lights = {window(t), bulb()};
        lk::EmitterValues v;
        v.lantern = 0.2f;
        book.update(lights, v, 0.0, t);
        for (int i = 0; i < 4; i++) book.update(lights, v, 0.6, t);   // (faded in)
        const uint64_t g0 = book.grid_version(), l0 = book.lights_version();
        book.update(lights, v, 0.016, t);
        CHECK("the same values: nothing is rebuilt or rewritten", book.grid_version() == g0 && book.lights_version() == l0);
        v.lantern = 0.4f, v.warmth = 3;
        book.update(lights, v, 0.016, t);
        CHECK("the lantern light and the warmth rewrite the lights' words and never the grid", book.grid_version() == g0 && book.lights_version() != l0);
        v.window = 100.0f;
        book.update(lights, v, 0.016, t);
        CHECK("the window light moves the window's range: the grid is rebuilt", book.grid_version() != g0);
        const uint64_t g1 = book.grid_version();
        float window_range = 0;
        for (const rg::Entry& e : book.entries())
            if (e.e.kind == re::kWindow) window_range = e.e.range;
        CHECK("and the window's range in the book is the far one", window_range > 2.0f * lights[0].range);
        book.update(lights, v, 0.016, t);
        CHECK("then it is quiet again", book.grid_version() == g1);
        v.reach = 2.0f;
        book.update(lights, v, 0.016, t);
        CHECK("the reach rebuilds it too", book.grid_version() != g1);
        const uint64_t g2 = book.grid_version();
        v.reach = 0.5f, v.window = 1.0f;
        book.update(lights, v, 0.016, t);
        CHECK("shorter ranges rebuild it as well (the cells follow the setting)", book.grid_version() != g2);
        rg::Book plain;
        plain.update(lights, 1.0f, 0.0);
        CHECK("the old call with a gain alone still works", plain.count() == 2);
    }

    std::puts("ok");
    return 0;
}
