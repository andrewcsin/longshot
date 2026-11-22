// (longshot) Script mods' UI: the built-in icons as shapes (modui_icons.h). Each is made of a few lines, circles and filled
// polygons in a 24 x 24 box, simple enough to read at 16 virtual px and to scale to 96.
#include "modui_icons.h"

#include <cmath>
#include <vector>

#include "modui_snapshot.h"

namespace mkwvk::modui {

namespace {
constexpr float kPi = 3.14159265358979f;
using Pts = std::vector<float>;

void line(IconSink& s, float x0, float y0, float x1, float y1, float w) {
    const float p[4] = {x0, y0, x1, y1};
    s.stroke(p, 2, false, w);
}
void poly(IconSink& s, std::initializer_list<float> xy, bool filled, float w = 2) {
    const Pts p(xy);
    if (filled) s.fill(p.data(), (int)p.size() / 2);
    else s.stroke(p.data(), (int)p.size() / 2, true, w);
}
void polyline(IconSink& s, std::initializer_list<float> xy, float w) {
    const Pts p(xy);
    s.stroke(p.data(), (int)p.size() / 2, false, w);
}
/// An arc's points around (cx, cy) from angle a0 to a1 (radians, 0 at +x, y down), n segments, into p
void arc(Pts& p, float cx, float cy, float r, float a0, float a1, int n) {
    for (int i = 0; i <= n; i++) {
        const float a = a0 + (a1 - a0) * (float)i / (float)n;
        p.push_back(cx + r * std::cos(a)), p.push_back(cy + r * std::sin(a));
    }
}
/// The heart's outline: the classic parametric heart, 48 points, fitted to the box
Pts heart() {
    Pts p;
    for (int i = 0; i < 48; i++) {
        const float t = 2 * kPi * (float)i / 48.0f, st = std::sin(t);
        const float x = 16 * st * st * st;
        const float y = 13 * std::cos(t) - 5 * std::cos(2 * t) - 2 * std::cos(3 * t) - std::cos(4 * t);
        p.push_back(12 + x * 0.6f), p.push_back(11.5f - (y + 2.5f) * 0.6f);
    }
    return p;
}
/// A star of `points` points: outer radius ro, inner ri, its first point up
Pts star(float cx, float cy, float ro, float ri, int points) {
    Pts p;
    for (int i = 0; i < points * 2; i++) {
        const float a = -kPi / 2 + kPi * (float)i / (float)points, r = i % 2 ? ri : ro;
        p.push_back(cx + r * std::cos(a)), p.push_back(cy + r * std::sin(a));
    }
    return p;
}
void arrow(IconSink& s, float dx, float dy) {   // (pointing along (dx, dy), one of the axes)
    const float w = 2.5f;
    line(s, 12 - 7 * dx, 12 - 7 * dy, 12 + 7 * dx, 12 + 7 * dy, w);
    const float hx = 12 + 7 * dx, hy = 12 + 7 * dy;   // (the head: two strokes back from the tip)
    polyline(s, {hx - 6 * dx - 6 * dy, hy - 6 * dy - 6 * dx, hx, hy, hx - 6 * dx + 6 * dy, hy - 6 * dy + 6 * dx}, w);
}
}  // namespace

bool icon_shapes(int icon, IconSink& s) {
    switch (icon) {
    case MKWVK_UI_ICON_HEART: {
        const Pts p = heart();
        s.fill(p.data(), (int)p.size() / 2);
        return true;
    }
    case MKWVK_UI_ICON_HEART_EMPTY: {
        const Pts p = heart();
        s.stroke(p.data(), (int)p.size() / 2, true, 2);
        return true;
    }
    case MKWVK_UI_ICON_RUPEE:   // (a long hexagonal gem's edge, and its middle facet)
        poly(s, {12, 2, 18.5f, 7, 18.5f, 17, 12, 22, 5.5f, 17, 5.5f, 7}, false, 2);
        poly(s, {12, 6, 15, 9, 15, 15, 12, 18, 9, 15, 9, 9}, true);
        return true;
    case MKWVK_UI_ICON_ARROW_UP: arrow(s, 0, -1); return true;
    case MKWVK_UI_ICON_ARROW_DOWN: arrow(s, 0, 1); return true;
    case MKWVK_UI_ICON_ARROW_LEFT: arrow(s, -1, 0); return true;
    case MKWVK_UI_ICON_ARROW_RIGHT: arrow(s, 1, 0); return true;
    case MKWVK_UI_ICON_CHECK: polyline(s, {4.5f, 12.5f, 9.5f, 17.5f, 19.5f, 6.5f}, 3); return true;
    case MKWVK_UI_ICON_CROSS:
        line(s, 6, 6, 18, 18, 3), line(s, 18, 6, 6, 18, 3);
        return true;
    case MKWVK_UI_ICON_PLUS:
        line(s, 12, 5, 12, 19, 3), line(s, 5, 12, 19, 12, 3);
        return true;
    case MKWVK_UI_ICON_MINUS: line(s, 5, 12, 19, 12, 3); return true;
    case MKWVK_UI_ICON_GEAR: {   // (eight teeth round a ring, and its hole)
        Pts p;
        for (int t = 0; t < 8; t++) {
            const float a = 2 * kPi * (float)t / 8.0f, step = 2 * kPi / 8.0f;
            arc(p, 12, 12, 7.2f, a - step * 0.5f, a - step * 0.22f, 2);
            arc(p, 12, 12, 10, a - step * 0.16f, a + step * 0.16f, 1);
            arc(p, 12, 12, 7.2f, a + step * 0.22f, a + step * 0.5f, 2);
        }
        s.stroke(p.data(), (int)p.size() / 2, true, 2);
        s.ring(12, 12, 3, 2);
        return true;
    }
    case MKWVK_UI_ICON_STAR: {
        const Pts p = star(12, 12.8f, 10.5f, 4.4f, 5);
        s.fill(p.data(), (int)p.size() / 2);
        return true;
    }
    case MKWVK_UI_ICON_MAP_PIN: {   // (a drop, point down, with a hole)
        Pts p;
        arc(p, 12, 9, 7, kPi * 0.78f, kPi * 2.22f, 20);
        p.push_back(12), p.push_back(22.5f);
        s.stroke(p.data(), (int)p.size() / 2, true, 2);
        s.disc(12, 9, 2.6f);
        return true;
    }
    case MKWVK_UI_ICON_INFO:
        s.ring(12, 12, 9.5f, 2), s.disc(12, 7.5f, 1.5f), line(s, 12, 11, 12, 17, 2.4f);
        return true;
    case MKWVK_UI_ICON_WARNING:
        poly(s, {12, 3, 22, 20.5f, 2, 20.5f}, false, 2);
        line(s, 12, 9, 12, 14.5f, 2.4f), s.disc(12, 17.4f, 1.3f);
        return true;
    case MKWVK_UI_ICON_CLOCK:
        s.ring(12, 12, 9.5f, 2), polyline(s, {12, 6.5f, 12, 12, 16, 14.5f}, 2);
        return true;
    case MKWVK_UI_ICON_EYE: {
        Pts p;
        arc(p, 12, 20.9f, 14, kPi * 1.22f, kPi * 1.78f, 12);   // (the upper lid, its corners at y 12)
        arc(p, 12, 3.1f, 14, kPi * 0.22f, kPi * 0.78f, 12);    // (the lower)
        s.stroke(p.data(), (int)p.size() / 2, true, 2);
        s.disc(12, 12, 3.2f);
        return true;
    }
    case MKWVK_UI_ICON_LOCK: {
        poly(s, {5, 11, 19, 11, 19, 21.5f, 5, 21.5f}, true);
        Pts p;
        arc(p, 12, 8, 4.5f, kPi, 2 * kPi, 10);
        p.insert(p.begin(), {7.5f, 11});
        p.push_back(16.5f), p.push_back(11);
        s.stroke(p.data(), (int)p.size() / 2, false, 2.5f);
        return true;
    }
    case MKWVK_UI_ICON_BELL: {
        Pts p;
        arc(p, 12, 10, 6, kPi, 2 * kPi, 10);   // (its dome, then its sides out to the rim)
        const float rest[] = {18, 15, 20.5f, 18, 3.5f, 18, 6, 15};
        p.insert(p.end(), rest, rest + 8);
        s.fill(p.data(), (int)p.size() / 2);
        s.disc(12, 20.5f, 1.9f);
        line(s, 12, 2.5f, 12, 4.5f, 2);
        return true;
    }
    case MKWVK_UI_ICON_HOME:
        poly(s, {12, 3, 21.5f, 11.5f, 19, 11.5f, 19, 21, 14.5f, 21, 14.5f, 15, 9.5f, 15, 9.5f, 21, 5, 21, 5, 11.5f, 2.5f, 11.5f},
             true);
        return true;
    case MKWVK_UI_ICON_SEARCH:
        s.ring(10, 10, 6.5f, 2.5f), line(s, 14.8f, 14.8f, 21, 21, 3);
        return true;
    case MKWVK_UI_ICON_PERSON: {
        s.disc(12, 7.5f, 4.2f);
        Pts p;
        arc(p, 12, 21.5f, 8, kPi, 2 * kPi, 14);
        s.fill(p.data(), (int)p.size() / 2);
        return true;
    }
    case MKWVK_UI_ICON_FLAG:
        line(s, 5, 2.5f, 5, 21.5f, 2);
        poly(s, {5, 3.5f, 19.5f, 3.5f, 16, 8, 19.5f, 12.5f, 5, 12.5f}, true);
        return true;
    case MKWVK_UI_ICON_SWORD:
        poly(s, {12, 1.5f, 14.2f, 4.5f, 14.2f, 15, 9.8f, 15, 9.8f, 4.5f}, true);
        line(s, 6.5f, 16.2f, 17.5f, 16.2f, 2.5f), line(s, 12, 17, 12, 21, 2.5f), s.disc(12, 22, 1.4f);
        return true;
    case MKWVK_UI_ICON_SHIELD: {
        Pts p = {12, 2, 20, 5}, round;
        arc(round, 12, 11, 8, 0, kPi, 12);   // (its sides down from y 11, round at the bottom)
        p.insert(p.end(), round.begin(), round.end());
        p.push_back(4), p.push_back(5);
        s.fill(p.data(), (int)p.size() / 2);
        return true;
    }
    case MKWVK_UI_ICON_KEY:
        s.ring(7.5f, 12, 4.5f, 2.5f);
        line(s, 12, 12, 21.5f, 12, 2.5f), line(s, 17, 12, 17, 16, 2.2f), line(s, 20.5f, 12, 20.5f, 15, 2.2f);
        return true;
    case MKWVK_UI_ICON_DOT: s.disc(12, 12, 4.5f); return true;
    case MKWVK_UI_ICON_CIRCLE: s.ring(12, 12, 9, 2); return true;
    case MKWVK_UI_ICON_SQUARE: poly(s, {4, 4, 20, 4, 20, 20, 4, 20}, false, 2); return true;
    default: return false;
    }
}

}  // namespace mkwvk::modui
