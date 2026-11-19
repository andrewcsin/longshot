// The verbs of RX_VK_EDITOR_SCRIPT that work on lights (vk_editor_lights.cpp runs them; vk_editor_logic.h's parse_script asks here whether
// a verb is one of them and whether its arguments are well formed). Pure, no Vulkan or ImGui; tests/test_editor_light_logic.cpp.
//
//   select-light SOURCE WHAT      SOURCE: placed, object, baked-point, baked-spot, baked-rect, user. WHAT: a number (its place among the
//                                 source's lights, from 0) or text of its name
//   set FIELD VALUES              on the selected light: position X Y Z, direction X Y Z, color R G B, extent A B, intensity V, range V,
//                                 radius V, inner V, outer V, roll V, enabled on|off, label TEXT
//   add-light [KIND] [BONE]       a light of the user's on the selected object: KIND point (the default), spot or rectangle; at the bone
//   disable-light, enable-light, reset-light, delete-light, duplicate-light       the selected light
//   markers SOURCE on|off         whether a source's lights get markers
//   calibrate NAME VALUE          rotation-order XYZ|XZY|YXZ|YZX|ZXY|ZYX, rotation-negate on|off, rect-extent half|whole,
//                                 rect-normal plus|minus, boxes on|off (the boxes of the objects near), box-distance METRES, box-max-side METRES
//   emissive MATERIAL [off | STRENGTH [R G B]]      the selected object's material made emissive (or not), with a strength and a colour
//   ambient palette | sky_average [I] | fixed R G B [I] | fixed TR TG TB BR BG BB [I]     (the hemisphere: a colour from above and one from below)
//   drag AXIS METRES [frame] [fine]   the move handle of the selected light dragged along x, y or z (the world's axes, or the fixing frame's
//                                 with `frame`; `fine` is the modifier key's tenth) by METRES, through the code the mouse's drag goes through
//   hover X,Y | off               the cursor taken to be at that pixel of the picture (for the hover's box and name), or the real one again
//   tab map|selection|lights|scene|calibration    the panel shows that tab
//   hover-actor ACTOR [DX DY], click-actor ACTOR [DX DY]    hover, or click, at the pixel of the centre of the nearest box of that actor that is in
//                                 the picture, moved by DX, DY pixels (a click a little off the dot reaches the box behind it)
//   emissive-set MATERIAL FIELD VALUES   an emissive mark of the selected object: blur, rt-spread, rt-tilt A B, rt-mode, rt-side, rt-reach, condition (ray tracing only)
//   set-kind point|spot|rectangle  the selected user light's kind changed (in the game it moves to a spare of the other kind)
//   ui-click reload               a real mouse click (down, up) on the centre of the "Reload this map" button as last drawn (the panel shown, the Lights tab)
//   show-rt                       opens the selected light's Ray tracing group and scrolls the Lights tab to it
//   frame                         the camera flies to the selection (what the F key does)
//   reload-map                    the editor saves, then asks the host to reload this map (the button's path)
//   rt-report                     the log lists the selected light's ray tracing values and the selected object's emissive marks'
//   in-view                       the log lists the nearest objects whose main box is in the picture: actor, hash, pixel, distance
//   depth-actor ACTOR [DX DY]     the depth pick at the pixel of that actor's nearest box centre in the picture (moved by DX, DY pixels): the log
//                                 tells the point and whether it is inside that box and how far from the ray's entry and exit on it
//   add-light-at-pick [world|object] [KIND]    a light of the user's at the clicked point (the depth pick's, else approximate): in the world, or
//                                 fixed to the object whose box holds the point
//   move-light-to-pick            the selected light moved to the clicked point;   move-light-to-next-click: to the point of the next click
//   windows on|off                the editor's windows shown or hidden (hidden: the scene and the markers are all of the picture)
#pragma once

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace mkwvk::editor_lights {

inline std::vector<std::string> split_words(std::string_view s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace((unsigned char)s[i])) i++;
        const size_t from = i;
        while (i < s.size() && !std::isspace((unsigned char)s[i])) i++;
        if (i > from) out.emplace_back(s.substr(from, i - from));
    }
    return out;
}

/// The text after the n-th word (trimmed), for a verb whose last argument is free text
inline std::string rest_after_words(std::string_view s, size_t n) {
    size_t i = 0;
    for (size_t w = 0; w < n; w++) {
        while (i < s.size() && std::isspace((unsigned char)s[i])) i++;
        while (i < s.size() && !std::isspace((unsigned char)s[i])) i++;
    }
    while (i < s.size() && std::isspace((unsigned char)s[i])) i++;
    size_t end = s.size();
    while (end > i && std::isspace((unsigned char)s[end - 1])) end--;
    return std::string(s.substr(i, end - i));
}

