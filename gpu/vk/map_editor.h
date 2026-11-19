// The map editor's pure logic: a scene's tags, their file (JSON, format version 1), the pick maths from a window pixel to
// the world and back, and the match of a world point or ray to a list of placed objects. No Vulkan, ImGui or file access:
// tests/test_map_editor.cpp checks it with invented data.
//
// CONVENTIONS (what a run in the game has to confirm; the questions are in the commit that adds this header)
//   Matrix:  Mat4 is 16 floats, ROW-major (m[row * 4 + col]); clip = M * (x, y, z, 1)^T, as the camera block's own projection
//            is read in temporal_note_scene_draw (gpu/vk/vk_temporal.cpp: its w row (0, 0, -1, 0) is the 4th row). A point in
//            front of the camera has clip w > 0 (an OpenGL-style projection: w = -z of the view).
//   Window:  pixels are continuous, x right and y down, the integer being a pixel's top-left corner (a pixel's centre is
//            +0.5). The picture is shown in a PresentRect (gpu/vk/vk_present_rect.h) of that window; the bars around a
//            letterboxed picture are outside it. Picture coordinates u, v run 0 to 1 over the rectangle, v down.
//   Depth:   a stored depth d is in 0 to 1 as the depth buffer holds it, 0 at the near plane and 1 at the far one, or the
//            other way round when reversed. The matrix's NDC z is -1 to 1 (OpenGL) or 0 to 1 (Vulkan: ndc_z_zero_to_one);
//            the viewport maps it to d by (z + 1) / 2 or z, and reversed takes 1 - d. A depth at the far end is the sky: no
//            world point.
//   Y:       the NDC's +y is towards the picture's bottom (plain Vulkan, flip_y false) or its top (a viewport of negative
//            height, as a GL-style matrix usually needs, flip_y true).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "vk_present_rect.h"

namespace mkwvk::map_editor {

// ============================ 1. the tags ============================

/// One tag: a placed object of the scene (hash != 0: the placement's 64-bit hash) or a world point (hash 0, has_point)
struct Tag {
    uint64_t hash = 0;
    std::string actor;   // the actor the tag was made for: a changed map shows when the hash now names another
    std::string kind;    // free text for now: "note", "emissive", "light"
    std::string label;
    bool has_point = false;   // a tag with no object has a world point
    float point[3] = {0, 0, 0};
};

struct TagSet {
    std::string scene;                                  // the scene's name
    std::map<std::string, std::string> made_against;    // what the tags were made against (free string fields)
    std::vector<Tag> tags;

    /// The tag of an object (hash 0 is no object: never found)
    const Tag* find(uint64_t hash) const {
        if (!hash) return nullptr;
        for (const Tag& t : tags)
            if (t.hash == hash) return &t;
        return nullptr;
    }
    Tag* find(uint64_t hash) { return const_cast<Tag*>(static_cast<const TagSet*>(this)->find(hash)); }
    /// Adds a tag, or replaces the object's one of the same hash (hash 0: a point tag, always added). true: replaced
    bool add_or_replace(const Tag& t) {
        if (Tag* old = find(t.hash)) return *old = t, true;
        tags.push_back(t);
        return false;
    }
    /// Removes the object's tag. true: there was one
    bool remove(uint64_t hash) {
        if (!hash) return false;
        for (size_t i = 0; i < tags.size(); i++)
            if (tags[i].hash == hash) return tags.erase(tags.begin() + (std::ptrdiff_t)i), true;
        return false;
    }
    /// Removes the tag at an index (a point tag has no hash). true: it existed
    bool remove_at(size_t i) {
        if (i >= tags.size()) return false;
        return tags.erase(tags.begin() + (std::ptrdiff_t)i), true;
    }
};

// ============================ 2. the file ============================

constexpr int kFormatVersion = 1;

/// Why a text did not load, and where (offset in bytes, line and column from 1)
struct LoadError {
    size_t offset = 0, line = 1, column = 1;
    std::string message;
    std::string text() const {
        return "line " + std::to_string(line) + ", column " + std::to_string(column) + ": " + message;
    }
};

namespace detail {

/// The length of the valid UTF-8 sequence at s[i] (1 to 4), 0 when it is not one (no overlong, surrogate or > U+10FFFF)
inline size_t utf8_len(std::string_view s, size_t i) {
    const auto b = [&](size_t k) { return (unsigned char)s[i + k]; };
    const size_t left = s.size() - i;
    const unsigned c = b(0);
    if (c < 0x80) return 1;
    const auto cont = [&](size_t k) { return (b(k) & 0xC0) == 0x80; };
    if (c >= 0xC2 && c <= 0xDF) return left >= 2 && cont(1) ? 2 : 0;
    if (c >= 0xE0 && c <= 0xEF) {
        if (left < 3 || !cont(1) || !cont(2)) return 0;
        if (c == 0xE0 && b(1) < 0xA0) return 0;
        if (c == 0xED && b(1) > 0x9F) return 0;
        return 3;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        if (left < 4 || !cont(1) || !cont(2) || !cont(3)) return 0;
        if (c == 0xF0 && b(1) < 0x90) return 0;
        if (c == 0xF4 && b(1) > 0x8F) return 0;
        return 4;
    }
    return 0;
}

inline void put_utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) out += (char)cp;
    else if (cp < 0x800) out += (char)(0xC0 | cp >> 6), out += (char)(0x80 | (cp & 0x3F));
    else if (cp < 0x10000)
        out += (char)(0xE0 | cp >> 12), out += (char)(0x80 | ((cp >> 6) & 0x3F)), out += (char)(0x80 | (cp & 0x3F));
    else
        out += (char)(0xF0 | cp >> 18), out += (char)(0x80 | ((cp >> 12) & 0x3F)), out += (char)(0x80 | ((cp >> 6) & 0x3F)),
            out += (char)(0x80 | (cp & 0x3F));
}

