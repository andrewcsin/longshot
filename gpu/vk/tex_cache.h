// (longshot) Prepared textures kept on disk: a decoded ASTC texture's final image, as the GPU decode (and its BC3 or BC7
// re-encode) left it, kept in a file named by what it was made from, so that a later run that meets the same blocks copies the
// file into the image instead of decoding them again. On an integrated GPU a route's first uploads of decoded ASTC take seconds
// (a Raphael iGPU: 5.4-5.6 s of slow BC3 uploads a route, Kokiri Forest's two 1365 x 1365 x 90 arrays 1.8 s of one frame);
// the file reads at disk speed. Where the GPU decodes faster than a file reads (an RTX 4070 Ti decodes the two arrays in 66 ms)
// the cost model below says no, and nothing is read or written. (Those seconds were before the fast decoder: see default_on.)
//
// This header is the part with no Vulkan and no files: the key, the producer stamp, the file's header, the payload's layout and
// the copies' regions, which files go when the folder is over its size, and the cost model; then the store's interface, which
// tex_cache.cpp implements (the index, the writer and the files, no Vulkan either); vk_texture.cpp has the hooks (tex_cache_fill,
// tex_cache_capture, tex_cache_frame). The files are made from the player's
// game: they stay in the game folder's cache/textures and are never sent anywhere (vk_bug_report.cpp gathers logs/ only).
// tests/test_tex_cache.py
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "astc_reuse.h"   // (XXH64 and the chained hasher)

namespace mkwvk::tex_cache {

/// The file format, and the producer stamp's first word: raised when either the header, the payload's layout or what the key
/// folds changes, so that files of the old kind are another stamp's and go at the next start
constexpr uint32_t kFormat = 2;
constexpr uint8_t kMagic[8] = {'L', 'S', 'T', 'X', 'C', 0, 0, 2};
/// The payload's checksum is the chained XXH64 (astc_reuse::Hasher) of its 4 MiB pieces, so that a reader can check it as it
/// reads, a piece at a time
constexpr uint64_t kCheckPiece = 4ull << 20;
/// Storage smaller than this is not cached: a file's open costs more than its decode
constexpr uint64_t kMinStorage = 64ull << 10;

/// What has to match for a file to stand for a decode: the image the decode made, and the storage it was decoded from. More than
/// astc_reuse::Shape: level_geo and upload_astc_gpu read the descriptor's own size and levels (before the top levels left out),
/// its layer stride and its tiles, so those are here too and one blocks hash with one shape never names two decodes
struct Shape {
    // the image: its VkFormat (as a number: BC3, BC7 or R8G8B8A8 UNORM), size, levels and layers after `skip` top levels left out,
    // and its texel blocks (4 x 4 of 8 or 16 bytes for BC, 1 x 1 of 4 for RGBA8)
    uint32_t format = 0, width = 0, height = 0, levels = 0, layers = 0, skip = 0;
    uint32_t block_w = 0, block_h = 0, block_bytes = 0;
    // the storage: the NVN format, its ASTC footprint, the texture key's layout (tileH | tileD << 4), the descriptor's size,
    // levels and flags, the layer stride and the storage's bytes
    uint32_t nvn_format = 0, astc_w = 0, astc_h = 0, layout = 0;
    // the decode mode the decoder was given for this texture (1: the specification's sRGB mode, 0: linear). It follows from
    // nvn_format by a rule of the renderer's; it is its own field so that a file names the mode it was made in, and the rule
    // itself (the table below) is in the stamp
    uint32_t decode_srgb = 0;
    uint32_t d_width = 0, d_height = 0, d_depth = 0, d_levels = 0, d_flags = 0;
    uint64_t layer_size = 0, storage_size = 0;
    bool operator==(const Shape&) const = default;
};
constexpr uint32_t kShapeWords = 24;   // (the 19 words above, one spare, then the two 64-bit fields low word first)
constexpr uint32_t kHeaderBytes = 64 + 4 * kShapeWords;

inline void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
inline void put64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}
inline uint32_t get32(const uint8_t* p) {
    uint32_t v = 0;
    for (int i = 3; i >= 0; i--) v = v << 8 | p[i];
    return v;
}
inline uint64_t get64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

