// (longshot) A lazy reader of the game's BYML files (GameDataList, the placements, the RSDB tables), over a buffer the caller keeps.
// Little or big endian; string-keyed dictionaries (0xc1), arrays (0xc0), strings, bool, int32, uint32, int64, uint64, float, double,
// binary, null, and this engine's hash-keyed dictionaries (0x20: a u32 key, 0x21: a u64 key). Nothing is built: a Node is a
// pointer to the file, a type and one 32-bit value, so a file of 120,000 actors costs nothing until a field of one is asked for.
// Every access is checked against the file's size: a file that is cut short or lies about a count or an offset gives an invalid
// Node (type() == Type::Invalid; size() 0; every as_*() the default it is given), never a read outside the buffer. No Vulkan or
// ImGui here: tests/test_progress_catalog.py checks it on files of its own making.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace mkwvk::byml {

enum class Type : uint8_t { Invalid, Null, Bool, Int, UInt, Int64, UInt64, Float, Double, String, Binary, Array, Dict, HashDict };

class Node;

/// The file's header and tables. Keep the bytes alive as long as the Doc and its nodes are used.
class Doc {
public:
    Doc() = default;
    Doc(const unsigned char* data, size_t size) { open(data, size); }
    /// false (and an invalid root) when the bytes are not a BYML file of a version this reader knows
    bool open(const unsigned char* data, size_t size) {
        d_ = data, n_ = size, root_ = keys_ = strs_ = 0, nkeys_ = nstrs_ = 0, ok_ = false;
        if (!data || size < 16) return false;
        if (data[0] == 'Y' && data[1] == 'B') le_ = true;
        else if (data[0] == 'B' && data[1] == 'Y') le_ = false;
        else return false;
        const unsigned version = u16(2);
        if (version < 2 || version > 7) return false;
        keys_ = u32(4), strs_ = u32(8), root_ = u32(12);
        if (keys_ && !table(keys_, &nkeys_)) return false;
        if (strs_ && !table(strs_, &nstrs_)) return false;
        ok_ = true;
        return true;
    }
    bool valid() const { return ok_; }
    Node root() const;

    // (checked reads: 0 outside the file)
    bool within(size_t off, size_t len) const { return off <= n_ && len <= n_ - off; }
    unsigned u8(size_t o) const { return within(o, 1) ? d_[o] : 0u; }
    unsigned u16(size_t o) const {
        if (!within(o, 2)) return 0;
        return le_ ? (unsigned)(d_[o] | d_[o + 1] << 8) : (unsigned)(d_[o] << 8 | d_[o + 1]);
    }
    uint32_t u32(size_t o) const {
        if (!within(o, 4)) return 0;
        return le_ ? (uint32_t)d_[o] | (uint32_t)d_[o + 1] << 8 | (uint32_t)d_[o + 2] << 16 | (uint32_t)d_[o + 3] << 24
                   : (uint32_t)d_[o] << 24 | (uint32_t)d_[o + 1] << 16 | (uint32_t)d_[o + 2] << 8 | (uint32_t)d_[o + 3];
    }
    uint64_t u64(size_t o) const {
        if (!within(o, 8)) return 0;
        const uint64_t a = u32(o), b = u32(o + 4);
        return le_ ? a | b << 32 : a << 32 | b;
    }
    /// A container's count: the three bytes after its type byte
    uint32_t count24(size_t o) const {
        if (!within(o, 4)) return 0;
        return le_ ? (uint32_t)d_[o + 1] | (uint32_t)d_[o + 2] << 8 | (uint32_t)d_[o + 3] << 16
                   : (uint32_t)d_[o + 1] << 16 | (uint32_t)d_[o + 2] << 8 | (uint32_t)d_[o + 3];
    }
    /// The i-th string of the string table, or of the key table (ok: false when there is none such, or it does not end in the file)
    std::string_view string(uint32_t i, bool* ok = nullptr) const { return pooled(strs_, nstrs_, i, ok); }
    std::string_view key(uint32_t i) const { return pooled(keys_, nkeys_, i, nullptr); }
    uint32_t strings() const { return nstrs_; }
    uint32_t keys() const { return nkeys_; }
    const unsigned char* data() const { return d_; }
    size_t size() const { return n_; }

private:
    /// The key table and the string table are both nodes of type 0xc2: a count, then one offset more than that, then the strings
    bool table(size_t at, uint32_t* count) const {
        if (!within(at, 4) || d_[at] != 0xc2) return false;
        *count = count24(at);
        return within(at + 4, ((size_t)*count + 1) * 4);
    }
    std::string_view pooled(size_t table_at, uint32_t count, uint32_t i, bool* ok) const {
        if (ok) *ok = false;
        if (!table_at || i >= count) return {};
        const size_t off = u32(table_at + 4 + 4 * (size_t)i);
        if (off >= n_ - table_at) return {};
        const size_t at = table_at + off;
        const void* end = memchr(d_ + at, 0, n_ - at);
        if (!end) return {};
        if (ok) *ok = true;
        return std::string_view((const char*)d_ + at, (size_t)((const unsigned char*)end - (d_ + at)));
    }