/// A JSON string for s: quotes and backslashes escaped, controls as \u00XX, valid UTF-8 as it is, invalid bytes as U+FFFD
inline void write_string(std::string& out, std::string_view s) {
    static const char* hex = "0123456789abcdef";
    out += '"';
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        if (c == '"') out += "\\\"", i++;
        else if (c == '\\') out += "\\\\", i++;
        else if (c == '\n') out += "\\n", i++;
        else if (c == '\r') out += "\\r", i++;
        else if (c == '\t') out += "\\t", i++;
        else if (c < 0x20) out += "\\u00", out += hex[c >> 4], out += hex[c & 15], i++;
        else if (c < 0x80) out += (char)c, i++;
        else if (const size_t n = utf8_len(s, i)) out.append(s.data() + i, n), i += n;
        else put_utf8(out, 0xFFFD), i++;
    }
    out += '"';
}

/// The shortest %g text of f that reads back as f; a non-finite value and -0 are 0
inline std::string float_text(float f) {
    if (!std::isfinite(f) || f == 0.0f) f = 0.0f;
    char buf[40];
    for (int prec = 1; prec <= 9; prec++) {
        std::snprintf(buf, sizeof buf, "%.*g", prec, (double)f);
        if (std::strtof(buf, nullptr) == f) break;
    }
    return buf;
}

inline std::string hash_text(uint64_t h) {
    char buf[20];
    std::snprintf(buf, sizeof buf, "%016llx", (unsigned long long)h);
    return buf;
}

/// The order tags are written in: hash, then point (a non-finite or unused coordinate counts as 0), then the texts
inline bool tag_before(const Tag& a, const Tag& b) {
    const auto coord = [](const Tag& t, int k) { return t.has_point && std::isfinite(t.point[k]) ? t.point[k] : 0.0f; };
    const auto pos = [&](const Tag& t) { return std::make_tuple(t.hash, t.has_point, coord(t, 0), coord(t, 1), coord(t, 2)); };
    if (pos(a) != pos(b)) return pos(a) < pos(b);
    return std::tie(a.kind, a.label, a.actor) < std::tie(b.kind, b.label, b.actor);
}

// ---- reading: a generic value tree first, so that a newer version is told before any other mismatch ----

struct Value {
    enum Type { kNull, kBool, kNumber, kString, kArray, kObject } type = kNull;
    size_t offset = 0;
    bool boolean = false;
    std::string text;               // a string's contents, or a number's text
    std::vector<Value> items;       // an array's, or an object's values
    std::vector<std::string> keys;  // an object's keys, in file order
    const Value* member(const char* key) const {
        for (size_t i = 0; i < keys.size(); i++)
            if (keys[i] == key) return &items[i];
        return nullptr;
    }
};