/// The shape as kShapeWords little-endian words, one field after another (the key and the header both use it)
inline void shape_words(const Shape& s, uint8_t out[4 * kShapeWords]) {
    const uint32_t w[kShapeWords] = {s.format, s.width, s.height, s.levels, s.layers, s.skip, s.block_w, s.block_h,
                                     s.block_bytes, s.nvn_format, s.astc_w, s.astc_h, s.layout, s.d_width, s.d_height,
                                     s.d_depth, s.d_levels, s.d_flags, s.decode_srgb, 0, (uint32_t)s.layer_size,
                                     (uint32_t)(s.layer_size >> 32), (uint32_t)s.storage_size, (uint32_t)(s.storage_size >> 32)};
    for (uint32_t i = 0; i < kShapeWords; i++) put32(out + 4 * i, w[i]);
}
inline Shape shape_from_words(const uint8_t in[4 * kShapeWords]) {
    uint32_t w[kShapeWords];
    for (uint32_t i = 0; i < kShapeWords; i++) w[i] = get32(in + 4 * i);
    Shape s;
    s.format = w[0], s.width = w[1], s.height = w[2], s.levels = w[3], s.layers = w[4], s.skip = w[5];
    s.block_w = w[6], s.block_h = w[7], s.block_bytes = w[8], s.nvn_format = w[9], s.astc_w = w[10], s.astc_h = w[11];
    s.layout = w[12], s.d_width = w[13], s.d_height = w[14], s.d_depth = w[15], s.d_levels = w[16], s.d_flags = w[17], s.decode_srgb = w[18];
    s.layer_size = w[20] | (uint64_t)w[21] << 32, s.storage_size = w[22] | (uint64_t)w[23] << 32;
    return s;
}

/// What made the files: the format, then each piece fed, each piece's length folded with it
struct Stamp {
    astc_reuse::Hasher h;
    Stamp() { add32(kFormat); }
    void add(const void* p, uint64_t n) {
        add32((uint32_t)n), add32((uint32_t)(n >> 32));   // (a piece's length goes in with it: two pieces never read as one)
        h.add((const uint8_t*)p, n);
    }
    void add32(uint32_t v) {
        uint8_t b[4];
        put32(b, v);
        h.add(b, 4);
    }
    uint64_t value() const { return h.h | 1; }   // (never 0: 0 is "none")
};

/// Everything that determines a file's bytes besides the texture's own blocks and shape (which the key folds): the cache's
/// format, the shaders that made the texels (the ASTC decoder, then the BC encoder: the generated SPIR-V the renderer embeds, so
/// that any change to a shader, or a shader folder swapped in with RX_VK_SHADER_DIR, is another stamp with nothing to remember
/// to raise), which encoders are on, and the rule that picks a texture's decode mode. The error colour of an illegal block is
/// the decoder's own constant: it is in its SPIR-V. Not the GPU, the driver or the translator's stamp (which does not cover
/// the texture shaders): a file is the shaders' output for its blocks. The CPU decoder is not here because nothing it made is
/// cached (tex_cache::refused: "decoded on the CPU"); a CPU route that fills the cache must add its decoder's version
struct SpvWords {
    const uint32_t* code = nullptr;
    uint64_t bytes = 0;
};
struct StampInputs {
    SpvWords astc_decoder, bc_encoder, bc7_encoder;
    bool bc7_on = false;                // (BC7 for the big textures: the BC7 encoder in use, not the BC3 one)
    uint64_t srgb_formats[4] = {0, 0, 0, 0};   // (bit n of word n / 64: NVN format n is decoded in the sRGB mode)
};
inline uint64_t make_stamp(const StampInputs& in) {
    Stamp st;
    st.add(in.astc_decoder.code, in.astc_decoder.bytes);
    st.add(in.bc_encoder.code, in.bc_encoder.bytes);
    st.add32(in.bc7_on);
    if (in.bc7_on) st.add(in.bc7_encoder.code, in.bc7_encoder.bytes);
    st.add(in.srgb_formats, sizeof in.srgb_formats);
    return st.value();
}

/// The key a file is named by: the blocks' hash (astc_reuse's, of the whole storage), the shape and the stamp
inline uint64_t fold_key(uint64_t blocks_hash, const Shape& s, uint64_t stamp) {
    uint8_t b[8 + 4 * kShapeWords + 8];
    put64(b, blocks_hash);
    shape_words(s, b + 8);
    put64(b + 8 + 4 * kShapeWords, stamp);
    return astc_reuse::xxh64(b, sizeof b, 0) | 1;
}

