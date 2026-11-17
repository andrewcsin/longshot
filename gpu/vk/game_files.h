// (longshot) The player's own game files, read in memory only (never written anywhere): a file of a folder laid out as the game's
// romfs, a zstd frame with or without a dictionary, a little-endian SARC archive, and ZsFiles, which opens romfs/Pack/ZsDic.pack.zs
// (zstd, no dictionary; a SARC holding the game's *.zsdic dictionaries) and then reads any *.zs file of the romfs with the
// dictionary its frame names. vk_game_font.h reads the menu's fonts through it, progress_catalog.h the progress data. No Vulkan
// or ImGui here: tests/test_progress_catalog.py and tests/test_game_font.py check it on files of their own making.
// A file that cannot be read (missing, cut short, a frame that names a dictionary the pack does not have) is a value, never an
// exception: the readers answer false.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "zstd.h"

namespace mkwvk::game_files {

using Bytes = std::vector<unsigned char>;

inline bool read_file(const std::string& path, Bytes& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? (size_t)n : 0);
    const bool ok = n > 0 && fread(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok;
}
/// A zstd frame's content (its size in its header, at most 256 MB), with a dictionary or none
inline bool unzstd(const Bytes& in, ZSTD_DDict* dict, Bytes& out) {
    const unsigned long long size = ZSTD_getFrameContentSize(in.data(), in.size());
    if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN || size > (256u << 20)) return false;
    out.resize((size_t)size);
    ZSTD_DCtx* dc = ZSTD_createDCtx();
    if (!dc) return false;
    const size_t got = dict ? ZSTD_decompress_usingDDict(dc, out.data(), out.size(), in.data(), in.size(), dict)
                            : ZSTD_decompressDCtx(dc, out.data(), out.size(), in.data(), in.size());
    ZSTD_freeDCtx(dc);
    return !ZSTD_isError(got) && got == out.size();
}
/// A file of a little-endian SARC archive by its exact name
inline bool sarc_file(const Bytes& a, const char* want, Bytes& out) {
    auto u16 = [&](size_t o) { return (unsigned)(a[o] | a[o + 1] << 8); };
    auto u32 = [&](size_t o) { return (unsigned)(a[o] | a[o + 1] << 8 | a[o + 2] << 16 | (unsigned)a[o + 3] << 24); };
    if (a.size() < 0x20 || memcmp(a.data(), "SARC", 4) || u16(6) != 0xFEFF) return false;
    const size_t data = u32(0xC), sfat = 0x14, n = u16(sfat + 6), names = sfat + 12 + 16 * n + 8, len = strlen(want);
    for (size_t i = 0; i < n; i++) {
        const size_t node = sfat + 12 + 16 * i;
        if (node + 16 > a.size()) return false;
        const size_t name = names + (size_t)(u32(node + 4) & 0xFFFFFF) * 4;
        if (name > a.size() || a.size() - name < len + 1 || memcmp(a.data() + name, want, len + 1)) continue;   // (with its 0)
        const size_t s0 = u32(node + 8), s1 = u32(node + 12);
        if (data + s1 > a.size() || s1 < s0) return false;
        out.assign(a.begin() + data + s0, a.begin() + data + s1);
        return true;
    }
    return false;
}

/// One file of a SARC: its name and where its bytes are in the archive (the name points into the archive's own bytes)
struct SarcEntry {
    std::string_view name;
    size_t offset = 0, size = 0;
};
/// Every file of a little-endian SARC archive, in the archive's order; false (nothing kept) for an archive that is cut short, has
/// a name that does not end inside it or a file that does not lie inside it
inline bool sarc_entries(const Bytes& a, std::vector<SarcEntry>& out) {
    out.clear();
    auto u16 = [&](size_t o) { return (unsigned)(a[o] | a[o + 1] << 8); };
    auto u32 = [&](size_t o) { return (unsigned)(a[o] | a[o + 1] << 8 | a[o + 2] << 16 | (unsigned)a[o + 3] << 24); };
    if (a.size() < 0x20 || memcmp(a.data(), "SARC", 4) || u16(6) != 0xFEFF) return false;
    const size_t data = u32(0xC), sfat = 0x14, n = u16(sfat + 6), names = sfat + 12 + 16 * n + 8;
    for (size_t i = 0; i < n; i++) {
        const size_t node = sfat + 12 + 16 * i;
        if (node + 16 > a.size()) return out.clear(), false;
        const size_t name = names + (size_t)(u32(node + 4) & 0xFFFFFF) * 4, s0 = u32(node + 8), s1 = u32(node + 12);
        if (name >= a.size() || s1 < s0 || data > a.size() || s1 > a.size() - data) return out.clear(), false;
        const void* end = memchr(a.data() + name, 0, a.size() - name);
        if (!end) return out.clear(), false;
        SarcEntry e;
        e.name = std::string_view((const char*)a.data() + name, (size_t)((const unsigned char*)end - (a.data() + name)));
        e.offset = data + s0, e.size = s1 - s0;
        out.push_back(e);
    }
    return true;
}