class Parser {
public:
    explicit Parser(std::string_view s) : s_(s) {}
    bool document(Value* out) {
        if (s_.size() >= 3 && s_.substr(0, 3) == "\xEF\xBB\xBF") i_ = 3;   // (a byte order mark an editor added)
        if (!value(out, 0)) return false;
        ws();
        return i_ == s_.size() || fail("text after the document");
    }
    bool fail(const char* msg) {
        if (err_.message.empty()) err_.message = msg, err_.offset = i_;
        return false;
    }
    LoadError error() const { return finish(err_.offset, err_.message); }
    LoadError finish(size_t offset, const std::string& message) const {
        LoadError e;
        e.offset = std::min(offset, s_.size()), e.message = message;
        for (size_t k = 0; k < e.offset; k++) {
            if (s_[k] == '\n') e.line++, e.column = 1;
            else e.column++;
        }
        return e;
    }

private:
    static constexpr int kMaxDepth = 64;
    std::string_view s_;
    size_t i_ = 0;
    LoadError err_;

    void ws() {
        while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) i_++;
    }
    bool literal(const char* word, Value* v, Value::Type type, bool b) {
        const std::string_view w(word);
        if (s_.substr(i_, w.size()) != w) return fail("unexpected character");
        i_ += w.size(), v->type = type, v->boolean = b;
        return true;
    }
    bool value(Value* v, int depth) {
        ws();
        v->offset = i_;
        if (i_ >= s_.size()) return fail("the document ends early");
        switch (s_[i_]) {
        case '{': return object(v, depth);
        case '[': return array(v, depth);
        case '"': return v->type = Value::kString, string(&v->text);
        case 't': return literal("true", v, Value::kBool, true);
        case 'f': return literal("false", v, Value::kBool, false);
        case 'n': return literal("null", v, Value::kNull, false);
        default: return number(v);
        }
    }
    bool digits() {
        const size_t from = i_;
        while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') i_++;
        return i_ > from || fail("a digit was expected");
    }
    bool number(Value* v) {
        const size_t from = i_;
        if (s_[i_] == '-') i_++;
        if (i_ >= s_.size()) return fail("the document ends early");
        if (s_[i_] == '0') i_++;
        else if (s_[i_] >= '1' && s_[i_] <= '9') digits();
        else return fail("unexpected character");
        if (i_ < s_.size() && s_[i_] == '.' && (i_++, !digits())) return false;
        if (i_ < s_.size() && (s_[i_] == 'e' || s_[i_] == 'E')) {
            i_++;
            if (i_ < s_.size() && (s_[i_] == '+' || s_[i_] == '-')) i_++;
            if (!digits()) return false;
        }
        v->type = Value::kNumber, v->text.assign(s_.substr(from, i_ - from));
        return true;
    }
    bool hex4(unsigned* out) {
        if (s_.size() - i_ < 4) return fail("the document ends early");
        unsigned v = 0;
        for (int k = 0; k < 4; k++) {
            const char c = s_[i_ + (size_t)k];
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) return i_ += (size_t)k, fail("a hexadecimal digit was expected");
            v = v << 4 | (unsigned)d;
        }
        i_ += 4, *out = v;
        return true;
    }
    bool unicode_escape(std::string* out) {
        unsigned cp = 0;
        if (!hex4(&cp)) return false;
        if (cp >= 0xDC00 && cp <= 0xDFFF) return fail("a low surrogate with no high one");
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            unsigned lo = 0;
            if (s_.substr(i_, 2) != "\\u") return fail("a high surrogate with no low one");
            i_ += 2;
            if (!hex4(&lo)) return false;
            if (lo < 0xDC00 || lo > 0xDFFF) return fail("a high surrogate with no low one");
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
        }
        put_utf8(*out, cp);
        return true;
    }
    bool escape(std::string* out) {
        if (i_ >= s_.size()) return fail("the document ends early");
        const char c = s_[i_++];
        switch (c) {
        case '"': case '\\': case '/': *out += c; return true;
        case 'b': *out += '\b'; return true;
        case 'f': *out += '\f'; return true;
        case 'n': *out += '\n'; return true;
        case 'r': *out += '\r'; return true;
        case 't': *out += '\t'; return true;
        case 'u': return unicode_escape(out);
        default: return i_--, fail("not an escape");
        }
    }
    bool string(std::string* out) {
        i_++;   // the opening quote
        out->clear();
        for (;;) {
            if (i_ >= s_.size()) return fail("the string is not closed");
            const unsigned char c = (unsigned char)s_[i_];
            if (c == '"') return i_++, true;
            if (c < 0x20) return fail("a control character in a string");
            if (c == '\\') {
                i_++;
                if (!escape(out)) return false;
            } else if (const size_t n = utf8_len(s_, i_)) {
                out->append(s_.data() + i_, n), i_ += n;
            } else {
                return fail("not valid UTF-8");
            }
        }
    }
    bool array(Value* v, int depth) {
        if (depth >= kMaxDepth) return fail("nested too deeply");
        v->type = Value::kArray;
        i_++;
        ws();
        if (i_ < s_.size() && s_[i_] == ']') return i_++, true;
        for (;;) {
            v->items.emplace_back();
            if (!value(&v->items.back(), depth + 1)) return false;
            ws();
            if (i_ >= s_.size()) return fail("the document ends early");
            if (s_[i_] == ',') { i_++; continue; }
            if (s_[i_] == ']') return i_++, true;
            return fail("a comma or a closing bracket was expected");
        }
    }
    bool object(Value* v, int depth) {
        if (depth >= kMaxDepth) return fail("nested too deeply");
        v->type = Value::kObject;
        i_++;
        ws();
        if (i_ < s_.size() && s_[i_] == '}') return i_++, true;
        std::set<std::string> seen;
        for (;;) {
            ws();
            if (i_ >= s_.size()) return fail("the document ends early");
            if (s_[i_] != '"') return fail("a key was expected");
            std::string key;
            const size_t at = i_;
            if (!string(&key)) return false;
            if (!seen.insert(key).second) return i_ = at, fail("a key twice in one object");
            ws();
            if (i_ >= s_.size() || s_[i_] != ':') return fail(i_ >= s_.size() ? "the document ends early" : "a colon was expected");
            i_++;
            v->keys.push_back(key), v->items.emplace_back();
            if (!value(&v->items.back(), depth + 1)) return false;
            ws();
            if (i_ >= s_.size()) return fail("the document ends early");
            if (s_[i_] == ',') { i_++; continue; }
            if (s_[i_] == '}') return i_++, true;
            return fail("a comma or a closing brace was expected");
        }
    }
};