// ---- the payload: level after level, each level's layers one after another, each layer's blocks in rows, packed ----
inline uint32_t level_dim(uint32_t d, uint32_t level) { return level < 32 ? std::max(1u, d >> level) : 1u; }
/// A shape the payload can be laid out for: sizes from 1 to 16384, 1 to 15 levels (no more than the size halves to), 1 to
/// 2048 layers, BC blocks (4 x 4 of 8 or 16 bytes) or RGBA8 (1 x 1 of 4)
inline bool valid(const Shape& s) {
    if (!s.width || !s.height || s.width > 16384 || s.height > 16384 || !s.levels || s.levels > 15 || !s.layers ||
        s.layers > 2048)
        return false;
    uint32_t most = 1;
    while ((std::max(s.width, s.height) >> most) && most < 15) most++;
    if (s.levels > most) return false;
    const bool bc = s.block_w == 4 && s.block_h == 4 && (s.block_bytes == 8 || s.block_bytes == 16);
    const bool rgba8 = s.block_w == 1 && s.block_h == 1 && s.block_bytes == 4;
    return bc || rgba8;
}
/// One layer of one level: its blocks, packed
inline uint64_t layer_bytes(const Shape& s, uint32_t level) {
    const uint64_t bx = (level_dim(s.width, level) + s.block_w - 1) / s.block_w;
    const uint64_t by = (level_dim(s.height, level) + s.block_h - 1) / s.block_h;
    return bx * by * s.block_bytes;
}
/// Where a level starts in the payload (level == levels: the payload's size)
inline uint64_t level_offset(const Shape& s, uint32_t level) {
    uint64_t at = 0;
    for (uint32_t l = 0; l < level && l < s.levels; l++) at += layer_bytes(s, l) * s.layers;
    return at;
}
/// The payload's bytes; 0 for a shape it cannot be laid out for
inline uint64_t payload_bytes(const Shape& s) { return valid(s) ? level_offset(s, s.levels) : 0; }

/// The payload's checksum (kCheckPiece pieces, chained)
inline uint64_t payload_check(const uint8_t* p, uint64_t n) {
    astc_reuse::Hasher h;
    for (uint64_t at = 0; at < n; at += kCheckPiece) h.add(p + at, std::min(kCheckPiece, n - at));
    return h.h;
}

// ---- the copies between the payload and the image ----
/// One VkBufferImageCopy: a level's layers [layer, layer + layers) at `offset` of the payload, rows of row_texels texels and
/// `rows` rows a layer (whole blocks), the level's extent
struct Region {
    uint32_t level, layer, layers;
    uint64_t offset;
    uint32_t row_texels, rows;
    uint32_t width, height;
};
/// The regions that copy the whole payload, one a level. The buffer's row length and image height are given in whole blocks, as
/// the payload has them (#2015: left at 0, the driver works a layer's pitch out from the extent, and a level that is not a
/// multiple of 4 leaves that to its rounding). layer_each_uneven: a BC level of several layers whose extent is not a multiple of 4
/// is copied a layer a region (AMD's Windows driver copies only the whole blocks of such a level when one region holds several
/// layers, the right column and bottom row of blocks left black: PR 2228's probes); one call takes them all, at no measurable cost
inline std::vector<Region> regions(const Shape& s, bool layer_each_uneven = true) {
    std::vector<Region> out;
    if (!valid(s)) return out;
    for (uint32_t level = 0; level < s.levels; level++) {
        const uint32_t w = level_dim(s.width, level), h = level_dim(s.height, level);
        const uint32_t rt = (w + s.block_w - 1) / s.block_w * s.block_w, rows = (h + s.block_h - 1) / s.block_h * s.block_h;
        const uint64_t at = level_offset(s, level), per = layer_bytes(s, level);
        const bool split = layer_each_uneven && s.block_w == 4 && s.layers > 1 && ((w & 3) || (h & 3));
        if (!split) {
            out.push_back({level, 0, s.layers, at, rt, rows, w, h});
            continue;
        }
        for (uint32_t layer = 0; layer < s.layers; layer++) out.push_back({level, layer, 1, at + layer * per, rt, rows, w, h});
    }
    return out;
}