inline bool word_float(const std::string& w, float* out) {
    if (w.empty()) return false;
    char* end = nullptr;
    *out = std::strtof(w.c_str(), &end);
    return end && *end == 0 && std::isfinite(*out);
}

inline bool word_switch(const std::string& w, bool* out) {
    if (w == "on" || w == "true" || w == "1") return *out = true, true;
    if (w == "off" || w == "false" || w == "0") return *out = false, true;
    return false;
}

inline bool is_source_token(const std::string& w) {
    for (const char* t : {"placed", "object", "baked-point", "baked-spot", "baked-rect", "user"})
        if (w == t) return true;
    return false;
}

inline bool light_verb(std::string_view verb) {
    for (const char* v : {"select-light", "set", "add-light", "disable-light", "enable-light", "reset-light", "delete-light", "duplicate-light", "markers",
                          "calibrate", "emissive", "emissive-set", "reload-map", "frame", "ui-click", "set-kind", "show-rt", "rt-report", "reach", "hover-world", "click-world", "camera", "teleport-link", "goto-class", "surface", "mark", "exclude-piece", "remove-mark", "filter", "glow", "scope", "select-nearest", "cast-open", "cast-light", "ambient", "windows", "drag", "hover", "tab", "hover-actor", "click-actor", "depth-actor", "in-view", "add-light-at-pick", "move-light-to-pick", "move-light-to-next-click"})
        if (verb == v) return true;
    return false;
}

/// Whether a light verb takes arguments at all
inline bool light_verb_takes_arguments(std::string_view verb) {
    return !(verb == "add-light" || verb == "add-light-at-pick" || verb == "move-light-to-pick" || verb == "move-light-to-next-click" || verb == "disable-light" || verb == "enable-light" || verb == "reset-light" || verb == "delete-light" ||
             verb == "duplicate-light" || verb == "in-view" || verb == "rt-report" || verb == "reload-map" || verb == "frame" || verb == "show-rt" || verb == "cast-light" || verb == "cast-open" || verb == "exclude-piece");
}