/// What the tree must be to be a tag file: a problem is a message at a value's offset
struct Problem {
    size_t offset = 0;
    std::string message;
};

inline bool want_string(const Value* v, std::string* out, const char* what, Problem* p) {
    if (!v) return true;   // (left out: the default)
    if (v->type != Value::kString) return p->offset = v->offset, p->message = std::string(what) + " must be a string", false;
    return *out = v->text, true;
}

inline bool read_hash(const Value& v, uint64_t* out, Problem* p) {
    if (v.type != Value::kString || v.text.size() != 16)
        return p->offset = v.offset, p->message = "a hash is 16 hexadecimal digits in a string", false;
    uint64_t h = 0;
    for (char c : v.text) {
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return p->offset = v.offset, p->message = "a hash is 16 hexadecimal digits in a string", false;
        h = h << 4 | (uint64_t)d;
    }
    return *out = h, true;
}

inline bool read_point(const Value& v, float out[3], Problem* p) {
    if (v.type != Value::kArray || v.items.size() != 3)
        return p->offset = v.offset, p->message = "a point is an array of three numbers", false;
    for (size_t k = 0; k < 3; k++) {
        const Value& n = v.items[k];
        if (n.type != Value::kNumber) return p->offset = n.offset, p->message = "a point is an array of three numbers", false;
        out[k] = std::strtof(n.text.c_str(), nullptr);
        if (!std::isfinite(out[k])) return p->offset = n.offset, p->message = "a number out of range", false;
    }
    return true;
}

inline bool read_tag(const Value& v, Tag* t, Problem* p) {
    if (v.type != Value::kObject) return p->offset = v.offset, p->message = "a tag is an object", false;
    if (!want_string(v.member("actor"), &t->actor, "actor", p) || !want_string(v.member("kind"), &t->kind, "kind", p) ||
        !want_string(v.member("label"), &t->label, "label", p))
        return false;
    const Value* h = v.member("hash");
    const Value* pt = v.member("point");
    if (h && !read_hash(*h, &t->hash, p)) return false;
    if (pt && (!read_point(*pt, t->point, p) || !(t->has_point = true))) return false;
    if (h && !t->hash) return p->offset = h->offset, p->message = "a hash of 0 is no object: leave it out", false;
    if (!h && !pt) return p->offset = v.offset, p->message = "a tag has a hash or a point", false;
    return true;
}

inline bool read_made_against(const Value& v, std::map<std::string, std::string>* out, Problem* p) {
    if (v.type != Value::kObject) return p->offset = v.offset, p->message = "made_against is an object", false;
    for (size_t k = 0; k < v.keys.size(); k++) {
        if (v.items[k].type != Value::kString)
            return p->offset = v.items[k].offset, p->message = "a made_against field is a string", false;
        (*out)[v.keys[k]] = v.items[k].text;
    }
    return true;
}