/// A path made from UTF-8 text (the game folder may have any name)
inline std::filesystem::path utf8_path(const std::string& s) {
#if defined(__cpp_char8_t)
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
#else
    return std::filesystem::u8path(s);
#endif
}
inline std::string utf8_name(const std::filesystem::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

/// The game's files of a romfs folder: open() once (the dictionaries of the pack), then read() any file by its path from the
/// romfs ("GameData/GameDataList.Product.110.byml.zs"): a .zs file is decoded with the dictionary its frame names, any other
/// file is given as it is. read() and list() change nothing: any thread may call them once open() has returned.
class ZsFiles {
public:
    ZsFiles() = default;
    ZsFiles(const ZsFiles&) = delete;
    ZsFiles& operator=(const ZsFiles&) = delete;
    ~ZsFiles() {
        for (auto& d : dicts_) ZSTD_freeDDict(d.second);
    }
    /// Read the pack's dictionaries; false (error() says why) when the folder has no readable Pack/ZsDic.pack.zs with one
    bool open(std::string dir) {
        error_.clear();
        if (dir.empty()) return error_ = "no game folder", false;
        if (dir.back() != '/' && dir.back() != '\\') dir += '/';
        root_ = dir;
        Bytes packed, pack;
        if (!read_file(root_ + "Pack/ZsDic.pack.zs", packed)) return error_ = "the game folder has no Pack/ZsDic.pack.zs", false;
        if (!unzstd(packed, nullptr, pack)) return error_ = "Pack/ZsDic.pack.zs does not decode", false;
        std::vector<SarcEntry> files;
        if (!sarc_entries(pack, files)) return error_ = "Pack/ZsDic.pack.zs is not a SARC archive", false;
        for (const SarcEntry& e : files) {
            if (e.name.size() < 7 || e.name.substr(e.name.size() - 6) != ".zsdic") continue;
            ZSTD_DDict* dd = ZSTD_createDDict(pack.data() + e.offset, e.size);
            if (!dd) continue;
            const unsigned id = ZSTD_getDictID_fromDDict(dd);
            if (!id || dicts_.count(id)) {
                ZSTD_freeDDict(dd);
                continue;
            }
            dicts_[id] = dd;
        }
        if (dicts_.empty()) return error_ = "Pack/ZsDic.pack.zs holds no dictionary", false;
        return true;
    }
    const std::string& error() const { return error_; }
    size_t dictionaries() const { return dicts_.size(); }
    /// A file of the romfs, decoded when it is a .zs; false when it is missing, empty, cut short, or its frame names a dictionary
    /// the pack does not have
    bool read(const std::string& rel, Bytes& out) const {
        Bytes packed;
        if (root_.empty() || !read_file(root_ + rel, packed)) return false;
        if (rel.size() < 3 || rel.compare(rel.size() - 3, 3, ".zs") != 0) {
            out = std::move(packed);
            return true;
        }
        const unsigned id = ZSTD_getDictID_fromFrame(packed.data(), packed.size());
        if (!id) return unzstd(packed, nullptr, out);
        const auto d = dicts_.find(id);
        return d != dicts_.end() && unzstd(packed, d->second, out);
    }
    /// The names of a folder's entries (files and folders), sorted; none for a folder that is not there
    std::vector<std::string> list(const std::string& dir) const {
        std::vector<std::string> names;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(utf8_path(root_ + dir), ec), end; !ec && it != end; it.increment(ec))
            names.push_back(utf8_name(it->path().filename()));
        std::sort(names.begin(), names.end());
        return names;
    }

private:
    std::string root_, error_;
    std::map<unsigned, ZSTD_DDict*> dicts_;
};

}   // namespace mkwvk::game_files
