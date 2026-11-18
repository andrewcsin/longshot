// (longshot) RX_VK_LOG_VIEW_FORMATS: what colour images are given as views, counted over a run (#1512).
//
// Every uncompressed colour image is made MUTABLE_FORMAT with no list of the formats its views will use
// (vk_texture.cpp create), and in AMD's Mesa driver below RDNA 3 (RADV, GFX10 and GFX10.3: the RX 5000 and 6000 series, the Steam
// Deck) such an image gets no delta colour compression unless a format list proves its views compatible:
//   - every format in the list, and the image's own, is of the image format's DCC family (radv_dcc_formats_compatible: the same
//     channel count and order, a first channel of 8, 10, 16 or 32 bits, float against not float equal, the same size); and
//   - for an image with STORAGE usage, none of them supports image atomics (radv_formats_is_atomic_allowed: R32_UINT, R32_SINT,
//     R32_SFLOAT, R64_UINT, R64_SINT), because atomics always decompress.
// Below 512 x 512 texels (single sample) and for mipmapped arrays RADV gives no DCC whatever the list (radv_use_dcc_for_image_early).
// Whether a list could cover our images was never counted. The census counts it on any GPU: for each colour image made, the set of
// formats its views were made in over the run (and for what: sampled, rendered into, storage), and which of the images the rule
// above would let carry a list of exactly those formats. It changes nothing in how an image or a view is made, and what it counts
// is what this run did, not a closed set: a list a later view would break must name every format the class can ask for.
// Rules and report only, no Vulkan calls (the headers for the enums only): vk_texture.cpp keeps the census
// (view_census_*, texture_view_noted, view_format_census_close). tests/test_view_format_census.py runs it on made-up images.
//
// RX_VK_LOG_VIEW_FORMATS is a diagnostic with a removal date (gpu/vk/switches.def): it goes once the answer for RDNA 2 is in.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <map>
#include <utility>
#include <string>
#include <unordered_map>
#include <vector>

#include <vulkan/vulkan_core.h>