inline bool read_document(const Value& root, TagSet* out, Problem* p) {
    if (root.type != Value::kObject) return p->offset = root.offset, p->message = "the document is an object", false;
    const Value* f = root.member("format");
    if (!f) return p->offset = root.offset, p->message = "no format version", false;
    if (f->type != Value::kNumber || f->text.find_first_of(".eE-") != std::string::npos || f->text.size() > 9 || f->text == "0")
        return p->offset = f->offset, p->message = "the format version is a positive whole number", false;
    if (std::atoi(f->text.c_str()) > kFormatVersion)
        return p->offset = f->offset,
               p->message = "format version " + f->text + " is newer than this program's " + std::to_string(kFormatVersion) +
                            ": it was saved by a newer version",
               false;
    const Value* scene = root.member("scene");
    if (!scene || scene->type != Value::kString)
        return p->offset = scene ? scene->offset : root.offset, p->message = "the scene's name is a string", false;
    TagSet set;
    set.scene = scene->text;
    if (const Value* m = root.member("made_against"); m && !read_made_against(*m, &set.made_against, p)) return false;
    const Value* tags = root.member("tags");
    if (!tags || tags->type != Value::kArray)
        return p->offset = tags ? tags->offset : root.offset, p->message = "tags is an array", false;
    std::set<uint64_t> hashes;
    for (const Value& tv : tags->items) {
        Tag t;
        if (!read_tag(tv, &t, p)) return false;
        if (t.hash && !hashes.insert(t.hash).second) return p->offset = tv.offset, p->message = "a hash twice", false;
        set.tags.push_back(std::move(t));
    }
    return *out = std::move(set), true;
}

}  // namespace detail

/// The text of a scene's tags: format version 1, 2-space indent, LF, the tags ordered by hash (then point), made_against by
/// key, a newline at the end. The same tags always give the same bytes, and reading it back and writing it again gives it again.
/// (A string that is not valid UTF-8 is written with U+FFFD for its bad bytes.)
inline std::string write_tags(const TagSet& set) {
    using namespace detail;
    std::vector<const Tag*> order;
    for (const Tag& t : set.tags) order.push_back(&t);
    std::stable_sort(order.begin(), order.end(),
                     [](const Tag* a, const Tag* b) { return tag_before(*a, *b); });
    std::string out = "{\n  \"format\": " + std::to_string(kFormatVersion) + ",\n  \"scene\": ";
    write_string(out, set.scene);
    out += ",\n  \"made_against\": ";
    if (set.made_against.empty()) out += "{}";
    else {
        out += "{\n";
        for (auto it = set.made_against.begin(); it != set.made_against.end(); ++it) {
            out += "    ", write_string(out, it->first), out += ": ", write_string(out, it->second);
            out += std::next(it) == set.made_against.end() ? "\n" : ",\n";
        }
        out += "  }";
    }
    out += ",\n  \"tags\": ";
    if (order.empty()) out += "[]";
    else {
        out += "[\n";
        for (size_t i = 0; i < order.size(); i++) {
            const Tag& t = *order[i];
            out += "    {\n";
            if (t.hash) out += "      \"hash\": \"" + hash_text(t.hash) + "\",\n";
            out += "      \"actor\": ", write_string(out, t.actor);
            out += ",\n      \"kind\": ", write_string(out, t.kind);
            out += ",\n      \"label\": ", write_string(out, t.label);
            if (t.has_point)
                out += ",\n      \"point\": [" + float_text(t.point[0]) + ", " + float_text(t.point[1]) + ", " +
                       float_text(t.point[2]) + "]";
            out += i + 1 == order.size() ? "\n    }\n" : "\n    },\n";
        }
        out += "  ]";
    }
    return out + "\n}\n";
}

/// Reads a tag file. Strict about what it understands (types, the hash's form, a hash twice, the format version: a newer one
/// is refused, saying so) and tolerant of what it does not (unknown fields at any level are ignored). false: *err says why and
/// where; *out is left as it was. Any bytes are safe.
inline bool read_tags(std::string_view text, TagSet* out, LoadError* err) {
    detail::Parser parser(text);
    detail::Value root;
    if (!parser.document(&root)) return *err = parser.error(), false;
    detail::Problem p;
    TagSet set;
    if (!detail::read_document(root, &set, &p)) return *err = parser.finish(p.offset, p.message), false;
    return *out = std::move(set), true;
}

// ============================ 3. the pick maths ============================

