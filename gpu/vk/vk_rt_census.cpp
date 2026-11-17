// The census of the draws the ray tracing scene takes (vk_rt_census.h, docs/ray-tracing.md Census). For each distinct program of a geometry
// class (and mask, and lit or pre-pass), once, a line with the vertex attributes (location, format, offset, stream, stride, whether the vertex
// stage reads it), the texture coordinate under each rule (rt_census_policy.h), the fragment stage's textures (descriptor, type, texture,
// formats, size, whether the view is sRGB, whether a 2D_ARRAY view of it is served) and which of them the scene's own rules pick: the colour
// (the scene's pick for the geometry, as vk_rt_scene.cpp's material_note stored it) and the alpha (cut_note's rule, read here: that function
// returns at once on a device without opacity micromaps). Totals by class follow, every 240 frames and at the line limit.
#include "vk_rt_census.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "vk_texture.h"

namespace mkwvk {
uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset);   // (vk_shader.cpp)
}

namespace mkwvk::rt::census {
namespace {

// (the policy's numbers are the game's and Vulkan's: kept honest here, where both headers are)
static_assert(rt_census::fmt::RG16F == NVN_FORMAT_RG16F && rt_census::fmt::RG16 == NVN_FORMAT_RG16 && rt_census::fmt::RG16SN == NVN_FORMAT_RG16SN &&
                  rt_census::fmt::RG32F == NVN_FORMAT_RG32F && rt_census::fmt::RG8 == NVN_FORMAT_RG8,
              "the cut family's coordinate formats");
static_assert(VK_FORMAT_R8G8B8A8_SRGB == 43 && VK_FORMAT_B8G8R8A8_SRGB == 50 && VK_FORMAT_A8B8G8R8_SRGB_PACK32 == 57 && VK_FORMAT_BC1_RGB_SRGB_BLOCK == 132 &&
                  VK_FORMAT_BC1_RGBA_SRGB_BLOCK == 134 && VK_FORMAT_BC2_SRGB_BLOCK == 136 && VK_FORMAT_BC3_SRGB_BLOCK == 138 && VK_FORMAT_BC7_SRGB_BLOCK == 146 &&
                  VK_FORMAT_ASTC_4x4_SRGB_BLOCK == 158 && VK_FORMAT_ASTC_12x12_SRGB_BLOCK == 184,
              "the sRGB formats");

constexpr uint32_t kSummaryEvery = 240;   // (frames between two summaries)
constexpr size_t kMaxDescriptors = 16;

struct State {
    std::mutex mu;
    rt_census::Census census;
    bool told_limits = false, told_cap = false;
    uint64_t next_summary = 0;
    std::unordered_map<uint64_t, uint64_t> page_pool;   // (a 64 KB page of a vertex stream: the pool it lies in, 0: none)
};
State& st() {
    static State s;
    return s;
}

nvn_va_st attr_of(const NvnState& s, int i) { return *reinterpret_cast<const nvn_va_st*>(&s.vattr[i]); }

const Stage* stage_of(const Program& p, int nvn_stage) {
    for (const Stage& st : p.stages)
        if (st.nvn_stage == nvn_stage) return &st;
    return nullptr;
}

const char* type_name(Shader::TextureType t) {
    static const char* const names[] = {"1D", "1DArray", "2D", "2DArray", "3D", "Cube", "CubeArray", "Buffer", "2DRect"};
    const auto i = static_cast<size_t>(t);
    return i < sizeof names / sizeof *names ? names[i] : "?";
}

void log_limits() {
    VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &p12;
    vkGetPhysicalDeviceProperties2(dev.physical, &p2);
    const VkPhysicalDeviceLimits& l = p2.properties.limits;
    const VkPhysicalDeviceVulkan12Features& f = dev.vk12;
    logf("vk: rt census: limits: sampled images per stage %u (update after bind %u), per set %u (update after bind %u), per stage update-after-bind resources %u, "
         "samplers per stage %u, bound sets %u, update-after-bind descriptors in all pools %u, storage buffer range %u",
         l.maxPerStageDescriptorSampledImages, p12.maxPerStageDescriptorUpdateAfterBindSampledImages, l.maxDescriptorSetSampledImages,
         p12.maxDescriptorSetUpdateAfterBindSampledImages, p12.maxPerStageUpdateAfterBindResources, l.maxPerStageDescriptorSamplers, l.maxBoundDescriptorSets,
         p12.maxUpdateAfterBindDescriptorsInAllPools, l.maxStorageBufferRange);
    logf("vk: rt census: features: runtimeDescriptorArray %d, partiallyBound %d, sampledImageUpdateAfterBind %d, updateUnusedWhilePending %d, "
         "sampledImageArrayNonUniformIndexing %d, bufferDeviceAddress %d; position fetch %d, opacity micromaps %d",
         static_cast<int>(f.runtimeDescriptorArray), static_cast<int>(f.descriptorBindingPartiallyBound),
         static_cast<int>(f.descriptorBindingSampledImageUpdateAfterBind), static_cast<int>(f.descriptorBindingUpdateUnusedWhilePending),
         static_cast<int>(f.shaderSampledImageArrayNonUniformIndexing), static_cast<int>(f.bufferDeviceAddress), static_cast<int>(scene_position_fetch()),
         static_cast<int>(scene_cuts()));
}

void log_summary(State& S, uint64_t frame) {
    if (!S.census.take_summary()) return;
    for (const std::string& line : S.census.summary(frame)) logf("%s", line.c_str());
}

/// The memory pool of each vertex stream the draw reads, counted once; a stream in none counts the draw
void count_pools(State& S, const NvnState& s, int cls) {
    bool outside = false;
    uint32_t streams = 0;
    for (int i = 0; i < s.nvattr && i < 16; i++) streams |= 1u << (attr_of(s, i).stream & 15);
    for (uint32_t k = 0; k < 16; k++) {
        if (!(streams & (1u << k)) || !s.vbuf[k].address) continue;
        const uint64_t page = s.vbuf[k].address >> 16;
        auto it = S.page_pool.find(page);
        if (it == S.page_pool.end()) {
            if (S.page_pool.size() > 65536) S.page_pool.clear();
            it = S.page_pool.emplace(page, gpu_pool_start(s.vbuf[k].address)).first;
        }
        if (it->second) S.census.pool(it->second, gpu_pool_end(s.vbuf[k].address) - it->second);
        else outside = true;
    }
    if (outside) S.census.outside(cls);
}

struct Resolved {
    nvn_tex nt{};
    nvn_view nv{};
    bool has_view = false;
    Texture* t = nullptr;
};
/// A texture the game registered under a handle: its image as it is (made if absent, not uploaded)
Resolved resolve_handle(uint32_t handle) {
    Resolved r;
    if (!(handle & 0xFFFFF) || !texture_of(static_cast<int>(handle & 0xFFFFF), &r.nt, &r.nv, &r.has_view)) return r;
    r.t = texture_get(&r.nt, false);
    return r;
}
VkFormat view_format(const Resolved& r, VkImageViewType type) {
    VkFormat vf = VK_FORMAT_UNDEFINED;
    if (r.t) texture_view(r.t, &r.nt, r.has_view ? &r.nv : nullptr, type, ViewUse::Sample, &vf);
    return vf;
}

/// cut_note's rule for the alpha texture: the fragment stage's 2D colour descriptor with the lowest constant buffer offset
const Shader::TextureDescriptor* alpha_descriptor(const Stage& fs) {
    const Shader::TextureDescriptor* td = nullptr;
    for (const auto& t : fs.info.texture_descriptors)
        if (t.type == Shader::TextureType::Color2D && (!td || t.cbuf_offset < td->cbuf_offset)) td = &t;
    return td;
}

/// A piece of the log, built part by part
struct Line {
    char text[6000];
    int n = 0;
    void add(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
        if (n < 0 || static_cast<size_t>(n) >= sizeof text) return;
        va_list a;
        va_start(a, fmt);
        const int w = vsnprintf(text + n, sizeof text - static_cast<size_t>(n), fmt, a);
        va_end(a);
        if (w > 0) n += w;
    }
};

/// logf keeps 1000 characters of a line: a long one goes in pieces (cut at a space), each under the tag that names its program
std::vector<std::string> pieces_of(const Line& body) {
    constexpr int kPiece = 880;
    std::vector<std::string> out;
    for (int at = 0; at < body.n;) {
        int end = body.n - at <= kPiece ? body.n : at + kPiece;
        while (end < body.n && end > at + 1 && body.text[end] != ' ') end--;
        out.emplace_back(body.text + at, static_cast<size_t>(end - at));
        at = end;
    }
    return out;
}

/// The vertex attributes the game declares (an unused slot, format 0, left out): location, format, offset, a trailing r where the vertex
/// stage reads it; then the streams' strides. The coordinate under each rule goes into the facts
void describe_attrs(Line& line, rt_census::Facts& f, const NvnState& s, const Stage* vs) {
    rt_census::Attr attrs[16];
    uint32_t read_mask = 0, streams = 0;
    f.nattr = s.nvattr < 16 ? s.nvattr : 16;
    for (int i = 0; i < f.nattr; i++) {
        const nvn_va_st a = attr_of(s, i);
        attrs[i] = {a.fmt, a.offset, a.stream};
        if (vs && vs->info.loads.Generic(static_cast<size_t>(i))) read_mask |= 1u << i;
    }
    f.uv = rt_census::classify(attrs, f.nattr, read_mask);
    line.add("attrs(%d):", s.nvattr);
    for (int i = 0; i < f.nattr; i++) {
        if (!attrs[i].fmt) continue;
        streams |= 1u << (attrs[i].stream & 15);
        line.add(" L%d:%s+%u%s", i, rt_census::format_name(attrs[i].fmt).c_str(), attrs[i].offset, (read_mask & (1u << i)) ? "r" : "");
        if (attrs[i].stream) line.add("/s%u", attrs[i].stream);
    }
    for (uint32_t k = 0; k < 16; k++)
        if (streams & (1u << k)) line.add(" s%u:stride %u%s", k, s.vstream[k].stride, s.vstream[k].divisor ? " div" : "");
}

/// The scene's colour pick of the geometry: its texture's id and the format of its view (0 and undefined: none)
uint32_t colour_pick(const Draw& d, VkFormat& view, bool& rendered) {
    view = VK_FORMAT_UNDEFINED, rendered = false;
    if (!d.colour.tex) return 0;
    Resolved r;
    r.nt = *d.colour.tex, r.nv = *d.colour.view, r.has_view = d.colour.has_view;
    r.t = texture_get(&r.nt, false);
    if (!r.t) return 0;
    view = view_format(r, VK_IMAGE_VIEW_TYPE_2D);
    rendered = r.t->gpu_written;
    return r.t->id;
}

/// One 2D texture asked for a 2D_ARRAY view (the design's question: would one array binding serve the plain textures)
void try_array_view(Line& line, rt_census::Facts& f, const Resolved& r) {
    f.views_array_tried++;
    VkFormat af = VK_FORMAT_UNDEFINED;
    const VkImageView v = texture_view(r.t, &r.nt, r.has_view ? &r.nv : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample, &af);
    if (v) f.views_array_ok++;
    line.add(" arr:%s", v ? "ok" : "no");
}

/// The fragment stage's textures, the picks among them marked; the alpha pick's texture id is returned. Each: constant buffer place, type,
/// #texture, n<NVN format> i<image format> v<view format>, S when the view is sRGB, size/levels, rt (rendered by the GPU), COLOUR, ALPHA
uint32_t describe_textures(Line& line, rt_census::Facts& f, const NvnState& s, const Stage* fs, const Draw& d, uint32_t colour_id) {
    const Shader::TextureDescriptor* alpha = fs ? alpha_descriptor(*fs) : nullptr;
    uint32_t alpha_id = 0;
    bool ground_albedo = false;
    size_t shown = 0;
    line.add("tex(%zu):", fs ? fs->info.texture_descriptors.size() : 0u);
    if (!fs) return 0;
    for (const auto& td : fs->info.texture_descriptors) {
        f.textures++;
        if (shown++ >= kMaxDescriptors) continue;
        const Resolved r = resolve_handle(stage_cbuf_word(s, *fs, td.cbuf_index, td.cbuf_offset));
        line.add(" [c%u+%#x %s", td.cbuf_index, td.cbuf_offset, type_name(td.type));
        if (!r.t) {
            line.add(" none");
        } else {
            f.textures_found++;
            const bool array_type = td.type == Shader::TextureType::ColorArray2D;
            const VkFormat vf = view_format(r, array_type ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D);
            const bool srgb = rt_census::srgb_vk_format(static_cast<uint32_t>(vf));
            line.add(" #%u n%d i%d v%d%s %ux%ux%u/%u%s%s%s", r.t->id, r.t->nvn_format, static_cast<int>(r.t->format), static_cast<int>(vf), srgb ? "S" : "",
                     r.t->width, r.t->height, r.t->layers, r.t->levels, r.t->sparse ? " sparse" : "", r.t->cube ? " cube" : "",
                     r.t->gpu_written ? " rt" : (r.t->uploaded ? "" : " unloaded"));
            if (td.type == Shader::TextureType::Color2D && r.t->type == VK_IMAGE_TYPE_2D) {
                try_array_view(line, f, r);
                if (srgb) f.srgb_2d++;
            }
            if (colour_id && r.t->id == colour_id) line.add(" COLOUR");
            if (d.ground && r.t->id == d.ground) line.add(" MAP");
            if (d.cls == kTerrain && array_type && srgb && !ground_albedo) {
                ground_albedo = true;   // (ground_material's rule: the first array texture with an sRGB view is the albedo)
                f.colour = f.colour_srgb = true;
                line.add(" GROUND-ALBEDO");
            }
            if (alpha == &td) alpha_id = r.t->id;
        }
        if (alpha == &td) line.add(" ALPHA");
        line.add("]");
    }
    if (f.textures > static_cast<int>(kMaxDescriptors)) line.add(" +%d more", f.textures - static_cast<int>(kMaxDescriptors));
    return alpha_id;
}

}  // namespace

std::string fragment_textures(const NvnState& s, const Program& p) {
    rt_census::Facts f;
    Line line;
    Draw d;
    describe_textures(line, f, s, stage_of(p, 1), d, 0);
    return std::string(line.text, static_cast<size_t>(std::max(0, std::min(line.n, 1000))));
}

namespace {

/// Reads everything about a program the census tells, into facts and the log: a head line (class, role, mask, the program's ids, the coordinate
/// under each rule, the picks) and the attributes and textures after it, under the program's tag
void analyse(State& S, const NvnState& s, const Program& p, const Draw& d, uint64_t frame) {
    rt_census::Facts f;
    f.cls = d.cls, f.mask = d.mask, f.lit = d.lit, f.cascade = d.cascade, f.key = p.key;
    const Stage* vs = stage_of(p, d.cls == kMesh ? 7 : 0);
    const Stage* fs = stage_of(p, 1);
    Line head, detail;
    f.attrs = d.cls != kMesh;
    if (f.attrs) describe_attrs(detail, f, s, vs);
    f.cards = d.mesh_uv != 0;
    VkFormat colour_view;
    const uint32_t colour_id = colour_pick(d, colour_view, f.colour_rt);
    if (f.attrs) detail.add(" | ");
    uint32_t alpha_id = describe_textures(detail, f, s, fs, d, colour_id);
    if (d.cls == kMesh && d.mesh_tex) {
        const Resolved r = resolve_handle(d.mesh_tex);
        alpha_id = r.t ? r.t->id : 0;
    }
    if (d.cls != kTerrain && colour_id) {
        f.colour = true;
        f.colour_srgb = rt_census::srgb_vk_format(static_cast<uint32_t>(colour_view));
    }
    f.alpha = alpha_id != 0;
    f.alpha_is_colour = f.alpha && alpha_id == colour_id;
    head.add("vk: rt census: %-7s %s%s mask %#x prog %016llx vs %016llx fs %016llx a2c %d discard %d", rt_census::class_name(d.cls),
             d.lit ? "scene" : "depth", d.cascade ? " cascade" : "", d.mask, static_cast<unsigned long long>(p.key), static_cast<unsigned long long>(p.codes[0]),
             static_cast<unsigned long long>(p.codes[1]), static_cast<int>(s.ms.a2c), fs ? static_cast<int>(fs->info.uses_demote_to_helper_invocation) : 0);
    if (f.attrs)
        head.add(" | uv attr8 %d first2 %d read2 %d (%d)", f.uv.attr8, f.uv.first2, f.uv.read2, f.uv.read2_count);
    else
        head.add(" | mesh stage stores %zu words, uv word %u (%s), alpha handle %#x", vs ? vs->info.stores.mask.count() : 0, d.mesh_uv,
                 f.cards ? "cards" : "no coordinate", d.mesh_tex & 0xFFFFF);
    head.add(" | picks: colour %s #%u%s%s, alpha %s #%u%s", f.colour ? "yes" : "none", colour_id, f.colour_srgb ? " sRGB" : "", f.colour_rt ? " rt" : "",
             f.alpha ? "yes" : "none", alpha_id, f.alpha_is_colour ? " (=colour)" : "");
    const std::vector<std::string> parts = pieces_of(detail);
    if (S.census.add(f, 1 + static_cast<uint32_t>(parts.size()))) {
        logf("%s", head.text);
        char tag[48];
        snprintf(tag, sizeof tag, "vk: rt census: %016llx ", static_cast<unsigned long long>(p.key));
        for (const std::string& part : parts) logf("%s%s", tag, part.c_str());
    } else if (!S.told_cap) {
        S.told_cap = true;
        logf("vk: rt census: %u lines told, no more of them (the totals go on)", rt_census::kMaxLines);
        S.next_summary = frame;
    }
}

}  // namespace

void note(const NvnState& s, const Program& p, const Draw& d) {
    const uint64_t frame = texture_frame_no();
    if (frame % every()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.told_limits) S.told_limits = true, log_limits();
    S.census.draw(d.cls);
    if (d.cls != kMesh) count_pools(S, s, d.cls);
    const Stage* fs = stage_of(p, 1);
    const bool ready = d.lit || d.cls == kMesh || d.colour.tex || !fs || fs->info.texture_descriptors.empty();
    // (a program is told by its class, mask, role and the pass it is drawn in too: the same program is another row in a cascade)
    uint64_t key = p.key;
    for (const uint64_t v : {static_cast<uint64_t>(d.cls), static_cast<uint64_t>(d.mask), static_cast<uint64_t>(d.lit), static_cast<uint64_t>(d.cascade)})
        key = (key ^ (v + 0x9e3779b97f4a7c15ull + (key << 6) + (key >> 2))) * 0xff51afd7ed558ccdull;
    if (S.census.observe(key, frame, ready) == rt_census::Seen::Analyse) analyse(S, s, p, d, frame);
    if (frame >= S.next_summary) {
        S.next_summary = frame + kSummaryEvery;
        log_summary(S, frame);
    }
}

}  // namespace mkwvk::rt::census
