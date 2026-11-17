// (longshot) The game's own menu font, read from the player's game files, in memory only (vk_imgui.cpp; never written anywhere).
// romfs/Font2/Scalable/<name>.Nin_Ounce_NVN2.bfotf.zs is zstd with the dictionary zs.zsdic, kept in the SARC archive
// romfs/Pack/ZsDic.pack.zs (zstd, no dictionary). The .bfotf in it is an OpenType font behind an 8-byte header, XOR-ed with a
// 4-byte key: the first little-endian word is 0x18029a7f XOR the key, the second the font's size (big-endian) XOR the key.
// A font without Latin letters is not used (the menu would draw boxes): Libertinus is, then. No Vulkan or ImGui here:
// tests/test_game_font.py checks it on files of its own making.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "game_files.h"   // (read_file, unzstd, sarc_file: the game's files)
#include "zstd.h"

// (stb_truetype, as Dear ImGui has it: whether a font has Latin letters. Its own static copy, as imgui_draw.cpp has one)
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#ifndef STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#define STBRP_STATIC
#define STB_RECT_PACK_IMPLEMENTATION
#endif
#include "imstb_rectpack.h"   // (first, as ImGui does: stb_truetype then uses its rectangle packer, not a stand-in of its own)
#include "imstb_truetype.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace mkwvk::game_font {

using game_files::read_file;   // (vk_imgui.cpp and tests/test_game_font.cpp name them here)
using game_files::sarc_file;
using game_files::unzstd;

/// Whether a font draws the menu's letters: a glyph for 'A' and for 'a' (a font of another script draws every letter of the
/// menu as its empty box)
inline bool has_latin(const std::vector<unsigned char>& font) {
    if (font.size() < 12) return false;
    stbtt_fontinfo info;
    const int at = stbtt_GetFontOffsetForIndex(font.data(), 0);
    if (at < 0 || !stbtt_InitFont(&info, font.data(), at)) return false;
    return stbtt_FindGlyphIndex(&info, 'A') != 0 && stbtt_FindGlyphIndex(&info, 'a') != 0;
}
/// The OpenType font in a .bfotf (header checked: its size word, the font's own tag); empty when it is not one
inline std::vector<unsigned char> bfotf_font(const std::vector<unsigned char>& raw) {
    if (raw.size() < 16) return {};
    const uint32_t key = ((uint32_t)raw[0] | raw[1] << 8 | raw[2] << 16 | (uint32_t)raw[3] << 24) ^ 0x18029a7fu;
    unsigned char k[4];
    for (int i = 0; i < 4; i++) k[i] = (unsigned char)(key >> (8 * i));
    const uint32_t size = (uint32_t)(raw[4] ^ k[0]) << 24 | (uint32_t)(raw[5] ^ k[1]) << 16 | (uint32_t)(raw[6] ^ k[2]) << 8 |
                          (uint32_t)(raw[7] ^ k[3]);
    if (size != raw.size() - 8) return {};
    std::vector<unsigned char> font(raw.size() - 8);
    for (size_t i = 0; i < font.size(); i++) font[i] = raw[8 + i] ^ k[i & 3];
    if (memcmp(font.data(), "OTTO", 4) && memcmp(font.data(), "\0\1\0\0", 4)) return {};
    return font;
}

/// The game's fonts from a romfs folder: open() once (the dictionary), then read() each
struct Reader {
    std::string romfs;
    ZSTD_DDict* dict = nullptr;
    Reader() = default;
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    ~Reader() {
        if (dict) ZSTD_freeDDict(dict);
    }
    bool open(std::string dir) {
        if (dir.empty()) return false;
        if (dir.back() != '/' && dir.back() != '\\') dir += '/';
        romfs = dir;
        std::vector<unsigned char> packed, pack, zsdic;
        if (read_file(romfs + "Pack/ZsDic.pack.zs", packed) && unzstd(packed, nullptr, pack) && sarc_file(pack, "zs.zsdic", zsdic))
            dict = ZSTD_createDDict(zsdic.data(), zsdic.size());
        return dict != nullptr;
    }
    /// A font of another script by name, for the menu's fallback letters (vk_imgui.cpp script_fonts): the .bfotf or the .bfttf,
    /// whatever letters it has; empty when the files do not have it
    std::vector<unsigned char> read_script(const char* name) const {
        std::vector<unsigned char> packed, raw;
        if (!dict) return {};
        for (const char* ext : {".Nin_Ounce_NVN2.bfotf.zs", ".Nin_Ounce_NVN2.bfttf.zs"})
            if (read_file(romfs + "Font2/Scalable/" + name + ext, packed) && unzstd(packed, dict, raw)) return bfotf_font(raw);
        return {};
    }
    /// A font by name ("ClarimoUDPE-Regular"); empty when the files do not have it, or it has no Latin letters
    std::vector<unsigned char> read(const char* name) const {
        std::vector<unsigned char> packed, raw;
        if (!dict || !read_file(romfs + "Font2/Scalable/" + name + ".Nin_Ounce_NVN2.bfotf.zs", packed) || !unzstd(packed, dict, raw))
            return {};
        std::vector<unsigned char> font = bfotf_font(raw);
        if (!font.empty() && !has_latin(font)) font.clear();
        return font;
    }
};

} // namespace mkwvk::game_font