struct Mat4 {
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};   // row-major: m[row * 4 + col]
};

struct DepthConvention {
    bool ndc_z_zero_to_one = false;   // the matrix's NDC z is 0 to 1 (Vulkan), not -1 to 1 (OpenGL)
    bool reversed = false;            // the stored depth is 1 at the near plane and 0 at the far one
    bool flip_y = false;              // NDC +y is towards the picture's top (a viewport of negative height)
};

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

namespace detail {

/// M * (x, y, z, w) in double
inline void transform(const Mat4& a, const double v[4], double out[4]) {
    for (int r = 0; r < 4; r++) {
        out[r] = 0;
        for (int c = 0; c < 4; c++) out[r] += (double)a.m[r * 4 + c] * v[c];
    }
}

/// The inverse of M by Gauss-Jordan elimination with partial pivoting; false when singular or not finite
inline bool invert(const Mat4& a, double inv[16]) {
    double w[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) w[r][c] = a.m[r * 4 + c], w[r][4 + c] = r == c ? 1.0 : 0.0;
    for (int col = 0; col < 4; col++) {
        int best = col;
        for (int r = col + 1; r < 4; r++)
            if (std::fabs(w[r][col]) > std::fabs(w[best][col])) best = r;
        if (!(std::fabs(w[best][col]) > 1e-30)) return false;
        for (int c = 0; c < 8; c++) std::swap(w[col][c], w[best][c]);
        const double d = w[col][col];
        for (int c = 0; c < 8; c++) w[col][c] /= d;
        for (int r = 0; r < 4; r++) {
            if (r == col) continue;
            const double f = w[r][col];
            for (int c = 0; c < 8; c++) w[r][c] -= f * w[col][c];
        }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            inv[r * 4 + c] = w[r][4 + c];
            if (!std::isfinite(inv[r * 4 + c])) return false;
        }
    return true;
}

/// The NDC z of a normalised depth s (0 near, 1 far)
inline double ndc_z_of(double s, const DepthConvention& c) { return c.ndc_z_zero_to_one ? s : 2.0 * s - 1.0; }

/// The world point of NDC (x, y) at normalised depth s; false when it is at infinity or not finite
inline bool unproject(const double inv[16], double nx, double ny, double s, const DepthConvention& c, double out[3]) {
    const double clip[4] = {nx, ny, ndc_z_of(s, c), 1.0};
    double w[4];
    for (int r = 0; r < 4; r++) w[r] = inv[r * 4] * clip[0] + inv[r * 4 + 1] * clip[1] + inv[r * 4 + 2] * clip[2] + inv[r * 4 + 3];
    if (!(std::fabs(w[3]) > 1e-30)) return false;
    for (int k = 0; k < 3; k++) {
        out[k] = w[k] / w[3];
        if (!std::isfinite(out[k])) return false;
    }
    return true;
}

}  // namespace detail

struct PickInput {
    float x = 0, y = 0;                 // the window pixel (continuous: add 0.5 to an integer pixel for its centre)
    PresentRect rect = {0, 0, 0, 0};    // where the picture is shown in the window (letterbox bars are outside it)
    uint32_t scene_w = 0, scene_h = 0;  // the scene's size in pixels (the depth buffer's)
    bool has_depth = false;
    float depth = 0;                    // the stored depth at the scene pixel the result names (see DepthConvention)
    DepthConvention conv;
    Mat4 view_proj;
};

struct PickResult {
    bool inside = false;      // the pixel is in the picture; all else is set only then
    float u = 0, v = 0;       // 0 to 1 over the picture, v down (also set, outside 0..1, when not inside)
    float ndc_x = 0, ndc_y = 0;
    uint32_t scene_x = 0, scene_y = 0;   // the scene pixel whose depth to read
    bool has_ray = false;     // the matrix could be inverted
    Vec3 ray_origin, ray_dir; // through the pixel, from the near plane, dir a unit vector
    bool has_point = false;   // a depth was given and is not the far one (the sky)
    Vec3 point;               // the world point there
};

