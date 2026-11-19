"""Compile the production downed-HUD renderer (gpu/vk/vk_coop_downed_hud.cpp) with a recording draw-list, no Vulkan device.
Checks the host read (no host, no callback, nothing to draw, a kind it does not know, a name without its end), the three situations' words ("You are down 0:41",
"<name> is helping you up", "Watching <name>", "Hold A to revive <name>"), the ring (its circle, its arc from the top, clockwise, as far as the progress), literal
names, the box and the text inside the window at any size, and a long caption shrinking to the screen. --mutations runs broken copies of the renderer: every one must fail.
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ['--cxx', '{cxx}']
FIXTURE = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#define _Static_assert static_assert
#include <cstring>
#include <string>
#include "vk_api.h"
struct ImVec2 {
    float x, y; ImVec2(float a = 0, float b = 0) : x(a), y(b) {}
    ImVec2 operator+(ImVec2 b) const { return {x + b.x, y + b.y}; }
    ImVec2 operator-(ImVec2 b) const { return {x - b.x, y - b.y}; }
};
struct ImFont {};
struct Draw {
    float w, h;
    int texts = 0, rects = 0, circles = 0, arcs = 0, strokes = 0;
    std::string seen[8]; ImVec2 where[8]; float size[8] = {}; unsigned col[8] = {};
    ImVec2 rect_lo, rect_hi; unsigned rect_col = 0; float rect_round = 0;
    ImVec2 circle_c; float circle_r = 0, circle_thick = 0; unsigned circle_col = 0; int circle_segs = 0;
    ImVec2 arc_c; float arc_r = 0, a0 = 0, a1 = 0; unsigned stroke_col = 0; float stroke_thick = 0; int arc_segs = 0;
    bool pending = false, loose = false;
    Draw(float w_, float h_) : w(w_), h(h_) {}
    void point(ImVec2 p) { assert(std::isfinite(p.x) && std::isfinite(p.y) && (loose || (p.x >= -0.01f && p.x <= w + 0.01f && p.y >= -0.01f && p.y <= h + 0.01f))); }
    void AddRectFilled(ImVec2 a, ImVec2 b, unsigned colour, float round) { point(a); point(b); rect_lo = a; rect_hi = b; rect_col = colour; rect_round = round; rects++; }
    void AddText(ImFont*, float px, ImVec2 at, unsigned colour, const char* text) {
        if (texts < 8) { seen[texts] = text; where[texts] = at; size[texts] = px; col[texts] = colour; }
        texts++; point(at); point(at + ImVec2(float(strlen(text)) * px * .5f, px));
    }
    void AddCircle(ImVec2 c, float r, unsigned colour, int segs, float thick) { circle_c = c; circle_r = r; circle_col = colour; circle_segs = segs; circle_thick = thick; circles++; point(c - ImVec2(r, r)); point(c + ImVec2(r, r)); }
    void PathArcTo(ImVec2 c, float r, float lo, float hi, int segs) { assert(!pending); pending = true; arc_c = c; arc_r = r; a0 = lo; a1 = hi; arc_segs = segs; arcs++; point(c - ImVec2(r, r)); point(c + ImVec2(r, r)); }
    void PathStroke(unsigned colour, int flags, float thick) { assert(pending && flags == 0); pending = false; stroke_col = colour; stroke_thick = thick; strokes++; }
};
namespace mkwvk {
static const MkwVkHost* host;
namespace ui {
constexpr unsigned kBox = 1, kInkBright = 2, kGoldHi = 3, kSoft = 4;
unsigned alpha(unsigned c, float) { return c | 0x40; }
struct Ctx { float s = 1, w = 1280, h = 720; struct { ImFont* body = nullptr; } f; Draw* d; };
ImVec2 size_of(ImFont*, float px, const char* text) { return {float(strlen(text)) * px * .5f, px}; }
}
}
@@SOURCE@@
static int asked, answer;
static MkwVkCoopDownedHud wrote;
static int callback(MkwVkCoopDownedHud* out) { asked++; *out = wrote; return answer; }
static MkwVkCoopDownedHud make(uint8_t kind, const char* name = "", uint16_t left = 0, uint8_t helped = 0, uint8_t progress = 0) {
    MkwVkCoopDownedHud h{}; h.kind = kind; h.left_s = left; h.helped = helped; h.progress = progress; std::snprintf(h.name, sizeof h.name, "%s", name); return h;
}
static const float kPi = 3.14159265f;
static bool close(float a, float b) { return std::fabs(a - b) < 0.002f; }
int main() {
    using namespace mkwvk;
    // ---- the read
    {
        MkwVkCoopDownedHud out; std::memset(&out, 0xAB, sizeof out);
        host = nullptr; assert(!coop_downed_hud_read(out) && out.kind == 0 && out.left_s == 0 && out.name[0] == 0);   // no host: nothing, and a zeroed answer
        MkwVkHost h{}; host = &h; std::memset(&out, 0xAB, sizeof out);
        assert(!coop_downed_hud_read(out) && out.kind == 0 && out.progress == 0);                                       // no callback: nothing
        h.coop_downed_hud = callback;
        wrote = make(HOS_COOP_HUD_DOWN, "Ann", 41, 1, 9); answer = 0; asked = 0;
        assert(!coop_downed_hud_read(out) && asked == 1 && out.kind == 0 && out.left_s == 0 && out.name[0] == 0 && out.helped == 0);   // the host said nothing: whatever it wrote is not kept
        answer = 1;
        assert(coop_downed_hud_read(out) && out.kind == HOS_COOP_HUD_DOWN && out.left_s == 41 && out.helped == 1 && out.progress == 9 && !std::strcmp(out.name, "Ann"));
        wrote = make(HOS_COOP_HUD_NONE);
        assert(!coop_downed_hud_read(out));                                                                              // a kind of nothing
        wrote = make(HOS_COOP_HUD_REVIVE + 1, "x");
        assert(!coop_downed_hud_read(out));                                                                              // a kind it does not know
        wrote = make(HOS_COOP_HUD_WATCH, "Bea");
        assert(coop_downed_hud_read(out) && out.kind == HOS_COOP_HUD_WATCH);
        wrote = make(HOS_COOP_HUD_REVIVE, "Cy");
        assert(coop_downed_hud_read(out) && out.kind == HOS_COOP_HUD_REVIVE);
        std::memset(wrote.name, 'W', sizeof wrote.name); wrote.kind = HOS_COOP_HUD_WATCH;
        assert(coop_downed_hud_read(out) && out.name[sizeof out.name - 1] == 0 && std::strlen(out.name) == sizeof out.name - 1);   // a name without its end gets one
    }
    // ---- nothing to draw
    {
        Draw d(1280, 720); ui::Ctx c; c.d = &d;
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_NONE, "x"));
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_REVIVE + 1, "x"));
        assert(!d.texts && !d.rects && !d.circles && !d.arcs);
    }
    // ---- down: the time, one line, a box, no ring
    {
        const struct { uint16_t s; const char* text; } times[] = {{41, "You are down 0:41"}, {0, "You are down 0:00"}, {9, "You are down 0:09"}, {59, "You are down 0:59"},
                                                                {60, "You are down 1:00"}, {61, "You are down 1:01"}, {3599, "You are down 59:59"}, {65535, "You are down 1092:15"}};
        for (const auto& t : times) {
            Draw d(1280, 720); ui::Ctx c; c.d = &d;
            coop_downed_hud_draw(c, make(HOS_COOP_HUD_DOWN, "Ann", t.s));
            assert(d.texts == 1 && d.rects == 1 && !d.circles && !d.arcs && !d.strokes && d.seen[0] == t.text);
            assert(d.col[0] == ui::kInkBright && d.rect_col == ui::kBox);
        }
        Draw d(1280, 720); ui::Ctx c; c.d = &d;                                           // a friend's ring that is not his help: not drawn for a player nobody helps
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_DOWN, "Ann", 30, 0, 200));
        assert(d.texts == 1 && !d.circles && !d.arcs && d.seen[0] == "You are down 0:30");
    }
    // ---- down and helped: the second line, the ring
    {
        Draw d(1280, 720); ui::Ctx c; c.d = &d;
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_DOWN, "Ann", 41, 1, 128));
        assert(d.texts == 2 && d.rects == 1 && d.circles == 1 && d.arcs == 1 && d.strokes == 1);
        assert(d.seen[0] == "You are down 0:41" && d.seen[1] == "Ann is helping you up");
        assert(d.col[0] == ui::kInkBright && d.col[1] == ui::kSoft);
        assert(close(d.a0, -kPi / 2) && close(d.a1, -kPi / 2 + 2 * kPi * 128 / 255.0f));          // from the top, clockwise, as far as the help has come
        assert(d.stroke_col == ui::kGoldHi && d.circle_col != ui::kInkBright && d.circle_col != ui::kGoldHi);   // the arc in gold over a dimmer full circle
        assert(d.circle_c.x == d.arc_c.x && d.circle_c.y == d.arc_c.y && d.circle_r == d.arc_r && d.circle_r == 20 && d.circle_thick == 3 && d.stroke_thick == 3);
        assert(d.circle_c.x == 640 && d.circle_c.y + d.circle_r <= d.where[0].y);                 // centred; the ring over the text
        assert(close(d.where[1].y, d.where[0].y + d.size[0] + 6) && d.size[0] == 22 && d.size[1] == 17);   // the helper's line under the time with the gap, smaller
        Draw z(1280, 720); c.d = &z;                                                              // no progress yet: the circle only
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_DOWN, "Ann", 41, 1, 0));
        assert(z.circles == 1 && !z.arcs && !z.strokes && z.texts == 2);
        Draw f(1280, 720); c.d = &f;                                                              // all of it: the arc is the whole circle
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_DOWN, "Ann", 41, 1, 255));
        assert(f.arcs == 1 && close(f.a1, -kPi / 2 + 2 * kPi));
        Draw q(1280, 720); c.d = &q;
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_DOWN, "Ann", 41, 1, 1));
        assert(q.arcs == 1 && close(q.a1, -kPi / 2 + 2 * kPi / 255.0f));
    }
    // ---- watching
    {
        Draw d(1280, 720); ui::Ctx c; c.d = &d;
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_WATCH, "Bea", 99, 1, 200));
        assert(d.texts == 1 && d.rects == 1 && !d.circles && !d.arcs && d.seen[0] == "Watching Bea" && d.col[0] == ui::kInkBright);
        Draw e(1280, 720); c.d = &e;
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_WATCH, ""));
        assert(e.texts == 1 && e.seen[0] == "Watching");
    }
    // ---- reviving
    {
        Draw d(1280, 720); ui::Ctx c; c.d = &d;
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_REVIVE, "Cy", 7, 0, 51));
        assert(d.texts == 1 && d.rects == 1 && d.circles == 1 && d.arcs == 1 && d.seen[0] == "Hold A to revive Cy");
        assert(close(d.a0, -kPi / 2) && close(d.a1, -kPi / 2 + 2 * kPi * 51 / 255.0f) && d.stroke_col == ui::kGoldHi);
        assert(d.circle_c.y + d.circle_r <= d.where[0].y && d.circle_c.x == 640);
        Draw z(1280, 720); c.d = &z;                                                              // beside him, the button not yet held: the circle and the words
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_REVIVE, "Cy"));
        assert(z.texts == 1 && z.circles == 1 && !z.arcs && z.seen[0] == "Hold A to revive Cy");
    }
    // ---- names are data
    {
        Draw d(1280, 720); ui::Ctx c; c.d = &d;
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_REVIVE, "50%s %d %n"));
        assert(d.seen[0] == "Hold A to revive 50%s %d %n");
        Draw e(1280, 720); c.d = &e;
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_DOWN, "%s%s", 5, 1, 3));
        assert(e.seen[1] == "%s%s is helping you up" && e.seen[0] == "You are down 0:05");
        Draw f(1280, 720); c.d = &f;
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_WATCH, "%x"));
        assert(f.seen[0] == "Watching %x");
    }
    // ---- the box holds the text and the ring, inside the window, at the foot of the picture; sizes follow the unit
    {
        const struct { float w, h, s; } screens[] = {{1280, 720, 1}, {2560, 1440, 2}, {640, 360, .5f}, {1920, 1080, 1.5f}};
        for (const auto& sc : screens) {
            for (int kind = HOS_COOP_HUD_DOWN; kind <= HOS_COOP_HUD_REVIVE; kind++) {
                Draw d(sc.w, sc.h); ui::Ctx c; c.s = sc.s; c.w = sc.w; c.h = sc.h; c.d = &d;
                coop_downed_hud_draw(c, make(kind, "A friend with a long name", 41, 1, 100));
                assert(d.texts >= 1 && d.rects == 1);
                assert(d.rect_hi.y <= sc.h * 0.8f + 0.01f && d.rect_hi.y > sc.h * 0.7f && d.rect_lo.y > 0 && d.rect_round == 6 * sc.s);   // the foot of the picture, not the middle
                assert(close((d.rect_lo.x + d.rect_hi.x) / 2, sc.w / 2));
                for (int i = 0; i < d.texts; i++) {
                    const float width = float(d.seen[i].size()) * d.size[i] * .5f;
                    assert(close(d.where[i].x + width / 2, sc.w / 2));                              // each line centred
                    assert(d.where[i].x >= d.rect_lo.x && d.where[i].x + width <= d.rect_hi.x + 0.01f);   // and inside the box
                    assert(d.where[i].y >= d.rect_lo.y && d.where[i].y + d.size[i] <= d.rect_hi.y + 0.01f);
                }
                if (d.circles) assert(d.circle_c.y - d.circle_r >= d.rect_lo.y && d.circle_r == 20 * sc.s);
                {   // the padding all round: 10 points between the box and what it holds
                    float widest = 0;
                    for (int i = 0; i < d.texts; i++) widest = std::max(widest, float(d.seen[i].size()) * d.size[i] * .5f);
                    const float top = d.circles ? d.circle_c.y - d.circle_r : d.where[0].y, bottom = d.where[d.texts - 1].y + d.size[d.texts - 1];
                    assert(close(top - d.rect_lo.y, 10 * sc.s) && close(d.rect_hi.y - bottom, 10 * sc.s));
                    assert(close(d.rect_hi.x - d.rect_lo.x, widest + 20 * sc.s));
                }
                assert(close(d.size[0], 22 * sc.s));
                if (d.texts > 1) assert(close(d.size[1], 17 * sc.s));
            }
        }
    }
    // ---- a long caption shrinks to the screen, and keeps its words
    {
        Draw d(300, 200); ui::Ctx c; c.w = 300; c.h = 200; c.d = &d;
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_REVIVE, "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"));
        assert(d.texts == 1 && d.seen[0] == "Hold A to revive WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW");
        assert(d.size[0] < 22 && d.size[0] >= 8);
        const float width = float(d.seen[0].size()) * d.size[0] * .5f;
        assert(width <= 300 - 20 + 0.5f);
        assert(d.rect_lo.x >= 0 && d.rect_hi.x <= 300);
        Draw e(300, 200); c.d = &e;
        coop_downed_hud_draw(c, make(HOS_COOP_HUD_DOWN, "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", 41, 1, 10));
        assert(e.texts == 2 && e.size[1] < 17 && e.size[1] >= 8 && e.size[0] == 22);
        assert(float(e.seen[1].size()) * e.size[1] * .5f <= 300 - 20 + 0.5f);
        Draw f(60, 100); f.loose = true; ui::Ctx k; k.w = 60; k.h = 100; k.d = &f;                  // a window too narrow for the floor: the text is drawn at the floor (outside, as it must be), the box clamped
        coop_downed_hud_draw(k, make(HOS_COOP_HUD_REVIVE, "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"));
        assert(f.size[0] == 8 && f.rect_lo.x == 0 && f.rect_hi.x == 60);
        Draw g(300, 40); g.loose = true; ui::Ctx m; m.w = 300; m.h = 40; m.d = &g;                // a window too low for the box: it starts at the top edge, not above it
        coop_downed_hud_draw(m, make(HOS_COOP_HUD_REVIVE, "Cy"));
        assert(g.rect_lo.y == 0 && g.rect_hi.y > 40);
        {   // a name that arrives without its end is cut, not read past: the draw ends it as the read does
            Draw n(1280, 720); ui::Ctx k; k.d = &n;
            MkwVkCoopDownedHud raw{}; raw.kind = HOS_COOP_HUD_WATCH; std::memset(raw.name, 'W', sizeof raw.name);
            coop_downed_hud_draw(k, raw);
            assert(n.seen[0] == "Watching " + std::string(sizeof raw.name - 1, 'W'));
        }
    }
    puts("PASS downed HUD renderer: the read (off, no callback, unknown kind, unterminated name), the words of the three situations, the ring and its arc, literal names, the box inside the window at every size, the shrink");
    return 0;
}
'''

MUTATIONS = {
    "read-null-host": ("if (!host || !host->coop_downed_hud || !host->coop_downed_hud(&out)) {", "if (!host->coop_downed_hud || !host->coop_downed_hud(&out)) {"),
    "read-no-callback-check": ("if (!host || !host->coop_downed_hud || !host->coop_downed_hud(&out)) {", "if (!host || !host->coop_downed_hud(&out)) {"),
    "read-answer-ignored": ("|| !host->coop_downed_hud(&out)) {", "|| !(host->coop_downed_hud(&out) || 1)) {"),
    "read-keeps-the-answer": ("        out = MkwVkCoopDownedHud{};\n        return false;\n    }\n    out.name", "        return false;\n    }\n    out.name"),
    "read-name-end": ("    out.name[sizeof out.name - 1] = 0;\n    return out.kind", "    return out.kind"),
    "read-kind-below": ("return out.kind >= HOS_COOP_HUD_DOWN && out.kind <= HOS_COOP_HUD_REVIVE;", "return out.kind <= HOS_COOP_HUD_REVIVE;"),
    "read-kind-above": ("return out.kind >= HOS_COOP_HUD_DOWN && out.kind <= HOS_COOP_HUD_REVIVE;", "return out.kind >= HOS_COOP_HUD_DOWN;"),
    "read-kind-short": ("return out.kind >= HOS_COOP_HUD_DOWN && out.kind <= HOS_COOP_HUD_REVIVE;", "return out.kind >= HOS_COOP_HUD_DOWN && out.kind < HOS_COOP_HUD_REVIVE;"),
    "draw-name-end": ("    name[sizeof name - 1] = 0;\n    char line", "    char line"),
    "down-minutes": ("(unsigned)hud.left_s / 60,", "(unsigned)hud.left_s / 59,"),
    "down-seconds": ("(unsigned)hud.left_s % 60);", "(unsigned)hud.left_s % 59);"),
    "down-seconds-padding": ("down %u:%02u", "down %u:%2u"),
    "down-words": ('"You are down %u:%02u"', '"You are Down %u:%02u"'),
    "down-helped-ignored": ("        if (hud.helped) {", "        if (0) {"),
    "down-always-helped": ("        if (hud.helped) {", "        if (1) {"),
    "down-helper-words": ('"%s is helping you up"', '"%s helps you up"'),
    "down-progress-scale": ("progress = hud.progress / 255.0f;\n        }\n    } else if (hud.kind == HOS_COOP_HUD_WATCH)", "progress = hud.progress / 256.0f;\n        }\n    } else if (hud.kind == HOS_COOP_HUD_WATCH)"),
    "watch-empty-name": ("        if (name[0]) std::snprintf", "        if (1) std::snprintf"),
    "watch-words": ('"Watching %s"', '"Watching: %s"'),
    "watch-bare-words": ('std::snprintf(line[0], sizeof line[0], "Watching");', 'std::snprintf(line[0], sizeof line[0], "Watching nobody");'),
    "revive-words": ('"Hold A to revive %s"', '"Hold A to revive: %s"'),
    "revive-progress": ("std::snprintf(line[0], sizeof line[0], \"Hold A to revive %s\", name);\n        progress = hud.progress / 255.0f;", "std::snprintf(line[0], sizeof line[0], \"Hold A to revive %s\", name);\n        progress = 0.0f;"),
    "revive-progress-scale": ("\"Hold A to revive %s\", name);\n        progress = hud.progress / 255.0f;", "\"Hold A to revive %s\", name);\n        progress = hud.progress / 254.0f;"),
    "kind-fallthrough": ("    } else {\n        return;\n    }\n    const float base", "    }\n    const float base"),
    "line-sizes": ("const float base[2] = {22 * c.s, 17 * c.s},", "const float base[2] = {22 * c.s, 22 * c.s},"),
    "first-size": ("const float base[2] = {22 * c.s, 17 * c.s},", "const float base[2] = {20 * c.s, 17 * c.s},"),
    "no-scale": ("const float base[2] = {22 * c.s, 17 * c.s}, pad = 10 * c.s,", "const float base[2] = {22, 17 * c.s}, pad = 10 * c.s,"),
    "ring-radius": ("radius = 20 * c.s,", "radius = 21 * c.s,"),
    "ring-thickness": ("thick = std::max(2.0f, 3 * c.s);", "thick = std::max(2.0f, 2 * c.s);"),
    "shrink-removed": ("        if (width[i] > room) {", "        if (0) {"),
    "shrink-floor": ("std::max(size[i] * room / width[i], 8 * c.s)", "size[i] * room / width[i]"),
    "shrink-floor-value": ("std::max(size[i] * room / width[i], 8 * c.s)", "std::max(size[i] * room / width[i], 4 * c.s)"),
    "shrink-room": ("const float room = std::max(1.0f, c.w - 2 * pad);", "const float room = std::max(1.0f, c.w);"),
    "shrink-not-measured-again": ("            width[i] = ui::size_of(c.f.body, size[i], line[i]).x;\n        }", "        }"),
    "second-line-skipped": ("        if (!line[i][0]) continue;", "        if (i == 1 || !line[i][0]) continue;"),
    "ring-when-progress": ("const bool ring = progress >= 0.0f,", "const bool ring = progress > 0.0f,"),
    "ring-never": ("const bool ring = progress >= 0.0f,", "const bool ring = false,"),
    "ring-always": ("const bool ring = progress >= 0.0f,", "const bool ring = true,"),
    "box-width-first": ("std::max(width[0], width[1]);", "std::max(0.0f, width[1]);"),
    "box-height-ring": ("(ring ? 2 * radius + gap : 0.0f) + size[0]", "size[0]"),
    "box-height-second": ("(second ? gap + size[1] : 0.0f)", "0.0f"),
    "box-height-padding": ("const float bw = inner + 2 * pad, bh = 2 * pad +", "const float bw = inner + 2 * pad, bh = pad +"),
    "box-width-padding": ("const float bw = inner + 2 * pad,", "const float bw = inner,"),
    "box-width-second": ("std::max(width[0], width[1]);", "std::max(width[0], 0.0f);"),
    "box-centre": ("x0 = std::max(0.0f, cx - bw * 0.5f)", "x0 = std::max(0.0f, cx - bw)"),
    "box-foot": ("y1 = c.h * 0.80f", "y1 = c.h * 0.90f"),
    "box-top-clamp": ("y0 = std::max(0.0f, y1 - bh);", "y0 = y1 - bh;"),
    "box-left-clamp": ("x0 = std::max(0.0f, cx - bw * 0.5f)", "x0 = cx - bw * 0.5f"),
    "box-right-clamp": ("ImVec2(std::min(c.w, x0 + bw), y0 + bh)", "ImVec2(x0 + bw, y0 + bh)"),
    "box-colour": ("ui::kBox, 6 * c.s);", "ui::kSoft, 6 * c.s);"),
    "box-rounding": ("ui::kBox, 6 * c.s);", "ui::kBox, 0);"),
    "ring-centre-x": ("const ImVec2 centre(cx, y + radius);", "const ImVec2 centre(x0, y + radius);"),
    "ring-centre-y": ("const ImVec2 centre(cx, y + radius);", "const ImVec2 centre(cx, y);"),
    "ring-circle-colour": ("ui::alpha(ui::kInkBright, 0.30f)", "ui::kInkBright"),
    "ring-arc-colour": ("c.d->PathStroke(ui::kGoldHi, 0, thick);", "c.d->PathStroke(ui::kSoft, 0, thick);"),
    "ring-arc-start": ("const float a0 = -1.5707963f,", "const float a0 = 0.0f,"),
    "ring-arc-direction": ("a1 = a0 + 6.2831853f * progress;", "a1 = a0 - 6.2831853f * progress;"),
    "ring-arc-turn": ("a1 = a0 + 6.2831853f * progress;", "a1 = a0 + 3.1415927f * progress;"),
    "ring-arc-at-zero": ("        if (progress > 0.0f) {", "        if (progress >= 0.0f) {"),
    "ring-arc-never": ("        if (progress > 0.0f) {", "        if (0) {"),
    "ring-arc-radius": ("c.d->PathArcTo(centre, radius, a0, a1, 40);", "c.d->PathArcTo(centre, radius * 0.9f, a0, a1, 40);"),
    "ring-arc-centre": ("c.d->PathArcTo(centre, radius, a0, a1, 40);", "c.d->PathArcTo(ImVec2(centre.x, centre.y + 1), radius, a0, a1, 40);"),
    "ring-circle-thickness": ("ui::alpha(ui::kInkBright, 0.30f), 40, thick);", "ui::alpha(ui::kInkBright, 0.30f), 40, 1.0f);"),
    "ring-space-below": ("        y += 2 * radius + gap;\n    }", "        y += radius + gap;\n    }"),
    "text-colour": ("ImVec2(cx - width[0] * 0.5f, y), ui::kInkBright, line[0]);", "ImVec2(cx - width[0] * 0.5f, y), ui::kSoft, line[0]);"),
    "text-centre": ("ImVec2(cx - width[0] * 0.5f, y), ui::kInkBright, line[0]);", "ImVec2(cx, y), ui::kInkBright, line[0]);"),
    "second-colour": ("ui::kSoft, line[1]);", "ui::kInkBright, line[1]);"),
    "second-centre": ("ImVec2(cx - width[1] * 0.5f, y + size[0] + gap), ui::kSoft", "ImVec2(cx, y + size[0] + gap), ui::kSoft"),
    "second-gap": ("y + size[0] + gap), ui::kSoft", "y + size[0]), ui::kSoft"),
    "second-text": ("    if (second) c.d->AddText", "    if (0) c.d->AddText"),
}


def no_cores():
    # One byte, not zero (as tests/test_oot_coop_downed.py and hs-nocore.sh do): with zero the kernel still hands a crash to systemd-coredump and every deliberate abort leaves a desktop notification
    import resource
    hard = resource.getrlimit(resource.RLIMIT_CORE)[1]
    resource.setrlimit(resource.RLIMIT_CORE, (1 if hard == resource.RLIM_INFINITY or hard >= 1 else 0, hard))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cxx', default='g++')
    parser.add_argument('--mutations', action='store_true')
    parser.add_argument('--mutation')
    args = parser.parse_args()
    text = (ROOT / 'gpu/vk/vk_coop_downed_hud.cpp').read_text(encoding='utf-8')
    source = text[text.index('namespace mkwvk {'):]
    for name, (old, new) in MUTATIONS.items():
        assert source.count(old) == 1, 'mutation anchor missing or ambiguous: %s (%d)' % (name, source.count(old))
    sanitize = ['-fsanitize=address,undefined', '-fno-sanitize-recover=undefined'] if os.name != 'nt' else []
    survivors = []
    with tempfile.TemporaryDirectory(prefix='coop-downed-hud-renderer-') as tmp:
        folder = Path(tmp)

        def run(name, body, broken=False):
            (folder / (name + '.cpp')).write_text(FIXTURE.replace('@@SOURCE@@', body), encoding='utf-8')
            command = [args.cxx, '-std=c++17', '-O1', '-g', '-Wall', '-Wextra'] + ([] if broken else ['-Werror']) + sanitize + [
                '-I' + str(ROOT / 'gpu/vk'), str(folder / (name + '.cpp')), '-o', str(folder / name)]
            built = subprocess.run(command, capture_output=True, text=True)
            if built.returncode:
                sys.stderr.write(built.stdout + built.stderr)
                raise SystemExit('NOT COMPILED: ' + name)
            result = subprocess.run([str(folder / name)], capture_output=True, text=True, preexec_fn=no_cores if os.name != 'nt' else None)
            if broken:
                if result.returncode == 0:
                    survivors.append(name)
                    print('SURVIVED:', name, flush=True)
                else:
                    print('CAUGHT:', name, 'exit', result.returncode, flush=True)
            else:
                sys.stdout.write(result.stdout + result.stderr)
                result.check_returncode()

        if args.mutation:
            old, new = MUTATIONS[args.mutation]
            run(args.mutation, source.replace(old, new, 1), True)
            raise SystemExit(1 if survivors else 0)
        run('downed_hud', source)
        if args.mutations:
            for name, (old, new) in MUTATIONS.items():
                run(name, source.replace(old, new, 1), True)
            if survivors:
                raise SystemExit('SURVIVORS: ' + ', '.join(survivors))
            print('PASS: all %d broken copies caught' % len(MUTATIONS))


if __name__ == '__main__':
    main()
