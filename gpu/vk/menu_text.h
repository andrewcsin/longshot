// TODO(l6s, the settings rework): this English + MKWVK_TEXT_SEP + JSON string is a bridge only. Settings texts are to cross
// as typed fields (key, vars); the bridge, the bug report and the pipeline report format from the key in English; mtext::plain
// and this separator format are then deleted.
// (longshot, version 70) A menu text made from a format: its key and its values, never the finished words alone. The menu
// system mod translates a declaration's texts (game/mods/menu, longshot/i18n's t(key, vars)): a text made from "%d of %d" is
// looked up as "%d of %d" and filled with 3 and 9 in the menu's language. docs/dev/reference/settings-declarations.md, A text.
//
// The text is its English, then MKWVK_TEXT_SEP and {"key": ..., "vars": [...]} in JSON: what reads it as English (the control
// bridge, the bug report, a log) takes the part before the separator (plain); the game side's settings-host gives the mod the
// key and its values. A value is a number, a string as it is (a monitor's, a key's name), or a text of its own, translated in
// turn (Key, Of: a control's name, a list of rows). A text with no separator is its own key (a literal: "Off", "Auto").
// A text too long for its buffer is put as its English alone.
//
// MKWVK_MTEXT_ENGLISH (a game-free check of a row's English, tests/): make gives the English alone, and mtext is a name
// outside mkwvk too, for code cut out of its namespace.
#pragma once

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>
#include <utility>

#ifndef MKWVK_TEXT_SEP
#define MKWVK_TEXT_SEP '\x1f'
#endif

namespace mkwvk::mtext {

/// A value that is a text of its own, translated by its key ("Jump", "Resolution")
struct Key {
    const char* key;
};
/// A value that is a text made already (make's): translated as its key and values
struct Of {
    std::string text;
};

/// A text's English: the part before the separator
inline std::string plain(const char* t) {
    if (!t) return "";
    const char* sep = std::strchr(t, MKWVK_TEXT_SEP);
    return sep ? std::string(t, (size_t)(sep - t)) : std::string(t);
}
inline std::string plain(const std::string& t) { return plain(t.c_str()); }

namespace detail {
inline void json_string(std::string& out, const char* s) {
    out += '"';
    for (const unsigned char* p = (const unsigned char*)(s ? s : ""); *p; p++) {
        const unsigned char c = *p;
        if (c == '"' || c == '\\') out += '\\', out += (char)c;
        else if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) {
            char u[8];
            std::snprintf(u, sizeof u, "\\u%04x", c);
            out += u;
        } else out += (char)c;
    }
    out += '"';
}
/// A text's {"key", "vars"} part (a literal's: itself, no values)
inline std::string json_of(const std::string& text) {
    const size_t sep = text.find(MKWVK_TEXT_SEP);
    if (sep != std::string::npos) return text.substr(sep + 1);
    std::string out = "{\"key\":";
    json_string(out, text.c_str());
    return out + ",\"vars\":[]}";
}
// (a value as printf takes it, and as JSON)
inline const char* arg(const char* s) { return s ? s : ""; }
inline const char* arg(const std::string& s) { return s.c_str(); }
inline const char* arg(const Key& k) { return k.key ? k.key : ""; }
template <class T, std::enable_if_t<std::is_arithmetic_v<T>, int> = 0> T arg(T v) { return v; }
struct Plain {   // (an Of's English, kept while the format is filled)
    std::string s;
};
inline Plain english(const Of& o) { return {plain(o.text)}; }
template <class T> const T& english(const T& v) { return v; }
inline const char* arg(const Plain& p) { return p.s.c_str(); }

inline void var(std::string& out, const char* s) { json_string(out, s); }
inline void var(std::string& out, const std::string& s) { json_string(out, s.c_str()); }
inline void var(std::string& out, const Key& k) { out += json_of(k.key ? k.key : ""); }
inline void var(std::string& out, const Of& o) { out += json_of(o.text); }
inline void var(std::string& out, char c) { const char s[2] = {c, 0}; json_string(out, s); }   // (%c: the character)
template <class T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, char>, int> = 0>
void var(std::string& out, T v) { out += std::to_string(v); }
template <class T, std::enable_if_t<std::is_floating_point_v<T>, int> = 0> void var(std::string& out, T v) {
    char b[40];
    std::snprintf(b, sizeof b, "%.17g", (double)v);
    out += b;
}

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#pragma GCC diagnostic ignored "-Wformat-security"
#endif
template <class... A> std::string fill(const char* key, const A&... a) {
    if constexpr (sizeof...(A) == 0) {
        return key;
    } else {
        const int n = std::snprintf(nullptr, 0, key, arg(a)...);
        if (n <= 0) return "";
        std::string out((size_t)n, '\0');
        std::snprintf(out.data(), (size_t)n + 1, key, arg(a)...);
        return out;
    }
}
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
template <class... A> std::string english_of(const char* key, const A&... a) { return fill(key, english(a)...); }
}  // namespace detail

/// The text of `key` filled with `a`: its English, the separator, then its key and values
template <class... A> std::string make(const char* key, const A&... a) {
    std::string out = detail::english_of(key, a...);
#ifdef MKWVK_MTEXT_ENGLISH
    return out;
#else
    // (the English must not hold a separator: a value's own, a name, would end it early)
    for (char& c : out)
        if (c == MKWVK_TEXT_SEP) c = ' ';
    out += MKWVK_TEXT_SEP;
    out += "{\"key\":";
    detail::json_string(out, key);
    out += ",\"vars\":[";
    [[maybe_unused]] bool first = true;
    ((out += first ? "" : ",", first = false, detail::var(out, a)), ...);
    return out + "]}";
#endif
}

/// make's text into buf (cap bytes), or its English alone when the whole does not fit: buf
template <class... A> const char* put(char* buf, size_t cap, const char* key, const A&... a) {
    if (!cap) return buf;
    const std::string t = make(key, a...);
    if (t.size() < cap) std::memcpy(buf, t.c_str(), t.size() + 1);
    else std::snprintf(buf, cap, "%s", plain(t).c_str());
    return buf;
}

}  // namespace mkwvk::mtext

#ifdef MKWVK_MTEXT_ENGLISH
namespace mtext = mkwvk::mtext;
#endif