inline PickResult pick(const PickInput& in) {
    PickResult r;
    const PresentRect& pr = in.rect;
    if (!pr.w || !pr.h) return r;
    r.u = (in.x - (float)pr.x) / (float)pr.w, r.v = (in.y - (float)pr.y) / (float)pr.h;
    if (!(r.u >= 0.0f && r.u < 1.0f && r.v >= 0.0f && r.v < 1.0f)) return r;
    r.inside = true;
    r.ndc_x = 2.0f * r.u - 1.0f;
    r.ndc_y = in.conv.flip_y ? 1.0f - 2.0f * r.v : 2.0f * r.v - 1.0f;
    if (in.scene_w && in.scene_h) {
        r.scene_x = std::min((uint32_t)(r.u * (float)in.scene_w), in.scene_w - 1);
        r.scene_y = std::min((uint32_t)(r.v * (float)in.scene_h), in.scene_h - 1);
    }
    double inv[16];
    if (!detail::invert(in.view_proj, inv)) return r;
    // (two points of the ray at normalised depths 0 (the near plane) and 0.5: any two do, and neither is at infinity)
    double a[3], b[3];
    if (detail::unproject(inv, r.ndc_x, r.ndc_y, 0.0, in.conv, a) && detail::unproject(inv, r.ndc_x, r.ndc_y, 0.5, in.conv, b)) {
        const double d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        const double len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (len > 0 && std::isfinite(len)) {
            r.has_ray = true;
            r.ray_origin = {(float)a[0], (float)a[1], (float)a[2]};
            r.ray_dir = {(float)(d[0] / len), (float)(d[1] / len), (float)(d[2] / len)};
        }
    }
    if (!in.has_depth || !(in.depth >= 0.0f && in.depth <= 1.0f)) return r;
    if (in.conv.reversed ? in.depth <= 0.0f : in.depth >= 1.0f) return r;   // the sky
    const double s = in.conv.reversed ? 1.0 - (double)in.depth : (double)in.depth;
    double p[3];
    if (detail::unproject(inv, r.ndc_x, r.ndc_y, s, in.conv, p)) r.has_point = true, r.point = {(float)p[0], (float)p[1], (float)p[2]};
    return r;
}

enum class ProjectStatus {
    kOk,        // in the picture
    kBehind,    // behind the camera or in front of the near plane: not drawn
    kBeyondFar, // past the far plane
    kOutside,   // in front of the camera but off the picture (x, y say where)
    kBadMatrix, // the point or the matrix is not finite
};

struct ProjectResult {
    ProjectStatus status = ProjectStatus::kBadMatrix;
    float x = 0, y = 0;   // the window pixel (continuous; set for kOk, kOutside and kBeyondFar)
    float depth = 0;      // the stored depth the point has (to compare with the depth buffer: is it hidden?)
};

/// The window pixel of a world point, for drawing a marker over a tagged object
inline ProjectResult project(const Mat4& view_proj, const Vec3& world, const DepthConvention& conv, const PresentRect& rect) {
    ProjectResult r;
    const double v[4] = {world.x, world.y, world.z, 1.0};
    double c[4];
    detail::transform(view_proj, v, c);
    if (!std::isfinite(c[0]) || !std::isfinite(c[1]) || !std::isfinite(c[2]) || !std::isfinite(c[3])) return r;
    if (!(c[3] > 1e-12)) return r.status = ProjectStatus::kBehind, r;
    const double nx = c[0] / c[3], ny = c[1] / c[3], nz = c[2] / c[3];
    const double s = conv.ndc_z_zero_to_one ? nz : (nz + 1.0) * 0.5;   // (0 near, 1 far)
    if (s < 0.0) return r.status = ProjectStatus::kBehind, r;
    const double u = (nx + 1.0) * 0.5, vv = conv.flip_y ? (1.0 - ny) * 0.5 : (ny + 1.0) * 0.5;
    r.x = (float)(rect.x + u * rect.w), r.y = (float)(rect.y + vv * rect.h), r.depth = (float)(conv.reversed ? 1.0 - s : s);
    if (s > 1.0) return r.status = ProjectStatus::kBeyondFar, r;
    r.status = u >= 0.0 && u < 1.0 && vv >= 0.0 && vv < 1.0 ? ProjectStatus::kOk : ProjectStatus::kOutside;
    return r;
}

// ============================ 4. the match ============================

struct Placed {
    uint64_t hash = 0;
    float pos[3] = {0, 0, 0};
    float radius = 0;   // 0: a point; the bounding sphere's radius otherwise
};

struct Ray {
    Vec3 origin, dir;   // dir need not be a unit vector (not zero)
};

struct Match {
    bool found = false;
    size_t index = 0;      // in the list
    uint64_t hash = 0;
    float distance = 0;    // from the object's surface (its centre less its radius, 0 inside); for a ray: to the ray
    float t = 0;           // a ray: the distance along it to the object's nearest point on it (0 for a point)
    bool tie = false;      // another object was as near (the lower hash was chosen: the same whatever the list's order)
};