// ---- the file: a header of kHeaderBytes, then the payload ----
struct Header {
    uint64_t stamp = 0, key = 0, blocks_hash = 0, payload_bytes = 0, payload_check = 0;
    Shape shape;
};
inline void encode(const Header& h, uint8_t out[kHeaderBytes]) {
    std::memset(out, 0, kHeaderBytes);
    std::memcpy(out, kMagic, 8);
    put32(out + 8, kFormat);
    put32(out + 12, kHeaderBytes);
    put64(out + 16, h.stamp);
    put64(out + 24, h.key);
    put64(out + 32, h.blocks_hash);
    put64(out + 40, h.payload_bytes);
    put64(out + 48, h.payload_check);
    put32(out + 56, kShapeWords);
    put32(out + 60, 0);   // (flags: none yet)
    shape_words(h.shape, out + 64);
}
enum class Check { ok, short_file, magic, format, stamp, key, shape, size };
inline const char* check_name(Check c) {
    static const char* const names[] = {"ok", "shorter than its header", "not a texture cache file", "another format",
                                        "another stamp", "another key", "another shape", "the wrong size"};
    return names[(int)c];
}
/// The header at p (file_bytes the file's size) against what the reader wants: the same stamp, key, blocks and shape, a payload
/// of payload_bytes(shape) and nothing after it. got: the header as read (its checksum for the reader)
inline Check decode(const uint8_t* p, uint64_t file_bytes, const Header& want, Header* got = nullptr) {
    if (file_bytes < kHeaderBytes) return Check::short_file;
    if (std::memcmp(p, kMagic, 8)) return Check::magic;
    if (get32(p + 8) != kFormat || get32(p + 12) != kHeaderBytes || get32(p + 56) != kShapeWords) return Check::format;
    Header h;
    h.stamp = get64(p + 16), h.key = get64(p + 24), h.blocks_hash = get64(p + 32);
    h.payload_bytes = get64(p + 40), h.payload_check = get64(p + 48);
    h.shape = shape_from_words(p + 64);
    if (got) *got = h;
    if (h.stamp != want.stamp) return Check::stamp;
    if (h.key != want.key || h.blocks_hash != want.blocks_hash) return Check::key;
    if (!(h.shape == want.shape)) return Check::shape;
    const uint64_t n = payload_bytes(h.shape);
    if (!n || h.payload_bytes != n || file_bytes - kHeaderBytes != n) return Check::size;
    return Check::ok;
}

// ---- names: <folder>/<stamp, 16 hex digits>/<the key's top byte, 2 hex digits>/<key, 16 hex digits>.ltc ----
inline std::string hex16(uint64_t v) {
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", (unsigned long long)v);
    return b;
}
inline std::string sub_dir(uint64_t key) { return hex16(key).substr(0, 2); }
inline std::string file_name(uint64_t key) { return hex16(key) + ".ltc"; }
/// The key of a file name (<16 hex digits>.ltc), false for any other name
inline bool parse_name(const std::string& name, uint64_t* key) {
    if (name.size() != 20 || name.compare(16, 4, ".ltc")) return false;
    uint64_t v = 0;
    for (int i = 0; i < 16; i++) {
        const char c = name[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | (uint64_t)d;
    }
    *key = v;
    return true;
}
/// A stamp folder's name (16 hex digits), false for any other
inline bool parse_stamp_dir(const std::string& name, uint64_t* stamp) {
    if (name.size() != 16) return false;
    return parse_name(name + ".ltc", stamp);
}

// ---- size ----
constexpr uint64_t kMB = 1ull << 20, kGB = 1ull << 30;
constexpr uint64_t kDefaultMB = 4096;
/// The folder's size at most: the setting (RX_VK_TEX_CACHE_MB, 4096 MB), no more than a tenth of the disk's free space counted
/// with what the folder holds already (or it would shrink as it fills), and at least 1 GB of that (never more than the setting)
inline uint64_t cap_bytes(uint64_t setting_mb, uint64_t free_bytes, uint64_t folder_bytes) {
    const uint64_t setting = setting_mb * kMB;
    const uint64_t tenth = (free_bytes + folder_bytes) / 10;
    return std::min(setting, std::max(kGB, tenth));
}
/// Whether a file may be written now: the disk keeps 10 GB and a twentieth of its size free
inline bool may_write(uint64_t free_bytes, uint64_t disk_bytes) {
    return free_bytes >= 10 * kGB && free_bytes >= disk_bytes / 20;
}
/// The files to delete, in order, at the start (never on the upload path): every file of another stamp (it can never be
/// reached: the stamp is in the name and the key; the oldest first), then, when what is left is over cap, this stamp's by when they were
/// last read or written (a read touches its file's time), the least recently used first, down to nine tenths of cap. left: what stays
struct File {
    uint64_t bytes = 0;
    int64_t mtime = 0;
    bool current = false;   // (of this run's stamp)
};
inline std::vector<size_t> evict(const std::vector<File>& files, uint64_t cap, uint64_t* left = nullptr) {
    uint64_t total = 0;
    for (const File& f : files) total += f.bytes;
    std::vector<size_t> order(files.size());
    for (size_t i = 0; i < order.size(); i++) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        if (files[a].current != files[b].current) return !files[a].current;
        return files[a].mtime < files[b].mtime;
    });
    std::vector<size_t> out;
    uint64_t mine = 0;   // (this stamp's bytes: what the cap is about)
    for (const File& f : files) mine += f.current ? f.bytes : 0;
    const uint64_t target = cap / 10 * 9;
    const bool over = mine > cap;   // (within the cap: this stamp's files all stay)
    for (size_t i : order) {
        if (files[i].current) {
            if (!over || mine <= target) break;
            mine -= files[i].bytes;
        }
        out.push_back(i);
        total -= files[i].bytes;
    }
    if (left) *left = total;
    return out;
}
/// The read-backs waiting to be written may hold this much host memory at most: 512 MB beside 16 GB of RAM or more, else 256
inline uint64_t pending_cap(uint64_t ram) { return ram >= 16 * kGB - kGB / 2 ? 512 * kMB : 256 * kMB; }