    const unsigned char* d_ = nullptr;
    size_t n_ = 0;
    size_t keys_ = 0, strs_ = 0, root_ = 0;
    uint32_t nkeys_ = 0, nstrs_ = 0;
    bool le_ = true, ok_ = false;
    friend class Node;
};

/// One value of a file: a scalar, a string, or a container. Cheap to copy; valid while its Doc and the bytes are.
class Node {
public:
    Node() = default;

    Type type() const { return t_; }
    bool valid() const { return t_ != Type::Invalid; }
    explicit operator bool() const { return valid(); }
    /// Entries of an array, dictionary or hash dictionary; the length of a string; the bytes of a binary; else 0
    size_t size() const { return t_ == Type::String ? d_->string(v_).size() : n_; }

    /// The value under a string key of a dictionary (invalid when it has none, or this is no dictionary)
    Node at(std::string_view key) const {
        if (t_ != Type::Dict) return {};
        for (uint32_t i = 0; i < n_; i++)
            if (key_at(i) == key) return value_at(i);
        return {};
    }
    /// The value under a key of a hash dictionary (the keys of a 0x20 dictionary are 32 bits)
    Node at_hash(uint64_t key) const {
        if (t_ != Type::HashDict) return {};
        // (sorted by key in the files; searched in order so that a file that is not sorted still answers)
        for (uint32_t i = 0; i < n_; i++)
            if (hash_at(i) == key) return value_at(i);
        return {};
    }
    /// The i-th element of an array, or the i-th value of a dictionary or hash dictionary
    Node operator[](size_t i) const { return i < n_ ? value_at((uint32_t)i) : Node(); }
    /// The i-th key of a dictionary (empty for anything else)
    std::string_view key_at(uint32_t i) const {
        if (t_ != Type::Dict || i >= n_) return {};
        return d_->key(key_index(i));
    }
    /// The i-th key of a hash dictionary
    uint64_t hash_at(uint32_t i) const {
        if (t_ != Type::HashDict || i >= n_) return 0;
        return wide_ ? d_->u64(v_ + 4 + 12 * (size_t)i) : d_->u32(v_ + 4 + 8 * (size_t)i);
    }

    std::string_view as_string(std::string_view def = {}) const { return t_ == Type::String ? d_->string(v_) : def; }
    bool as_bool(bool def = false) const {
        if (t_ == Type::Bool) return v_ != 0;
        return is_integer() ? as_int() != 0 : def;
    }
    /// An integer of any width (a u64 above INT64_MAX wraps), a bool as 0 or 1; a float or double truncated
    int64_t as_int(int64_t def = 0) const {
        switch (t_) {
        case Type::Bool: return v_ != 0;
        case Type::Int: return (int32_t)v_;
        case Type::UInt: return (int64_t)v_;
        case Type::Int64: case Type::UInt64: return (int64_t)d_->u64(v_);
        case Type::Float: case Type::Double: return (int64_t)as_float();
        default: return def;
        }
    }
    uint64_t as_u64(uint64_t def = 0) const {
        switch (t_) {
        case Type::Bool: return v_ != 0;
        case Type::Int: return (uint64_t)(int64_t)(int32_t)v_;
        case Type::UInt: return v_;
        case Type::Int64: case Type::UInt64: return d_->u64(v_);
        default: return def;
        }
    }
    double as_float(double def = 0) const {
        switch (t_) {
        case Type::Float: {
            const uint32_t b = v_;
            float f;
            memcpy(&f, &b, 4);
            return f;
        }
        case Type::Double: {
            const uint64_t b = d_->u64(v_);
            double f;
            memcpy(&f, &b, 8);
            return f;
        }
        default: return is_integer() ? (double)as_int() : def;
        }
    }
    /// A binary's bytes (empty for any other node)
    std::string_view as_binary() const {
        return t_ == Type::Binary ? std::string_view((const char*)d_->d_ + v_ + 4, n_) : std::string_view();
    }