/// "" when the arguments are well formed, else what is wrong with them
inline std::string light_verb_error(std::string_view verb, std::string_view args) {
    const std::vector<std::string> w = split_words(args);
    float f;
    bool b;
    if (!light_verb_takes_arguments(verb) && verb != "add-light-at-pick") {
        if (verb == "add-light") return w.size() <= 2 ? "" : "add-light takes a kind and a bone, no more";
        return w.empty() ? "" : std::string(verb) + " takes no arguments";
    }
    if (verb == "select-light") {
        if (w.size() < 2 || !is_source_token(w[0])) return "select-light takes a source (placed, object, baked-point, baked-spot, baked-rect, user) and a number or a name";
    } else if (verb == "set") {
        if (w.empty()) return "set takes a field and its values";
        static const struct { const char* name; int n; } fields[] = {{"position", 3}, {"direction", 3}, {"color", 3}, {"extent", 2}, {"intensity", 1}, {"range", 1},
                                                                       {"radius", 1}, {"inner", 1}, {"outer", 1}, {"roll", 1}, {"rt-size", 1}, {"rt-strength", 1}, {"rt-spread", 1}, {"rt-reach", 1},
                                                                       {"rt-tilt", 2}};
        for (const auto& fd : fields) {
            if (w[0] != fd.name) continue;
            if ((int)w.size() != fd.n + 1) return std::string("set ") + fd.name + " takes " + std::to_string(fd.n) + " numbers";
            for (size_t i = 1; i < w.size(); i++)
                if (!word_float(w[i], &f)) return std::string("set ") + fd.name + ": \"" + w[i] + "\" is not a number";
            return "";
        }
        if (w[0] == "enabled") return w.size() == 2 && word_switch(w[1], &b) ? "" : "set enabled takes on or off";
        if (w[0] == "label") return rest_after_words(args, 1).empty() ? "set label takes the text" : "";
        if (w[0] == "rt-shadows") return w.size() == 2 && word_switch(w[1], &b) ? "" : "set rt-shadows takes on or off";
        if (w[0] == "rt-mode") return w.size() == 2 && (w[1] == "normal" || w[1] == "tilted" || w[1] == "sun") ? "" : "set rt-mode takes normal, tilted or sun";
        if (w[0] == "rt-side") return w.size() == 2 && (w[1] == "front" || w[1] == "back" || w[1] == "both") ? "" : "set rt-side takes front, back or both";
        return "set: unknown field \"" + w[0] + "\"";
    } else if (verb == "markers") {
        if (w.size() != 2 || !is_source_token(w[0]) || !word_switch(w[1], &b)) return "markers takes a source and on or off";
    } else if (verb == "drag") {
        if (w.size() < 2 || w.size() > 4 || !(w[0] == "x" || w[0] == "y" || w[0] == "z") || !word_float(w[1], &f)) return "drag takes x, y or z, a distance in metres, and optionally frame and fine";
        for (size_t i = 2; i < w.size(); i++)
            if (w[i] != "frame" && w[i] != "fine") return "drag: \"" + w[i] + "\" is not frame or fine";
    } else if (verb == "hover") {
        float y;
        char tail;
        if (w.size() != 1 || (w[0] != "off" && std::sscanf(w[0].c_str(), "%f,%f%c", &f, &y, &tail) != 2)) return "hover takes X,Y or off";
    } else if (verb == "add-light-at-pick") {
        if (w.size() > 2) return "add-light-at-pick takes world or object, and a kind";
        for (const std::string& x : w)
            if (x != "world" && x != "object" && x != "point" && x != "spot" && x != "rectangle") return "add-light-at-pick: \"" + x + "\" is not world, object, point, spot or rectangle";
    } else if (verb == "hover-actor" || verb == "click-actor" || verb == "depth-actor") {
        float dy;
        if (w.size() != 1 && !(w.size() == 3 && word_float(w[1], &f) && word_float(w[2], &dy))) return std::string(verb) + " takes an actor's name and optionally two pixel offsets";
    } else if (verb == "tab") {
        if (w.size() != 1 || !(w[0] == "map" || w[0] == "selection" || w[0] == "lights" || w[0] == "scene" || w[0] == "calibration")) return "tab takes map, selection, lights, scene or calibration";
    } else if (verb == "windows") {
        if (w.size() != 1 || !word_switch(w[0], &b)) return "windows takes on or off";
    } else if (verb == "calibrate") {
        if (w.size() != 2) return "calibrate takes a name and a value";
        const std::string &n = w[0], &v = w[1];
        const bool ok = (n == "rotation-order" && (v == "XYZ" || v == "XZY" || v == "YXZ" || v == "YZX" || v == "ZXY" || v == "ZYX")) ||
                        ((n == "rotation-negate" || n == "boxes") && word_switch(v, &b)) || (n == "rect-extent" && (v == "half" || v == "whole")) ||
                        (n == "rect-normal" && (v == "plus" || v == "minus")) || ((n == "box-distance" || n == "box-max-side") && word_float(v, &f) && f > 0);
        if (!ok) return "calibrate: unknown name or value (rotation-order, rotation-negate, rect-extent, rect-normal, boxes, box-distance, box-max-side)";
    } else if (verb == "emissive") {
        if (w.empty()) return "emissive takes a material";
        if (w.size() == 2 && w[1] == "off") return "";
        if (w.size() != 1 && w.size() != 2 && w.size() != 5) return "emissive takes a material, then off, or a strength and optionally a colour R G B";
        for (size_t i = 1; i < w.size(); i++)
            if (!word_float(w[i], &f)) return "emissive: \"" + w[i] + "\" is not a number";
    } else if (verb == "set-kind") {
        if (w.size() != 1 || (w[0] != "point" && w[0] != "spot" && w[0] != "rectangle")) return "set-kind takes point, spot or rectangle";
    } else if (verb == "ui-click") {
        if (w.size() != 1 || w[0] != "reload") return "ui-click takes the widget's name: reload";
    } else if (verb == "emissive-set") {
        if (w.size() < 3) return "emissive-set takes a material, a field and its values";
        const std::string& n = w[1];
        if (n == "condition") return "";
        if (n == "blur" || n == "rt-spread" || n == "rt-reach") return w.size() == 3 && word_float(w[2], &f) ? "" : "emissive-set " + n + " takes one number";
        if (n == "rt-tilt") return w.size() == 4 && word_float(w[2], &f) && word_float(w[3], &f) ? "" : "emissive-set rt-tilt takes two numbers";
        if (n == "rt-mode") return w.size() == 3 && (w[2] == "normal" || w[2] == "tilted" || w[2] == "sun") ? "" : "emissive-set rt-mode takes normal, tilted or sun";
        if (n == "rt-side") return w.size() == 3 && (w[2] == "front" || w[2] == "back" || w[2] == "both") ? "" : "emissive-set rt-side takes front, back or both";
        return "emissive-set: unknown field \"" + n + "\" (blur, rt-spread, rt-tilt, rt-mode, rt-side, rt-reach, condition)";
    } else if (verb == "ambient") {
        if (w.empty()) return "ambient takes a mode";
        const size_t numbers = w.size() - 1;
        for (size_t i = 1; i < w.size(); i++)
            if (!word_float(w[i], &f)) return "ambient: \"" + w[i] + "\" is not a number";
        if (w[0] == "palette" && numbers == 0) return "";
        if (w[0] == "sky_average" && numbers <= 1) return "";
        if (w[0] == "fixed" && (numbers == 3 || numbers == 4 || numbers == 6 || numbers == 7)) return "";
        return "ambient takes palette, sky_average [intensity], fixed R G B [intensity] or fixed TR TG TB BR BG BB [intensity]";
    }
    return "";
}

}  // namespace mkwvk::editor_lights