// ---- the cost model ----
/// What a decode and a read cost, learnt as the run goes (seeded by the GPU's kind). Bytes are the payload's (the image's)
struct Rates {
    double decode_bps[2] = {0, 0};   // the GPU route's decode, and re-encode: [0] into RGBA8, [1] into BC
    double decode_overhead_ns = 0;   // (a decode's fixed cost: its barriers, dispatches and submission)
    double read_bps = 0;             // a read: the file, the checksum, the staging memory
    double open_ns = 0;              // (a read's fixed cost)
};
/// The seeds: an integrated GPU decodes 150 MB a second (a Raphael iGPU: 531 MB of BC3 in 5.4-5.6 s, the re-encode included), a
/// discrete one 3 GB (an RTX 4070 Ti: 429 MB of BC3 in 66 ms is 6.5); a read 500 MB a second and 1 ms to open (a cold disk, a
/// microSD card's 90-160 MB a second excepted; the page cache gives several GB)
inline Rates seed(bool integrated) {
    Rates r;
    r.decode_bps[0] = r.decode_bps[1] = integrated ? 150e6 : 3e9;
    r.decode_overhead_ns = integrated ? 300e3 : 50e3;
    r.read_bps = 500e6;
    r.open_ns = 1e6;
    return r;
}
inline double decode_ns(const Rates& r, uint64_t bytes, bool bc) {
    return r.decode_overhead_ns + (double)bytes / r.decode_bps[bc ? 1 : 0] * 1e9;
}
inline double read_ns(const Rates& r, uint64_t bytes) { return r.open_ns + (double)bytes / r.read_bps * 1e9; }
/// A read is worth it when it takes under half the decode's time (so a cold disk or a misjudged rate still leaves it ahead); a
/// texture is written only when the same rule would read it
inline bool read_pays(const Rates& r, uint64_t bytes, bool bc) { return read_ns(r, bytes) < 0.5 * decode_ns(r, bytes, bc); }
/// A rate learnt from one measured operation: a quarter of the way to bytes/time, the sample held to 1 MB/s .. 1 TB/s
inline void learn(double& rate, uint64_t bytes, double ns) {
    if (!bytes || ns <= 0) return;
    const double sample = std::clamp((double)bytes / ns * 1e9, 1e6, 1e12);
    rate += (sample - rate) / 4;
}