namespace mkwvk::view_census {

/// What a view is for (a mask: the same format can be a sampled view and a render target's)
enum Use : uint8_t { kSampled = 1, kRendered = 2, kStorage = 4, kOther = 8 };

inline std::string uses_text(unsigned uses) {
    std::string s;
    const struct { unsigned bit; const char* word; } words[] = {{kSampled, "sampled"}, {kRendered, "rendered"}, {kStorage, "storage"}, {kOther, "other"}};
    for (const auto& w : words)
        if (uses & w.bit) s += (s.empty() ? "" : "+") + std::string(w.word);
    return s.empty() ? "none" : s;
}

// ---- the formats: what RADV's DCC rule reads of each ----
struct FormatDesc {
    VkFormat format;
    const char* name;
    uint8_t channels;
    bool reversed;        // (blue before red: Mesa's swizzle Z, Y, X, W)
    uint8_t bits;         // (the first channel's size)
    char kind;            // ('f' float, 'u' unsigned: UNORM, UINT, SRGB, 's' signed: SNORM, SINT)
    bool colour_buffer;   // (a colour buffer on AMD: E5B9G9R9 and the 3-channel formats are not)
};
#define VF(name, channels, reversed, bits, kind, colour_buffer) {VK_FORMAT_##name, #name, channels, reversed, bits, kind, colour_buffer},
inline constexpr FormatDesc kFormats[] = {
    VF(R8_UNORM, 1, false, 8, 'u', true) VF(R8_SNORM, 1, false, 8, 's', true) VF(R8_UINT, 1, false, 8, 'u', true)
    VF(R8_SINT, 1, false, 8, 's', true) VF(R8_SRGB, 1, false, 8, 'u', true)
    VF(R8G8_UNORM, 2, false, 8, 'u', true) VF(R8G8_SNORM, 2, false, 8, 's', true) VF(R8G8_UINT, 2, false, 8, 'u', true)
    VF(R8G8_SINT, 2, false, 8, 's', true) VF(R8G8_SRGB, 2, false, 8, 'u', true)
    VF(R8G8B8_UNORM, 3, false, 8, 'u', false) VF(R8G8B8_SNORM, 3, false, 8, 's', false) VF(R8G8B8_UINT, 3, false, 8, 'u', false)
    VF(R8G8B8_SINT, 3, false, 8, 's', false)
    VF(R16G16B16_UNORM, 3, false, 16, 'u', false) VF(R16G16B16_SNORM, 3, false, 16, 's', false) VF(R16G16B16_UINT, 3, false, 16, 'u', false)
    VF(R16G16B16_SINT, 3, false, 16, 's', false) VF(R16G16B16_SFLOAT, 3, false, 16, 'f', false)
    VF(R8G8B8A8_UNORM, 4, false, 8, 'u', true) VF(R8G8B8A8_SNORM, 4, false, 8, 's', true) VF(R8G8B8A8_UINT, 4, false, 8, 'u', true)
    VF(R8G8B8A8_SINT, 4, false, 8, 's', true) VF(R8G8B8A8_SRGB, 4, false, 8, 'u', true)
    VF(B8G8R8A8_UNORM, 4, true, 8, 'u', true) VF(B8G8R8A8_SNORM, 4, true, 8, 's', true) VF(B8G8R8A8_UINT, 4, true, 8, 'u', true)
    VF(B8G8R8A8_SINT, 4, true, 8, 's', true) VF(B8G8R8A8_SRGB, 4, true, 8, 'u', true)
    VF(A2B10G10R10_UNORM_PACK32, 4, false, 10, 'u', true) VF(A2B10G10R10_SNORM_PACK32, 4, false, 10, 's', true)
    VF(A2B10G10R10_UINT_PACK32, 4, false, 10, 'u', true) VF(A2B10G10R10_SINT_PACK32, 4, false, 10, 's', true)
    VF(B10G11R11_UFLOAT_PACK32, 3, false, 11, 'f', true) VF(E5B9G9R9_UFLOAT_PACK32, 3, false, 9, 'f', false)
    VF(R5G6B5_UNORM_PACK16, 3, false, 5, 'u', true) VF(B5G6R5_UNORM_PACK16, 3, true, 5, 'u', true)
    VF(A1R5G5B5_UNORM_PACK16, 4, true, 5, 'u', true) VF(R5G5B5A1_UNORM_PACK16, 4, false, 5, 'u', true)
    VF(A4B4G4R4_UNORM_PACK16, 4, false, 4, 'u', true)
    VF(R16_UNORM, 1, false, 16, 'u', true) VF(R16_SNORM, 1, false, 16, 's', true) VF(R16_UINT, 1, false, 16, 'u', true)
    VF(R16_SINT, 1, false, 16, 's', true) VF(R16_SFLOAT, 1, false, 16, 'f', true)
    VF(R16G16_UNORM, 2, false, 16, 'u', true) VF(R16G16_SNORM, 2, false, 16, 's', true) VF(R16G16_UINT, 2, false, 16, 'u', true)
    VF(R16G16_SINT, 2, false, 16, 's', true) VF(R16G16_SFLOAT, 2, false, 16, 'f', true)
    VF(R16G16B16A16_UNORM, 4, false, 16, 'u', true) VF(R16G16B16A16_SNORM, 4, false, 16, 's', true)
    VF(R16G16B16A16_UINT, 4, false, 16, 'u', true) VF(R16G16B16A16_SINT, 4, false, 16, 's', true)
    VF(R16G16B16A16_SFLOAT, 4, false, 16, 'f', true)
    VF(R32_UINT, 1, false, 32, 'u', true) VF(R32_SINT, 1, false, 32, 's', true) VF(R32_SFLOAT, 1, false, 32, 'f', true)
    VF(R32G32_UINT, 2, false, 32, 'u', true) VF(R32G32_SINT, 2, false, 32, 's', true) VF(R32G32_SFLOAT, 2, false, 32, 'f', true)
    VF(R32G32B32_UINT, 3, false, 32, 'u', false) VF(R32G32B32_SINT, 3, false, 32, 's', false)
    VF(R32G32B32_SFLOAT, 3, false, 32, 'f', false)
    VF(R32G32B32A32_UINT, 4, false, 32, 'u', true) VF(R32G32B32A32_SINT, 4, false, 32, 's', true)
    VF(R32G32B32A32_SFLOAT, 4, false, 32, 'f', true)
};
#undef VF

/// The row of a format; nullptr for one the table has none of (a format no view here is made in)
inline const FormatDesc* format_desc(uint32_t format) {
    for (const FormatDesc& d : kFormats)
        if ((uint32_t)d.format == format) return &d;
    return nullptr;
}
/// The block-compressed formats, named for the census's line of BC images (the census asks nothing else of them)
struct BlockName {
    VkFormat format;
    const char* name;
};
#define VB(name) {VK_FORMAT_##name, #name},
inline constexpr BlockName kBlockNames[] = {
    VB(BC1_RGB_UNORM_BLOCK) VB(BC1_RGB_SRGB_BLOCK) VB(BC1_RGBA_UNORM_BLOCK) VB(BC1_RGBA_SRGB_BLOCK) VB(BC2_UNORM_BLOCK)
    VB(BC2_SRGB_BLOCK) VB(BC3_UNORM_BLOCK) VB(BC3_SRGB_BLOCK) VB(BC4_UNORM_BLOCK) VB(BC4_SNORM_BLOCK) VB(BC5_UNORM_BLOCK)
    VB(BC5_SNORM_BLOCK) VB(BC6H_UFLOAT_BLOCK) VB(BC6H_SFLOAT_BLOCK) VB(BC7_UNORM_BLOCK) VB(BC7_SRGB_BLOCK)
};
#undef VB
inline std::string format_name(uint32_t format) {
    if (const FormatDesc* d = format_desc(format)) return d->name;
    for (const BlockName& n : kBlockNames)
        if ((uint32_t)n.format == format) return n.name;
    char b[24];
    std::snprintf(b, sizeof b, "vk %u", (unsigned)format);
    return b;
}
/// "1 image", "12 images"
inline std::string images_text(uint64_t n) { return std::to_string((unsigned long long)n) + (n == 1 ? " image" : " images"); }

/// Whether RADV (GFX10 and GFX10.3) can keep DCC on an image of format `image` that is viewed as `view`: radv_dcc_formats_compatible
inline bool dcc_compatible(uint32_t image, uint32_t view) {
    if (image == view) return true;
    const FormatDesc *a = format_desc(image), *b = format_desc(view);
    if (!a || !b || a->channels != b->channels || a->reversed != b->reversed) return false;
    auto sized = [](const FormatDesc& d) { return d.bits == 8 || d.bits == 10 || d.bits == 16 || d.bits == 32; };
    return sized(*a) && sized(*b) && (a->kind == 'f') == (b->kind == 'f') && a->bits == b->bits;
}
/// Whether RADV counts the format as supporting image atomics (radv_is_atomic_format_supported): a storage image that has it, or lists
/// it, gets no DCC
inline bool atomic_capable(uint32_t format) {
    return format == VK_FORMAT_R32_UINT || format == VK_FORMAT_R32_SINT || format == VK_FORMAT_R32_SFLOAT ||
           format == VK_FORMAT_R64_UINT || format == VK_FORMAT_R64_SINT;
}
/// Whether the image's size and layout leave RADV room for DCC at all (radv_use_dcc_for_image_early): not a single-sample image of
/// 512 x 512 texels or less, not a mipmapped array
inline bool dcc_size_ok(uint32_t width, uint32_t height, uint32_t layers, uint32_t levels, uint32_t samples) {
    return (samples > 1 || (uint64_t)width * height > 512ull * 512ull) && !(layers > 1 && levels > 1);
}

// ---- the classes vk_texture.cpp format_class makes (the high half says which kind) ----
inline std::string class_name(uint32_t cls) {
    char b[48];
    switch (cls >> 16) {
    case 4:
        std::snprintf(b, sizeof b, "%u B%s%s", (unsigned)(cls & 0xFF), (cls & 0x100) ? " widened" : "", (cls & 0x200) ? " RGB10A2" : "");
        return b;
    case 3: std::snprintf(b, sizeof b, "decoded ASTC #%u", (unsigned)(cls & 0xFFFF)); return b;
    case 2: return "BC/ASTC";
    case 1: return "depth";
    default: std::snprintf(b, sizeof b, "class %#x", (unsigned)cls); return b;
    }
}

/// "812 KB", "64.0 MB", "1.25 GB"
inline std::string size_text(uint64_t bytes) {
    char b[32];
    if (bytes < (1ull << 20)) std::snprintf(b, sizeof b, "%llu KB", (unsigned long long)(bytes >> 10));
    else if (bytes < (1ull << 30)) std::snprintf(b, sizeof b, "%.1f MB", bytes / 1048576.0);
    else std::snprintf(b, sizeof b, "%.2f GB", bytes / 1073741824.0);
    return b;
}
inline std::string percent_text(uint64_t part, uint64_t whole) {
    char b[16];
    std::snprintf(b, sizeof b, "%.1f%%", whole ? 100.0 * (double)part / (double)whole : 0.0);
    return b;
}

// ---- an image's shape: what the census tells images apart by ----
inline constexpr int kMaxViews = 8;   // (view formats kept for an image: sampled, rendered and storage views make a few; more are counted, not named)
struct Shape {
    uint32_t cls = 0, format = 0;                 // (the image's class and format)
    bool compressed = false;                      // (BC or ASTC: block-texel views, not what the issue asks of)
    bool storage = false;                         // (STORAGE usage: the atomics rule applies)
    bool big = false;                             // (dcc_size_ok)
    uint8_t n = 0;                                // (view formats named)
    bool more = false;                            // (it had more than kMaxViews view formats)
    std::array<uint32_t, kMaxViews> views{};      // (format | uses << 16, by format)
    bool operator<(const Shape& o) const {
        const uint32_t a[] = {cls, format, compressed, storage, big, n, more};
        const uint32_t b[] = {o.cls, o.format, o.compressed, o.storage, o.big, o.n, o.more};
        for (size_t i = 0; i < 7; i++)
            if (a[i] != b[i]) return a[i] < b[i];
        return views < o.views;
    }
};
/// A view of `format` for `use` added to the shape: whether the shape changed
inline bool shape_add(Shape& s, uint32_t format, unsigned use) {
    const uint32_t f = format > 0xFFFF ? 0xFFFF : format, bit = (use & 0xF) << 16;
    for (int i = 0; i < s.n; i++) {
        if ((s.views[i] & 0xFFFF) != f) continue;
        if ((s.views[i] & bit) == bit) return false;
        s.views[i] |= bit;
        return true;
    }
    if (s.n == kMaxViews) {
        if (s.more) return false;
        s.more = true;
        return true;
    }
    int at = s.n;
    while (at > 0 && (s.views[at - 1] & 0xFFFF) > f) s.views[at] = s.views[at - 1], at--;
    s.views[at] = f | bit;
    s.n++;
    return true;
}

/// Why a list of exactly the formats an image was viewed as (and its own) could not go on it
enum Verdict { kListable = 0, kAtomic = 1, kFamily = 2, kBoth = 3 };   // (a mask: atomics 1, another family 2)
/// A shape's verdict. An image with more view formats than the census kept (`more`) is not judged: counted as another family's
inline Verdict verdict(const Shape& s) {
    bool atomic = s.storage && atomic_capable(s.format), family = s.more;
    const FormatDesc* own = format_desc(s.format);
    if (!own || !own->colour_buffer) family = true;
    for (int i = 0; i < s.n; i++) {
        const uint32_t f = s.views[i] & 0xFFFF;
        if (s.storage && atomic_capable(f)) atomic = true;
        if (!dcc_compatible(s.format, f)) family = true;
    }
    return (Verdict)((atomic ? kAtomic : 0) | (family ? kFamily : 0));
}

// ---- the census ----
struct Cell {
    uint64_t images = 0, bytes = 0;
};
struct Total {
    uint64_t images = 0, bytes = 0;
    void add(const Cell& c) { images += c.images, bytes += c.bytes; }
};

class Census {
public:
    /// A new image (not one taken from the pool: that one is counted already). A handle that was an earlier image's, destroyed since,
    /// is this one's now: what that one counted stays
    void image_made(uint64_t image, Shape shape, uint64_t bytes) {
        shape.n = 0, shape.more = false, shape.views.fill(0);
        images_[image] = {shape, bytes};
        cells_[shape].images++, cells_[shape].bytes += bytes;
        changes_++;
    }
    /// A view made on it (its format and what for)
    void view_made(uint64_t image, uint32_t format, unsigned use) {
        auto it = images_.find(image);
        if (it == images_.end()) {
            strays_++;   // (a view on an image the census never saw made)
            return;
        }
        Shape next = it->second.shape;
        if (!shape_add(next, format, use)) return;
        move(it->second, next);
    }
    /// Compaction made the texture's image again as another one: the same image, views to be made again
    void image_moved(uint64_t from, uint64_t to) {
        auto it = images_.find(from);
        if (it == images_.end() || from == to) return;
        const Rec rec = it->second;
        images_.erase(it);
        images_[to] = rec;
    }

