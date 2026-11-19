// (longshot) The map editor's markers and lists, as pure functions (vk_editor.cpp draws what they choose; tests/test_editor_logic.cpp
// runs them with invented data): which placed objects get a dot, where, and which are listed near the camera. No Vulkan, no ImGui.
// The maths of one point is map_editor.h's project(); the matrix and depth conventions are its (and a run in the game confirms
// them: the panel's Calibration section changes them live).
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "map_editor.h"
#include "vk_editor_verbs.h"

namespace mkwvk::editor_logic {

/// The most dots drawn in a frame (the nearest ones; the rest are counted, not drawn) and rows the list holds
constexpr size_t kMaxMarkers = 600;
constexpr size_t kMaxListed = 400;
/// An object this near the camera (world units, metres in the game) is named beside its dot, and so is one this many pixels from
/// the cursor
constexpr float kLabelDistance = 6.0f;
constexpr float kLabelCursorPixels = 36.0f;
/// The most names drawn in a frame
constexpr size_t kMaxLabels = 40;

/// What a run in the game decides: the depth conventions of map_editor.h and whether the 16 numbers are taken as rows or columns
struct Calibration {
    map_editor::DepthConvention conv;
    bool transpose = false;
};

/// The settings the panel starts with and Reset returns to. flip_y is ON: in the first run in the game (headless, the
/// scene's matrix as taken, flip_y off) the dots were mirrored top to bottom about the picture's middle (an object's label at the
/// bottom, the object at the top). A run has yet to confirm it
inline Calibration default_calibration() {
    Calibration c;
    c.conv.flip_y = true;
    return c;
}

inline map_editor::Mat4 calibrated(const map_editor::Mat4& taken, const Calibration& c) {
    map_editor::Mat4 m = taken;
    if (c.transpose)
        for (int r = 0; r < 4; r++)
            for (int k = 0; k < 4; k++) m.m[r * 4 + k] = taken.m[k * 4 + r];
    return m;
}

/// The camera's world position from a view-projection matrix: the point whose clip position is (0, 0, k, 0) (the eye of a perspective
/// projection), the third column of the inverse. false when the matrix cannot be inverted or the eye is at infinity
inline bool camera_position(const map_editor::Mat4& view_proj, map_editor::Vec3* eye) {
    double inv[16];
    if (!map_editor::detail::invert(view_proj, inv)) return false;
    const double w = inv[3 * 4 + 2];
    if (!(std::fabs(w) > 1e-30)) return false;
    const double x = inv[0 * 4 + 2] / w, y = inv[1 * 4 + 2] / w, z = inv[2 * 4 + 2] / w;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    *eye = {(float)x, (float)y, (float)z};
    return true;
}

inline float distance_between(const map_editor::Vec3& a, const float b[3]) {
    const double dx = (double)a.x - b[0], dy = (double)a.y - b[1], dz = (double)a.z - b[2];
    return (float)std::sqrt(dx * dx + dy * dy + dz * dz);
}

/// Whether an actor name contains the text, in any case; an empty filter matches all
inline bool filter_match(std::string_view actor, std::string_view filter) {
    if (filter.empty()) return true;
    if (filter.size() > actor.size()) return false;
    for (size_t i = 0; i + filter.size() <= actor.size(); i++) {
        size_t k = 0;
        while (k < filter.size() && std::tolower((unsigned char)actor[i + k]) == std::tolower((unsigned char)filter[k])) k++;
        if (k == filter.size()) return true;
    }
    return false;
}

/// HOS_MAP_EDITOR=2: the editor mode is entered by itself, once, at the first present that finds a map's data loaded (a scripted run
/// has no key press). `pending`: not yet entered, and the key has not been used; `loaded`: the host's snapshot is there
inline bool enters_by_itself(int switch_value, bool pending, bool loaded) { return switch_value == 2 && pending && loaded; }

struct Marker {
    uint32_t index = 0;   // the object's place in the snapshot
    float x = 0, y = 0;   // the window pixel
    float distance = 0;   // from the camera
};

struct MarkerCounts {
    uint32_t in_range = 0;   // objects within the marker distance (and passing the filter)
    uint32_t in_front = 0;   // of them in front of the camera (not behind it, not past the far plane)
    uint32_t inside = 0;     // of them inside the picture: these get a dot
    uint32_t drawn = 0;      // the dots kept (the nearest kMaxMarkers of the inside)
};

/// The objects (count of them, their world positions by `position_of(i)`, a pointer to three floats; `actor_of(i)` their names for
/// the filter) that get a dot: within max_distance of the eye, passing the filter, inside the picture. Nearest first, at most
/// `cap`. An object behind the camera or off the picture has none. Returns the dots and fills the counts
template <class Position, class Actor>
inline std::vector<Marker> select_markers(size_t count, Position position_of, Actor actor_of, const map_editor::Mat4& view_proj,
                                          const map_editor::Vec3& eye, float max_distance,
                                          const map_editor::DepthConvention& conv, const PresentRect& rect,
                                          std::string_view filter, size_t cap, MarkerCounts* counts) {
    std::vector<Marker> out;
    MarkerCounts n;
    for (size_t i = 0; i < count; i++) {
        const float* p = position_of(i);
        const float d = distance_between(eye, p);
        if (!(d <= max_distance)) continue;
        if (!filter_match(actor_of(i), filter)) continue;
        n.in_range++;
        const map_editor::ProjectResult r = map_editor::project(view_proj, {p[0], p[1], p[2]}, conv, rect);
        if (r.status == map_editor::ProjectStatus::kOutside) n.in_front++;
        else if (r.status == map_editor::ProjectStatus::kOk) n.in_front++, n.inside++, out.push_back({(uint32_t)i, r.x, r.y, d});
    }
    const auto nearer = [](const Marker& a, const Marker& b) { return a.distance < b.distance || (a.distance == b.distance && a.index < b.index); };
    if (out.size() > cap) {
        std::nth_element(out.begin(), out.begin() + (std::ptrdiff_t)cap, out.end(), nearer);
        out.resize(cap);
    }
    std::sort(out.begin(), out.end(), nearer);
    n.drawn = (uint32_t)out.size();
    if (counts) *counts = n;
    return out;
}

/// Whether a dot gets its actor's name: the object is within kLabelDistance of the camera, or the cursor is within
/// kLabelCursorPixels of it (cursor_x < 0: no cursor over the picture)
inline bool wants_label(const Marker& m, float cursor_x, float cursor_y) {
    if (m.distance <= kLabelDistance) return true;
    if (cursor_x < 0) return false;
    const float dx = m.x - cursor_x, dy = m.y - cursor_y;
    return dx * dx + dy * dy <= kLabelCursorPixels * kLabelCursorPixels;
}

struct Listed {
    uint32_t index = 0;
    float distance = 0;
};

/// The objects near the camera for the panel's list: within max_distance of the eye and passing the filter, nearest first, at most
/// `cap` (whether in front of the camera or not)
template <class Position, class Actor>
inline std::vector<Listed> list_near(size_t count, Position position_of, Actor actor_of, const map_editor::Vec3& eye,
                                     float max_distance, std::string_view filter, size_t cap) {
    std::vector<Listed> out;
    for (size_t i = 0; i < count; i++) {
        const float d = distance_between(eye, position_of(i));
        if (d <= max_distance && filter_match(actor_of(i), filter)) out.push_back({(uint32_t)i, d});
    }
    const auto nearer = [](const Listed& a, const Listed& b) { return a.distance < b.distance || (a.distance == b.distance && a.index < b.index); };
    if (out.size() > cap) {
        std::nth_element(out.begin(), out.begin() + (std::ptrdiff_t)cap, out.end(), nearer);
        out.resize(cap);
    }
    std::sort(out.begin(), out.end(), nearer);
    return out;
}


// ============================ selecting, tags' record, the scripted actions ============================

/// How far from the cursor a marker is still the one a click takes: 14 px at 720 lines, scaled with the picture's height
inline float click_radius(float picture_height) { return 14.0f * picture_height / 720.0f; }

/// Which of the drawn markers a click at (x, y) takes: the nearest in screen space within the radius; of two within kTieSlack pixels
/// of each other's distance the one nearer to the camera. -1: none (a click on nothing)
constexpr float kTieSlack = 0.75f;
inline int pick_marker(const std::vector<Marker>& markers, float x, float y, float radius) {
    int best = -1;
    float best_d = 0;
    for (size_t i = 0; i < markers.size(); i++) {
        const float dx = markers[i].x - x, dy = markers[i].y - y;
        const float d = std::sqrt(dx * dx + dy * dy);
        if (!(d <= radius)) continue;
        const bool take = best < 0 || d < best_d - kTieSlack ||
                          (std::fabs(d - best_d) <= kTieSlack && markers[i].distance < markers[(size_t)best].distance);
        if (take) best = (int)i, best_d = d;
    }
    return best;
}

/// The kinds the panel offers for a tag (a kind is free text too)
inline const char* const* tag_kinds(size_t* n) {
    static const char* const kinds[] = {"note", "emissive", "light", "caster"};
    *n = sizeof kinds / sizeof kinds[0];
    return kinds;
}

/// A cheap record of what a map's lists were when tags were made: the counts and an FNV-1a checksum over the placement hashes in the
/// snapshot's order. A tag file made against other lists is warned about
template <class Hash>
inline std::map<std::string, std::string> placement_record(size_t count, size_t statics, Hash hash_of) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < count; i++) {
        const uint64_t v = hash_of(i);
        for (int b = 0; b < 8; b++) h = (h ^ ((v >> (8 * b)) & 0xFF)) * 1099511628211ull;
    }
    char sum[24];
    std::snprintf(sum, sizeof sum, "%016llx", (unsigned long long)h);
    return {{"objects", std::to_string(count)}, {"static", std::to_string(statics)}, {"hash_sum", sum}};
}