// ---- which textures ----
/// RX_VK_TEX_CACHE unset: off. Measured on a Raphael iGPU (RADV) on top of the fast ASTC decoder (#2194) and the bit-exact one (#2314),
/// a warm cache gains no more than the run-to-run spread (Kokiri Forest's worst frame 1.2 s against 2.0 s, but its slow-upload time
/// 2.8 s against 2.1 s; Hyrule Field's the other way), as a file reads at 380 MB/s and the decode runs at about 500 MB/s. The integrated
/// seed below (150 MB/s) was measured before those two and is stale
inline bool default_on() { return false; }
/// Why a texture's first whole upload is not one the cache takes; nullptr when it is. The GPU route's final images only: 2D,
/// single-sample, not sparse, not a resized BC image (AMD's uneven levels), from kMinStorage of storage, a shape the payload can
/// be laid out for
struct Candidate {
    bool two_d = false, single_sample = false, sparse = false, bc_resized = false, gpu_route = false;
    uint64_t storage = 0;
    Shape shape;
};
inline const char* refused(const Candidate& c) {
    if (!c.gpu_route) return "decoded on the CPU";
    if (!c.two_d || !c.single_sample) return "not a 2D single-sample image";
    if (c.sparse) return "sparse";
    if (c.bc_resized) return "a resized BC image";
    if (c.storage < kMinStorage) return "small";
    if (!payload_bytes(c.shape)) return "a shape the file cannot hold";
    return nullptr;
}

// ---- the store (tex_cache.cpp): the folder, its index and its writer. No Vulkan; the renderer gives it bytes ----
// open() starts two threads at background priority: the index thread lists the folder (deletes another run's stale temporary
// files, and the files over the size, other stamps' first), then the index serves find(); until then every lookup misses and no
// file is opened. The writer thread writes what write() queued (a temporary file, then renamed: a file is whole or not there),
// touches the files read (their time is the eviction's order) and deletes the bad ones. read() is the caller's own, on its thread.
struct Settings {
    std::filesystem::path dir;   // (the cache's folder: <game>/cache/textures, or RX_VK_TEX_CACHE_DIR)
    uint64_t stamp = 0;
    uint64_t cap_mb = kDefaultMB;       // (RX_VK_TEX_CACHE_MB; the size rule applies, cap_bytes)
    uint64_t cap_bytes_exact = 0;       // (tests: this cap, no rule)
    bool verify = true;                 // (RX_VK_TEX_CACHE_VERIFY: each read's checksum checked)
    bool disk_floor = true;             // (tests: no free-space floor)
    void (*log)(const char*) = nullptr; // (the renderer's log)
};
bool open(const Settings& s);
/// Whether the index is listed (lookups can hit)
bool ready();
/// A file of this key is in the index; its file's bytes
bool find(uint64_t key, uint64_t* file_bytes = nullptr);
/// In the index, or queued to be written: not to be captured again
bool known(uint64_t key);
enum class ReadResult { ok, missing, open_failed, header, short_read, checksum };
const char* read_name(ReadResult r);
/// The payload of the file `want` names (its stamp, key, blocks and shape) into dest (payload_bytes(want.shape) bytes), through
/// a buffer of the caller's thread (dest may be memory the CPU should only write: write-combined staging). A bad file is taken
/// out of the index and deleted by the writer; its header's refusal in *why
ReadResult read(const Header& want, uint8_t* dest, Check* why = nullptr);
/// A payload to write: `data` stays valid until written() gives `cookie` back
struct Job {
    Header header;
    const uint8_t* data = nullptr;
    uint64_t cookie = 0;
};
enum class WriteResult { queued, not_ready, known, full, disk, closed };
const char* write_name(WriteResult r);
WriteResult write(const Job& job);
/// The cookies of the jobs the writer is done with, written or not (their memory may go)
std::vector<uint64_t> written();
/// A file read: its time made now, for the eviction's order
void touch(uint64_t key);
struct Counters {
    uint64_t indexed_files = 0, indexed_bytes = 0, other_bytes = 0, evicted_files = 0, evicted_bytes = 0, cap = 0;
    uint64_t reads = 0, read_bytes = 0, read_failed = 0, deleted_bad = 0;
    uint64_t writes = 0, write_bytes = 0, write_failed = 0, write_ns = 0, refused_full = 0, refused_disk = 0;
    uint64_t files = 0, bytes = 0;   // (in the index now)
};
Counters counters();
/// Stops the threads: the writer finishes the file it is writing, the jobs still queued are dropped; waits wait_ms at most
void close(int wait_ms);

}  // namespace mkwvk::tex_cache