    bool changed() const { return changes_ != reported_; }
    uint64_t images_made() const { return made_count(); }

    /// The census as log lines (when: "play" or "close"): a total line, one line for each class and image format, the compressed
    /// images, what blocks a list and how much of the bytes it could cover. The first report also says how the rule reads
    std::vector<std::string> report(const char* when, uint64_t presents) {
        reported_ = changes_;
        std::vector<std::string> out;
        struct Row {
            uint32_t cls = 0, format = 0;
            Total all, never, listable, atomic, family, both;
            Total big_listable;
            bool storage = false;
            std::map<uint32_t, std::pair<uint64_t, unsigned>> views;   // (format -> images, the uses any of them had)
        };
        std::map<std::pair<uint32_t, uint32_t>, Row> rows;
        Total plain, block, listable, listable_big, by_atomic, by_family, by_both, unjudged, rendered, rendered_listable, rendered_big;
        std::map<uint32_t, Total> atomic_by, family_by, compressed_views;
        std::map<uint32_t, unsigned> compressed_uses;
        for (const auto& [shape, cell] : cells_) {
            if (shape.compressed) {
                block.add(cell);
                for (int i = 0; i < shape.n; i++) {
                    compressed_views[shape.views[i] & 0xFFFF].add(cell);
                    compressed_uses[shape.views[i] & 0xFFFF] |= shape.views[i] >> 16;
                }
                continue;
            }
            plain.add(cell);
            Row& r = rows[{shape.cls, shape.format}];
            r.cls = shape.cls, r.format = shape.format;
            r.all.add(cell);
            r.storage = r.storage || shape.storage;
            if (!shape.n) r.never.add(cell);
            for (int i = 0; i < shape.n; i++) {
                auto& v = r.views[shape.views[i] & 0xFFFF];
                v.first += cell.images, v.second |= shape.views[i] >> 16;
            }
            const Verdict v = verdict(shape);
            // (an image some view of which rendered into it is a render target: the images DCC is for. The rest are textures the GPU only reads)
            bool rendered_into = false;
            for (int i = 0; i < shape.n; i++) rendered_into = rendered_into || (shape.views[i] >> 16 & kRendered);
            if (rendered_into) {
                rendered.add(cell);
                if (v == kListable) rendered_listable.add(cell);
                if (v == kListable && shape.big) rendered_big.add(cell);
            }
            if (shape.more) unjudged.add(cell);
            (v == kListable ? r.listable : v == kAtomic ? r.atomic : v == kFamily ? r.family : r.both).add(cell);
            if (v == kListable) {
                listable.add(cell);
                if (shape.big) listable_big.add(cell), r.big_listable.add(cell);
            } else {
                (v == kAtomic ? by_atomic : v == kFamily ? by_family : by_both).add(cell);
                // (an image counts under each format that blocks it: its own and the formats it was viewed as, once each)
                std::vector<uint32_t> formats{shape.format};
                for (int i = 0; i < shape.n; i++)
                    if ((shape.views[i] & 0xFFFF) != shape.format) formats.push_back(shape.views[i] & 0xFFFF);
                for (uint32_t f : formats) {
                    if (shape.storage && atomic_capable(f)) atomic_by[f].add(cell);
                    if (f != shape.format && !dcc_compatible(shape.format, f)) family_by[f].add(cell);
                }
            }
        }
        char b[1024];
        const std::string strays = strays_ ? " (" + std::to_string(strays_) + (strays_ == 1 ? " view" : " views") + " on images it never saw made)" : "";
        std::snprintf(b, sizeof b, "vk: view-format census (%s, %llu presents): colour images made mutable: %llu (%s), %llu uncompressed (%s), "
                      "%llu BC/ASTC (%s)%s", when, (unsigned long long)presents, (unsigned long long)(plain.images + block.images),
                      size_text(plain.bytes + block.bytes).c_str(), (unsigned long long)plain.images, size_text(plain.bytes).c_str(),
                      (unsigned long long)block.images, size_text(block.bytes).c_str(), strays.c_str());
        out.push_back(b);
        if (!told_rules_) {
            told_rules_ = true;
            out.push_back("vk: view-format census: how to read it: a format list could go on an image when every format it was viewed as and "
                          "its own are of one DCC family (RADV below GFX11: the same channel count and order, a first channel of 8, 10, "
                          "16 or 32 bits, float against not float equal; an image format that is no colour buffer counts as another "
                          "family) and, for an image with storage usage, none supports image atomics (R32_UINT, R32_SINT, R32_SFLOAT, "
                          "R64_UINT, R64_SINT). It counts this run's views, not the formats a class could ask for; DCC also needs more "
                          "than 512 x 512 texels (single sample) and no mipmapped array");
        }
        std::vector<const Row*> order;
        for (const auto& kv : rows) order.push_back(&kv.second);
        std::sort(order.begin(), order.end(), [](const Row* x, const Row* y) {
            return x->all.bytes != y->all.bytes ? x->all.bytes > y->all.bytes : std::make_pair(x->cls, x->format) < std::make_pair(y->cls, y->format);
        });
        constexpr size_t kNamed = 12;   // (rows named one by one; the rest are counted)
        Total rest;
        for (size_t k = 0; k < order.size(); k++) {
            const Row& r = *order[k];
            if (k >= kNamed) {
                rest.images += r.all.images, rest.bytes += r.all.bytes;
                continue;
            }
            std::string views;
            size_t shown = 0;
            for (const auto& [f, v] : r.views) {
                if (++shown > 6) {
                    views += ", +" + std::to_string(r.views.size() - 6) + " more";
                    break;
                }
                views += (views.empty() ? "" : ", ") + format_name(f) + " (" + uses_text(v.second) + " " + std::to_string((unsigned long long)v.first) + ")";
            }
            std::snprintf(b, sizeof b, "vk: view formats: class %s, image %s: %s, %s%s; viewed as %s; never viewed %llu; a list could "
                          "cover %llu (%s), blocked by atomics %llu, by another family %llu, by both %llu", class_name(r.cls).c_str(),
                          format_name(r.format).c_str(), images_text(r.all.images).c_str(), size_text(r.all.bytes).c_str(),
                          r.storage ? ", some with storage usage" : "", views.empty() ? "nothing" : views.c_str(),
                          (unsigned long long)r.never.images, (unsigned long long)r.listable.images, size_text(r.listable.bytes).c_str(),
                          (unsigned long long)r.atomic.images, (unsigned long long)r.family.images, (unsigned long long)r.both.images);
            out.push_back(b);
        }
        if (rest.images) {
            std::snprintf(b, sizeof b, "vk: view formats: and %zu more class and image format rows, %s, %s", order.size() - kNamed,
                          images_text(rest.images).c_str(), size_text(rest.bytes).c_str());
            out.push_back(b);
        }
        if (block.images) {
            std::string views;
            for (const auto& [f, t] : compressed_views)
                views += (views.empty() ? "" : ", ") + format_name(f) + " (" + uses_text(compressed_uses[f]) + " " + std::to_string((unsigned long long)t.images) + ")";
            std::snprintf(b, sizeof b, "vk: view formats: BC/ASTC images (block-texel views, outside the question): %s, %s; viewed as %s",
                          images_text(block.images).c_str(), size_text(block.bytes).c_str(), views.empty() ? "nothing" : views.c_str());
            out.push_back(b);
        }
        std::snprintf(b, sizeof b, "vk: view-format census: a format list could cover %llu of %llu uncompressed colour images, %s of %s (%s of the "
                      "bytes); blocked by an atomic-capable format %llu (%s), by another DCC family %llu (%s), by both %llu (%s)%s; %s of the "
                      "coverable bytes are images big enough for DCC (%s of all uncompressed bytes)", (unsigned long long)listable.images,
                      (unsigned long long)plain.images, size_text(listable.bytes).c_str(), size_text(plain.bytes).c_str(),
                      percent_text(listable.bytes, plain.bytes).c_str(), (unsigned long long)by_atomic.images, size_text(by_atomic.bytes).c_str(),
                      (unsigned long long)by_family.images, size_text(by_family.bytes).c_str(), (unsigned long long)by_both.images,
                      size_text(by_both.bytes).c_str(),
                      unjudged.images ? (", " + std::to_string((unsigned long long)unjudged.images) + " with more than " + std::to_string(kMaxViews) +
                                         " view formats counted as another family").c_str() : "",
                      size_text(listable_big.bytes).c_str(), percent_text(listable_big.bytes, plain.bytes).c_str());
        out.push_back(b);
        std::snprintf(b, sizeof b, "vk: view-format census: images rendered into (the render targets): %s, %s; a list could cover %llu (%s, %s of their "
                      "bytes), %llu of them big enough for DCC (%s, %s of their bytes)", images_text(rendered.images).c_str(),
                      size_text(rendered.bytes).c_str(), (unsigned long long)rendered_listable.images, size_text(rendered_listable.bytes).c_str(),
                      percent_text(rendered_listable.bytes, rendered.bytes).c_str(), (unsigned long long)rendered_big.images,
                      size_text(rendered_big.bytes).c_str(), percent_text(rendered_big.bytes, rendered.bytes).c_str());
        out.push_back(b);
        auto blockers = [&](const char* what, const std::map<uint32_t, Total>& by) {
            if (by.empty()) return;
            std::vector<std::pair<uint32_t, Total>> v(by.begin(), by.end());
            std::sort(v.begin(), v.end(), [](const auto& x, const auto& y) { return x.second.bytes > y.second.bytes; });
            std::string s;
            for (size_t i = 0; i < v.size() && i < 6; i++)
                s += (s.empty() ? "" : ", ") + format_name(v[i].first) + " " + images_text(v[i].second.images) + ", " + size_text(v[i].second.bytes);
            if (v.size() > 6) s += ", +" + std::to_string(v.size() - 6) + " more";
            std::snprintf(b, sizeof b, "vk: view-format census: %s: %s (an image counts under each format that blocks it)", what, s.c_str());
            out.push_back(b);
        };
        blockers("atomic-capable formats that block a list", atomic_by);
        blockers("formats of another family than their image's that block a list", family_by);
        return out;
    }

private:
    struct Rec {
        Shape shape;
        uint64_t bytes = 0;
    };
    void move(Rec& rec, const Shape& next) {
        Cell& was = cells_[rec.shape];
        was.images--, was.bytes -= rec.bytes;
        if (!was.images) cells_.erase(rec.shape);
        rec.shape = next;
        cells_[next].images++, cells_[next].bytes += rec.bytes;
        changes_++;
    }
    uint64_t made_count() const {
        uint64_t n = 0;
        for (const auto& kv : cells_) n += kv.second.images;
        return n;
    }

    std::unordered_map<uint64_t, Rec> images_;   // (by VkImage: kept until a new image takes the handle)
    std::map<Shape, Cell> cells_;                // (every image made, by its shape now: an image destroyed keeps its last)
    uint64_t strays_ = 0, changes_ = 0, reported_ = 0;
    bool told_rules_ = false;
};

} // namespace mkwvk::view_census

namespace mkwvk {
struct Texture;   // (vk_texture.h)
/// A view of f made on tex's image outside vk_texture.cpp (vk_draw.cpp, vk_reactive.cpp), for `usage` (an image usage bit): the census counts it
void texture_view_noted(const Texture* tex, VkFormat f, VkImageUsageFlags usage);
/// The census in log lines at close (vk_texture.cpp), changed or not; nothing with the switch off. While the game plays the report is made
/// where the census changes: at most one in 900 presents, and only if something changed
void view_format_census_close();
} // namespace mkwvk