/// What differs between a loaded file's record and the scene's now (empty: nothing, or the file has no record to compare)
inline std::string record_warning(const std::map<std::string, std::string>& file, const std::map<std::string, std::string>& now) {
    if (file.empty()) return "";
    std::string out;
    for (const char* key : {"objects", "static", "hash_sum"}) {
        const auto a = file.find(key), b = now.find(key);
        if (a == file.end() || b == now.end() || a->second == b->second) continue;
        out += std::string(out.empty() ? "" : ", ") + key + " " + a->second + " -> " + b->second;
    }
    return out;
}

/// One timed action of RX_VK_EDITOR_SCRIPT: "<presents>:<verb> <arguments>", separated by ';'. The time is in presents since the editor
/// mode was entered. Verbs: click X,Y (a left click at that pixel of the picture); depth X,Y (a depth pick there: RX_VK_EDITOR_DEPTH); select-hash HEX;
/// select-name ACTOR (the nearest object of that actor in the picture, else the nearest); clear; tag KIND LABEL (on the selection; the label is the rest
/// of the text); point-tag LABEL (on the clicked point: the depth pick's, else approximate); untag; save; report; and the light verbs of vk_editor_verbs.h (select-light, set, add-light ...)
struct ScriptAction {
    uint32_t at = 0;
    std::string verb, args;   // args: the text after the verb, trimmed
};
inline bool parse_script(std::string_view text, std::vector<ScriptAction>* out, std::string* error) {
    static const char* const verbs[] = {"click", "depth", "select-hash", "select-name", "clear", "tag", "point-tag", "untag", "save", "report", "time", "freeze"};
    std::vector<ScriptAction> actions;
    size_t pos = 0;
    int number = 0;
    while (pos <= text.size()) {
        size_t end = text.find(';', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view item = text.substr(pos, end - pos);
        pos = end + 1;
        number++;
        while (!item.empty() && std::isspace((unsigned char)item.front())) item.remove_prefix(1);
        while (!item.empty() && std::isspace((unsigned char)item.back())) item.remove_suffix(1);
        if (item.empty()) continue;
        const size_t colon = item.find(':');
        if (colon == std::string_view::npos || colon == 0) return *error = "action " + std::to_string(number) + ": no \"<presents>:\" first", false;
        uint64_t at = 0;
        for (char c : item.substr(0, colon)) {
            if (c < '0' || c > '9' || at > 100000000ull) return *error = "action " + std::to_string(number) + ": the time is not a number of presents", false;
            at = at * 10 + (uint64_t)(c - '0');
        }
        std::string_view rest = item.substr(colon + 1);
        while (!rest.empty() && std::isspace((unsigned char)rest.front())) rest.remove_prefix(1);
        const size_t sp = rest.find_first_of(" \t");
        ScriptAction a;
        a.at = (uint32_t)at;
        a.verb = std::string(rest.substr(0, sp));
        if (sp != std::string_view::npos) {
            std::string_view args = rest.substr(sp);
            while (!args.empty() && std::isspace((unsigned char)args.front())) args.remove_prefix(1);
            a.args = std::string(args);
        }
        bool known = false;
        for (const char* v : verbs) known = known || a.verb == v;
        const bool light = editor_lights::light_verb(a.verb);   // (the verbs that work on lights: vk_editor_verbs.h)
        known = known || light;
        if (!known) return *error = "action " + std::to_string(number) + ": unknown verb \"" + a.verb + "\"", false;
        const bool wants_args = a.verb != "clear" && a.verb != "untag" && a.verb != "save" && a.verb != "report" &&
                                (!light || editor_lights::light_verb_takes_arguments(a.verb));
        if (wants_args && a.args.empty()) return *error = "action " + std::to_string(number) + ": " + a.verb + " needs arguments", false;
        if (light)
            if (const std::string why = editor_lights::light_verb_error(a.verb, a.args); !why.empty()) return *error = "action " + std::to_string(number) + ": " + why, false;
        if (a.verb == "click" || a.verb == "depth") {
            float x, y;
            char tail;
            if (std::sscanf(a.args.c_str(), "%f,%f%c", &x, &y, &tail) != 2) return *error = "action " + std::to_string(number) + ": " + a.verb + " takes X,Y", false;
        }
        if (a.verb == "tag" && a.args.find(' ') == std::string::npos && a.args.find('\t') == std::string::npos)
            return *error = "action " + std::to_string(number) + ": tag takes a kind and a label", false;
        if (!actions.empty() && a.at < actions.back().at) return *error = "action " + std::to_string(number) + ": earlier than the one before", false;
        actions.push_back(std::move(a));
    }
    *out = std::move(actions);
    return true;
}

}  // namespace mkwvk::editor_logic
