// The Link's colours page's colour maths and picker (vk_menu.cpp draws it and feeds it): HSV and RGB, the hex box, the lightness
// warnings, the presets, and the state machine every input of the page goes through (the pad, the keys, the mouse), plus the rule
// that decides when the renderer is told of a colour (link_look.h set_tunic). Plain code: no ImGui, no Vulkan, no game.
// tests/test_link_look_picker.py
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "link_look.h"

namespace mkwvk::look_picker {

/// "The game's own": no recipe applies (link_look.h)
constexpr int kGameColour = link_look::kGameColour;

// ---- colours: 0xRRGGBB, and HSV with the hue in degrees [0, 360) and the saturation and the value in [0, 1] ----
struct Rgb {
    int r = 0, g = 0, b = 0;
};
struct Hsv {
    float h = 0, s = 0, v = 0;
};
constexpr Rgb unpack(int rgb) { return {(rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255}; }
constexpr int pack(Rgb c) { return (c.r & 255) << 16 | (c.g & 255) << 8 | (c.b & 255); }

/// A hue into [0, 360), whatever turns it went through
inline float wrap_hue(float h) {
    h = std::fmod(h, 360.0f);
    if (h < 0) h += 360.0f;
    return h >= 360.0f ? 0.0f : h;
}
inline float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

/// c as HSV. A grey (no saturation) has no hue of its own: hue_kept stays, so a colour dragged through grey comes out of it with
/// the hue it went in with
inline Hsv to_hsv(Rgb c, float hue_kept = 0) {
    const int hi = std::max({c.r, c.g, c.b}), lo = std::min({c.r, c.g, c.b}), d = hi - lo;
    Hsv o{hue_kept, 0, hi / 255.0f};
    if (d == 0) return o;
    o.s = (float)d / (float)hi;
    float sector;   // (the hue in sixths of the circle)
    if (hi == c.r) sector = (float)(c.g - c.b) / (float)d;
    else if (hi == c.g) sector = 2.0f + (float)(c.b - c.r) / (float)d;
    else sector = 4.0f + (float)(c.r - c.g) / (float)d;
    o.h = wrap_hue(sector * 60.0f);
    return o;
}
inline Rgb to_rgb(Hsv c) {
    const float h = wrap_hue(c.h) / 60.0f, s = clamp01(c.s), v = clamp01(c.v);
    const int sector = std::min((int)h, 5);
    const float f = h - (float)sector, p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    float r, g, b;
    switch (sector) {
    case 0: r = v, g = t, b = p; break;
    case 1: r = q, g = v, b = p; break;
    case 2: r = p, g = v, b = t; break;
    case 3: r = p, g = q, b = v; break;
    case 4: r = t, g = p, b = v; break;
    default: r = v, g = p, b = q; break;
    }
    return {(int)std::lround(r * 255), (int)std::lround(g * 255), (int)std::lround(b * 255)};
}

// ---- the hex box ("#RRGGBB" or "RRGGBB": six digits, nothing shorter) and the options file's link_tunic= ----
enum HexError { kHexOk, kHexEmpty, kHexLength, kHexDigit };
inline bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
inline int hex_value(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}
/// text as a colour: blanks round it are left out, one # may start it, then exactly six hex digits (#abc is refused). *rgb is
/// only written when it is taken; else why not: nothing to read (kHexEmpty), not six digits (kHexLength), a character that is
/// no hex digit (kHexDigit)
inline HexError parse_hex(const char* text, int* rgb) {
    if (!text) return kHexEmpty;
    while (is_blank(*text)) text++;
    size_t n = std::strlen(text);
    while (n && is_blank(text[n - 1])) n--;
    if (n && *text == '#') text++, n--;
    if (n == 0) return kHexEmpty;
    if (n != 6) return kHexLength;
    int v = 0;
    for (size_t i = 0; i < 6; i++) {
        const int d = hex_value(text[i]);
        if (d < 0) return kHexDigit;
        v = v << 4 | d;
    }
    *rgb = v;
    return kHexOk;
}
/// "#RRGGBB" into out (a colour: 0 to 0xFFFFFF)
inline void format_hex(int rgb, char out[8]) { std::snprintf(out, 8, "#%06X", rgb & 0xFFFFFF); }

struct IniValue {
    int rgb;    // (the colour, or kGameColour)
    bool ok;    // (false: the text was none of RRGGBB, off or empty, and is read as off)
};
/// A link_tunic= value (the options file's, and HOS_LINK_TUNIC's): RRGGBB (a # in front is taken), off or nothing for the game's
/// own; any other text is read as off too, and says it was no value
inline IniValue parse_ini(const char* text) {
    int rgb = kGameColour;
    if (!text) return {kGameColour, true};
    const HexError why = parse_hex(text, &rgb);
    if (why == kHexOk) return {rgb, true};
    if (why == kHexEmpty) return {kGameColour, std::strchr(text, '#') == nullptr};   // (nothing: the game's own; a lone # is no value)
    while (is_blank(*text)) text++;
    size_t n = std::strlen(text);
    while (n && is_blank(text[n - 1])) n--;
    const bool off = n == 3 && (text[0] | 32) == 'o' && (text[1] | 32) == 'f' && (text[2] | 32) == 'f';
    return {kGameColour, off};
}
/// "off" or "RRGGBB" into out
inline void format_ini(int rgb, char out[8]) {
    if (rgb < 0) std::snprintf(out, 8, "off");
    else std::snprintf(out, 8, "%06X", rgb & 0xFFFFFF);
}

// ---- the lightness checks: a hint, never a refusal. The tunic's shading is a ratio against the part's average, so a very dark or
// a very bright colour squashes the creases and the highlights (CIELAB lightness below 10 or above 95) ----
inline float srgb_linear(int c) {
    const float x = (float)c / 255.0f;
    return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
}
/// CIE L* of a colour (sRGB, D65), 0 to 100
inline float lightness(int rgb) {
    const Rgb c = unpack(rgb);
    const float y = 0.2126729f * srgb_linear(c.r) + 0.7151522f * srgb_linear(c.g) + 0.0721750f * srgb_linear(c.b);
    const float f = y > 216.0f / 24389.0f ? std::cbrt(y) : y * (24389.0f / 27.0f) / 116.0f + 16.0f / 116.0f;
    return 116.0f * f - 16.0f;
}
inline int lightness_percent(int rgb) { return (int)std::lround(lightness(rgb)); }
constexpr float kDarkBelow = 10, kBrightAbove = 95;
enum Lightness { kLightnessOk, kTooDark, kTooBright };
inline Lightness lightness_class(int rgb) {
    if (rgb < 0) return kLightnessOk;   // (the game's own colours are what the game drew)
    const float l = lightness(rgb);
    return l < kDarkBelow ? kTooDark : l > kBrightAbove ? kTooBright : kLightnessOk;
}

// ---- the presets: the game's own, then colours players know. The names are menu texts (vk_menu.cpp looks them up in the menu's
// language); the grid is the page's swatches, kPresetColumns to a row ----
struct Preset {
    const char* name;
    int rgb;
};
inline constexpr Preset kPresets[] = {
    {"Game's own", kGameColour}, {"Goron red", 0xC8321E}, {"Orange", 0xE3701A}, {"Gold", 0xD9A81E},
    {"Yellow", 0xE3D030},        {"Lime", 0x86C92B},      {"Forest", 0x2F8F3F}, {"Mint", 0x3FD4A0},
    {"Teal", 0x17A398},          {"Cyan", 0x34C6E0},      {"Zora blue", 0x2E6FD0}, {"Navy", 0x27439A},
    {"Indigo", 0x5A4FE0},        {"Purple", 0x7A2FBF},    {"Magenta", 0xC23BB8}, {"Pink", 0xEA6FA6},
    {"Rose", 0xD13F66},          {"Brown", 0x7A4A22},     {"Sand", 0xC9A86A},   {"Grey", 0x8C8C8C},
    {"White", 0xE6E6E6},         {"Black", 0x262626},     {"Shadow", 0x4B2A6B}, {"Ice", 0xA6D8F0},
};
constexpr int kPresetColumns = 12;
constexpr int kPresetCount = (int)(sizeof kPresets / sizeof kPresets[0]);
constexpr int kPresetRows = (kPresetCount + kPresetColumns - 1) / kPresetColumns;
/// The cursor's place on the hex box, past the swatches
constexpr int kHexCell = kPresetCount;
/// The swatch of a colour (kGameColour: the first), -1 for a colour none of them has
inline int preset_index(int rgb) {
    for (int i = 0; i < kPresetCount; i++)
        if (kPresets[i].rgb == rgb) return i;
    return -1;
}

// ---- the picker: what one frame's inputs do to it. The page lists parts (slice 1 has one, the Kokiri tunic): each has its colour,
// and the colours from before the picker opened, for B. Everything is reachable with the menu's own inputs (the pad's mask: the D-pad,
// the face buttons, the shoulders, the triggers and the stick presses as buttons; the keys; the mouse): a direction held moves the
// square or the hue slowly at first, so a tap is a fine step, and faster the longer it is held ----
constexpr int kMaxParts = 8;
constexpr float kMaxDt = 0.1f;          // (a frame that took longer moves no further than one of this long)
constexpr float kRampTime = 0.7f;       // (how long a direction is held before it goes at full speed)
constexpr float kSquareSlow = 0.15f, kSquareFast = 1.2f;   // (the square's saturation and value, a second: a sweep takes under 1.2 s)
constexpr float kHueSlow = 24.0f, kHueFast = 300.0f;       // (the hue, degrees a second: the whole circle takes under 1.6 s)
constexpr float kWheelHue = 5.0f;       // (a notch of the wheel: degrees)
constexpr float kWheelValue = 0.02f;    // (with Shift: the value)
/// What a colour starts from when the game's own is chosen and the player begins to move: Kokiri green
constexpr Hsv kStartHsv{130.0f, 0.62f, 0.55f};

struct Picker {
    int parts = 1, part = 0;
    int before[kMaxParts] = {};   // (the colours when the picker opened)
    int colour[kMaxParts] = {};   // (the colours now: kGameColour or 0xRRGGBB)
    Hsv hsv[kMaxParts] = {};      // (each part's place in the square and on the bar: a grey keeps its hue)
    int cursor = 0;               // (the swatch under the D-pad: 0 to kPresetCount - 1, or kHexCell)
    int column = 0;               // (the swatch column the cursor left to go to the hex box, and returns to)
    bool compare = false;         // (X held: the game's own colours show)
    bool square_mode = false;     // (L3 pressed: the D-pad moves in the square, not on the swatches)
    float held_for[3] = {};       // (how long each held direction has been held, seconds: 0 the hue, 1 the square's saturation, 2 its value)
    int held_dir[3] = {};
};

/// What the renderer should draw for a part now: the game's own while X is held
inline int live_colour(const Picker& p, int part) { return p.compare ? kGameColour : p.colour[part]; }
/// Whether the picker's colours are not those it opened with (something to keep and save)
inline bool differs(const Picker& p) {
    for (int i = 0; i < p.parts; i++)
        if (p.colour[i] != p.before[i]) return true;
    return false;
}

inline void settle_cursor(Picker& p) {
    const int at = preset_index(p.colour[p.part]);
    p.cursor = at < 0 ? 0 : at;
    p.column = p.cursor % kPresetColumns;
}
inline Hsv hsv_of(int rgb, Hsv before) { return rgb < 0 ? before : to_hsv(unpack(rgb), before.h); }

/// The picker opened over parts colours (n of them, 1 to kMaxParts)
inline void open_picker(Picker& p, const int* colours, int n) {
    p = Picker{};
    p.parts = std::clamp(n, 1, kMaxParts);
    for (int i = 0; i < p.parts; i++) {
        p.before[i] = p.colour[i] = colours[i];
        p.hsv[i] = hsv_of(colours[i], kStartHsv);
    }
    settle_cursor(p);
}

/// One frame's inputs: the buttons as presses (the menu's repeats included), what is held as levels, the pointer as the menu read it
struct Input {
    int dx = 0, dy = 0;               // (the D-pad or the arrows pressed: left -1, right 1, up -1, down 1; only the sign counts: the cursor)
    int held_x = 0, held_y = 0;       // (the D-pad or the arrows held now, the same signs: the square, with L3 on or Shift held)
    bool shift = false;               // (Shift held: the arrows move in the square, the wheel turns the value)
    int hue_dir = 0;                  // (held now: RT or Page Down 1, LT or Page Up -1)
    bool use = false;                 // (A or Enter: the swatch under the cursor; on the hex box, to type in it)
    bool cancel = false;              // (B or Backspace: the colours from before the picker opened, and close)
    bool keep = false;                // (Start, Esc, or leaving the page: keep the colours, and close)
    bool reset = false;               // (Y: the game's own)
    bool compare = false;             // (X held)
    bool square_toggle = false;       // (L3: the D-pad in the square, or on the swatches)
    bool hex_focus = false;           // (Tab, or a click on the box)
    int part_step = 0;                // (LB -1, RB 1: the part before or after)
    int part_pick = -1;               // (a click on this part)
    float dt = 0;                     // (the frame's time, seconds)
    int click_swatch = -1;            // (a click on this swatch)
    bool square_on = false;           // (the left button down in the square, or dragged from it: where, 0 to 1 from the left and from the top)
    float square_x = 0, square_y = 0;
    bool bar_on = false;              // (likewise on the hue bar: 0 the top, 1 the foot)
    float bar_y = 0;
    int wheel = 0;                    // (notches, away from the player positive: the hue, or with Shift the value)
    int hex_rgb = -2;                 // (a colour typed in the hex box and taken: -2 none, else 0 to 0xFFFFFF)
};
struct Result {
    bool changed = false;    // (what the renderer should draw changed: live_colour of some part)
    bool smooth = false;     // (a stream was at work this frame: a direction held, a drag, the wheel; changing the colour or not. The renderer
                             // is told of a stream at a steady rate, due(): a frame with none, the stream's end, tells it at once)
    bool close = false;      // (the page closes)
    bool edit_hex = false;   // (the hex box takes the keyboard)
};

inline int sign_of(int x) { return x < 0 ? -1 : x > 0 ? 1 : 0; }
/// How far a direction held (dir: -1, 0 or 1) moves this frame, in the units of slow and fast (a second); how long it has been held
/// (axis: 0 the hue, 1 and 2 the square's) is kept in p, and let go of when the direction is
inline float hold_move(Picker& p, int axis, int dir, float slow, float fast, float dt) {
    if (dir == 0 || dir != p.held_dir[axis]) p.held_for[axis] = 0;
    p.held_dir[axis] = dir;
    if (dir == 0) return 0;
    const float rate = slow + (fast - slow) * std::min(p.held_for[axis] / kRampTime, 1.0f);
    p.held_for[axis] += dt;
    return (float)dir * rate * dt;
}

/// The cursor one D-pad step on: left and right go along the swatches (round, the rows end to end), up and down by a row, from the
/// last row to the hex box and from it to the first row, in the column it left
inline void move_cursor(Picker& p, int dx, int dy) {
    if (p.cursor == kHexCell) {   // (left and right are the text field's, not the swatches')
        if (dy) p.cursor = std::min(std::clamp(p.column, 0, kPresetColumns - 1) + (dy < 0 ? (kPresetRows - 1) * kPresetColumns : 0), kPresetCount - 1);
        return;
    }
    if (dx) p.cursor = (p.cursor + dx + kPresetCount) % kPresetCount, p.column = p.cursor % kPresetColumns;
    if (dy) {
        p.column = p.cursor % kPresetColumns;
        const int row = p.cursor / kPresetColumns + dy;
        if (row < 0 || row >= kPresetRows) p.cursor = kHexCell;
        else p.cursor = std::min(row * kPresetColumns + p.column, kPresetCount - 1);
    }
}

/// The picker one frame on: p changes in place; what the frame did is the result. B before everything: nothing else of its
/// frame counts
inline Result feed(Picker& p, const Input& in) {
    Result r;
    int was[kMaxParts];
    for (int i = 0; i < p.parts; i++) was[i] = live_colour(p, i);
    bool by_press = in.compare != p.compare, by_stream = false;   // (what moved the colours: a press, or a stream of small moves)
    const auto done = [&] {
        for (int i = 0; i < p.parts; i++) r.changed |= was[i] != live_colour(p, i);
        r.smooth = by_stream && !by_press;
        return r;
    };
    p.compare = in.compare;
    if (in.cancel) {   // (back to what it opened with)
        for (int i = 0; i < p.parts; i++) p.colour[i] = p.before[i], p.hsv[i] = hsv_of(p.colour[i], p.hsv[i]);
        r.close = true;
        by_press = true;
        return done();
    }
    if (in.keep) {
        r.close = true;
        return done();
    }
    if (in.part_step && p.parts > 1) {
        p.part = ((p.part + sign_of(in.part_step)) % p.parts + p.parts) % p.parts;
        settle_cursor(p);
    }
    if (in.part_pick >= 0 && in.part_pick < p.parts && in.part_pick != p.part) {
        p.part = in.part_pick;
        settle_cursor(p);
    }
    int& colour = p.colour[p.part];
    Hsv& hsv = p.hsv[p.part];
    const auto choose = [&](int rgb) {   // (a colour by a press: a swatch, the hex box)
        if (colour != rgb) colour = rgb, by_press = true;
        hsv = hsv_of(rgb, hsv);
    };
    const auto from_hsv = [&] {   // (the square, the bar, the wheel or a held direction moved: the colour they show)
        const int rgb = pack(to_rgb(hsv));
        if (colour != rgb) colour = rgb;
        by_stream = true;
    };
    if (in.reset) {
        if (colour != kGameColour) colour = kGameColour, by_press = true;
        p.cursor = p.column = 0;
    }
    if (in.square_toggle) p.square_mode = !p.square_mode;
    const bool square = p.square_mode || in.shift;   // (the arrows go to the square: not the cursor)
    const int dx = square ? 0 : sign_of(in.dx), dy = square ? 0 : sign_of(in.dy);
    if (dx || dy) move_cursor(p, dx, dy);
    if (in.hex_focus) p.cursor = kHexCell, r.edit_hex = true;
    if (in.use) {
        if (p.cursor == kHexCell) r.edit_hex = true;
        else choose(kPresets[p.cursor].rgb);
    }
    if (in.click_swatch >= 0 && in.click_swatch < kPresetCount) {
        p.cursor = in.click_swatch, p.column = p.cursor % kPresetColumns;
        choose(kPresets[p.cursor].rgb);
    }
    if (in.hex_rgb >= 0) choose(in.hex_rgb & 0xFFFFFF);
    if (in.square_on) {   // (across: the saturation; down: darker)
        hsv.s = clamp01(in.square_x), hsv.v = clamp01(1 - in.square_y);
        from_hsv();
    }
    if (in.bar_on) {   // (red at the top, round to red at the foot)
        hsv.h = std::min(clamp01(in.bar_y) * 360.0f, 359.999f);
        from_hsv();
    }
    if (in.wheel) {
        if (in.shift) hsv.v = clamp01(hsv.v + (float)in.wheel * kWheelValue);
        else hsv.h = wrap_hue(hsv.h + (float)in.wheel * kWheelHue);
        from_hsv();
    }
    const float dt = std::clamp(in.dt, 0.0f, kMaxDt);
    const float ds = hold_move(p, 1, square ? sign_of(in.held_x) : 0, kSquareSlow, kSquareFast, dt);
    const float dv = -hold_move(p, 2, square ? sign_of(in.held_y) : 0, kSquareSlow, kSquareFast, dt);   // (up is brighter)
    const float dh = hold_move(p, 0, sign_of(in.hue_dir), kHueSlow, kHueFast, dt);
    if (ds != 0 || dv != 0 || dh != 0) {
        hsv.s = clamp01(hsv.s + ds), hsv.v = clamp01(hsv.v + dv), hsv.h = wrap_hue(hsv.h + dh);
        from_hsv();
    }
    return done();
}

// ---- when the renderer is told. Each change of the tunic's colour makes it paint the tunic's textures again (about 85 ms of CPU for
// the child's five, at their next use), so while a direction is held or the mouse is dragging it is told at most every kLiveGapNs (a stream of
// small moves: eight a second), the last colour always landing, at the stream's end at once; a press (a swatch, the hex box, Y, X,
// B) goes at once; and nothing is sent twice in one frame, or when the colour is the one the renderer has ----
constexpr int64_t kLiveGapNs = 125000000;
struct Applier {
    int applied;                    // (the colour the renderer was last given)
    int64_t at = 0;                 // (when, ns)
    bool any = false;               // (whether it has been given one by this applier)
    explicit Applier(int has = kGameColour) : applied(has) {}
};
/// Whether to tell the renderer of `want` now (the caller offers it once a frame, with the clock in ns); when true, it is told
inline bool due(Applier& a, int want, int64_t now, bool press) {
    if (want == a.applied) return false;
    if (a.any && (now <= a.at || (!press && now - a.at < kLiveGapNs))) return false;
    a.applied = want, a.at = now, a.any = true;
    return true;
}
/// The picker is closing: its colour goes now, the gap or not
inline bool flush(Applier& a, int want, int64_t now) {
    if (want == a.applied) return false;
    a.applied = want, a.at = now, a.any = true;
    return true;
}

} // namespace mkwvk::look_picker