    /// for (Node v : node): the elements of an array, the values of a dictionary or hash dictionary (none for anything else)
    class Iter {
    public:
        Iter(const Node* n, uint32_t i) : n_(n), i_(i) {}
        Node operator*() const { return (*n_)[i_]; }
        Iter& operator++() { return ++i_, *this; }
        bool operator!=(const Iter& o) const { return i_ != o.i_; }

    private:
        const Node* n_;
        uint32_t i_;
    };
    Iter begin() const { return Iter(this, 0); }
    Iter end() const { return Iter(this, is_container() ? n_ : 0); }

private:
    friend class Doc;
    bool is_container() const { return t_ == Type::Array || t_ == Type::Dict || t_ == Type::HashDict; }
    bool is_integer() const {
        return t_ == Type::Bool || t_ == Type::Int || t_ == Type::UInt || t_ == Type::Int64 || t_ == Type::UInt64;
    }
    uint32_t key_index(uint32_t i) const {
        const size_t p = v_ + 4 + 8 * (size_t)i;
        return d_->le_ ? (uint32_t)(d_->u32(p) & 0xffffff) : d_->u32(p) >> 8;
    }

    /// The node a value of file type `t` and 32-bit word `v` is (what a container entry holds)
    static Node make(const Doc* d, unsigned t, uint32_t v) {
        Node n;
        n.d_ = d, n.v_ = v;
        switch (t) {
        case 0xd0: n.t_ = Type::Bool; break;
        case 0xd1: n.t_ = Type::Int; break;
        case 0xd2: n.t_ = Type::Float; break;
        case 0xd3: n.t_ = Type::UInt; break;
        case 0xd4: n.t_ = d->within(v, 8) ? Type::Int64 : Type::Invalid; break;
        case 0xd5: n.t_ = d->within(v, 8) ? Type::UInt64 : Type::Invalid; break;
        case 0xd6: n.t_ = d->within(v, 8) ? Type::Double : Type::Invalid; break;
        case 0xff: n.t_ = Type::Null; break;
        case 0xa0: {
            bool ok = false;
            d->string(v, &ok);
            if (ok) n.t_ = Type::String;
            break;
        }
        case 0xa1: case 0xa2:
            if (d->within(v, 4)) {
                const uint32_t len = d->u32(v);
                if (d->within((size_t)v + 4, len)) n.t_ = Type::Binary, n.n_ = len;
            }
            break;
        case 0xc0: {
            const size_t count = d->count24(v);
            if (d->within(v, 4) && d->d_[v] == 0xc0 && d->within((size_t)v + 4, ((count + 3) & ~(size_t)3) + 4 * count))
                n.t_ = Type::Array, n.n_ = (uint32_t)count;
            break;
        }
        case 0xc1: {
            const size_t count = d->count24(v);
            if (d->within(v, 4) && d->d_[v] == 0xc1 && d->within((size_t)v + 4, 8 * count)) n.t_ = Type::Dict, n.n_ = (uint32_t)count;
            break;
        }
        case 0x20: case 0x21: {
            const size_t count = d->count24(v), w = t == 0x20 ? 8 : 12;
            if (d->within(v, 4) && d->d_[v] == t && d->within((size_t)v + 4, (w + 1) * count))
                n.t_ = Type::HashDict, n.n_ = (uint32_t)count, n.wide_ = t == 0x21;
            break;
        }
        default: break;
        }
        return n;
    }
    Node value_at(uint32_t i) const {
        switch (t_) {
        case Type::Array: {
            const size_t types = v_ + 4, vals = types + ((n_ + 3) & ~(size_t)3);
            return make(d_, d_->u8(types + i), d_->u32(vals + 4 * (size_t)i));
        }
        case Type::Dict: {
            const size_t p = v_ + 4 + 8 * (size_t)i;
            return make(d_, d_->u8(p + 3), d_->u32(p + 4));
        }
        case Type::HashDict: {
            const size_t w = wide_ ? 12 : 8, types = v_ + 4 + w * (size_t)n_;
            return make(d_, d_->u8(types + i), d_->u32(v_ + 4 + w * (size_t)i + (wide_ ? 8 : 4)));
        }
        default: return {};
        }
    }

    const Doc* d_ = nullptr;
    Type t_ = Type::Invalid;
    bool wide_ = false;
    uint32_t v_ = 0;   // (a container's or a 64-bit value's offset, or the value itself)
    uint32_t n_ = 0;
};

inline Node Doc::root() const {
    if (!ok_ || !root_ || !within(root_, 4) || root_ > UINT32_MAX) return {};
    const unsigned t = d_[root_];
    return t == 0xc0 || t == 0xc1 || t == 0x20 || t == 0x21 ? Node::make(this, t, (uint32_t)root_) : Node();
}

}   // namespace mkwvk::byml