namespace detail {

inline bool same_within(double a, double b) { return std::fabs(a - b) <= 1e-6 * (1.0 + std::fmax(std::fabs(a), std::fabs(b))); }

struct Candidate {
    size_t index;
    double key, distance, t;
};

/// The best candidate: the least key, then within a hair of it the lower hash (tie when more than one is within it)
inline Match choose(const std::vector<Placed>& list, const std::vector<Candidate>& cands) {
    Match m;
    if (cands.empty()) return m;
    double least = cands[0].key;
    for (const Candidate& c : cands) least = std::min(least, c.key);
    const Candidate* best = nullptr;
    int n = 0;
    for (const Candidate& c : cands) {
        if (!same_within(c.key, least)) continue;
        n++;
        if (!best || list[c.index].hash < list[best->index].hash) best = &c;
    }
    m.found = true, m.index = best->index, m.hash = list[best->index].hash;
    m.distance = (float)best->distance, m.t = (float)best->t, m.tie = n > 1;
    return m;
}

}  // namespace detail

/// The object nearest to a world point whose surface is within tolerance of it (world units; negative counts as 0). Nothing
/// near, an empty list or a point that is not finite: not found. Ties go to the lower hash, whatever the list's order.
inline Match nearest_to_point(const std::vector<Placed>& list, const Vec3& p, float tolerance) {
    std::vector<detail::Candidate> cands;
    const double tol = tolerance > 0 ? tolerance : 0.0;
    for (size_t i = 0; i < list.size(); i++) {
        const Placed& o = list[i];
        const double dx = (double)o.pos[0] - p.x, dy = (double)o.pos[1] - p.y, dz = (double)o.pos[2] - p.z;
        const double d = std::sqrt(dx * dx + dy * dy + dz * dz) - (o.radius > 0 ? (double)o.radius : 0.0);
        if (!std::isfinite(d)) continue;
        const double surface = d > 0 ? d : 0.0;
        if (surface <= tol) cands.push_back({i, surface, surface, 0.0});
    }
    return detail::choose(list, cands);
}

/// The object a ray meets: the nearest along it of those whose surface is within tolerance (world units) of the ray; one that
/// is behind the origin counts only when the origin is within tolerance of it. Ties (the same distance along the ray) go to
/// the nearer to the ray, then to the lower hash.
inline Match nearest_to_ray(const std::vector<Placed>& list, const Ray& ray, float tolerance) {
    std::vector<detail::Candidate> cands;
    const double len = std::sqrt((double)ray.dir.x * ray.dir.x + (double)ray.dir.y * ray.dir.y + (double)ray.dir.z * ray.dir.z);
    if (!(len > 0) || !std::isfinite(len)) return {};
    const double d[3] = {ray.dir.x / len, ray.dir.y / len, ray.dir.z / len};
    const double tol = tolerance > 0 ? tolerance : 0.0;
    for (size_t i = 0; i < list.size(); i++) {
        const Placed& o = list[i];
        const double rel[3] = {o.pos[0] - (double)ray.origin.x, o.pos[1] - (double)ray.origin.y, o.pos[2] - (double)ray.origin.z};
        double t = rel[0] * d[0] + rel[1] * d[1] + rel[2] * d[2];
        if (t < 0) t = 0;
        const double q[3] = {rel[0] - t * d[0], rel[1] - t * d[1], rel[2] - t * d[2]};
        const double perp = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]) - (o.radius > 0 ? (double)o.radius : 0.0);
        if (!std::isfinite(perp) || !std::isfinite(t)) continue;
        const double dist = perp > 0 ? perp : 0.0;
        if (dist <= tol) cands.push_back({i, t, dist, t});
    }
    if (cands.empty()) return {};
    // (equal along the ray: the nearer to it decides; detail::choose then takes the lower hash of what is still equal)
    double least = cands[0].key;
    for (const detail::Candidate& c : cands) least = std::min(least, c.key);
    std::vector<detail::Candidate> front;
    double closest = 1e300;
    for (const detail::Candidate& c : cands)
        if (detail::same_within(c.key, least)) closest = std::min(closest, c.distance);
    for (detail::Candidate c : cands)
        if (detail::same_within(c.key, least) && detail::same_within(c.distance, closest)) c.key = least, front.push_back(c);
    Match m = detail::choose(list, front);
    int equal = 0;
    for (const detail::Candidate& c : cands) equal += detail::same_within(c.key, least) && detail::same_within(c.distance, closest);
    m.tie = equal > 1;
    return m;
}

}  // namespace mkwvk::map_editor
