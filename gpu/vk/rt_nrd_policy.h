// The path-traced mode's denoiser plug-in (N1): the rules without Vulkan, tested by tests/test_rt_nrd.cpp. Ours, not #727's. docs/ray-tracing.md, Path-traced mode, the plug-in.
//
// The plug-in is a DLL built outside this tree (its C interface is rt_nrd_shim.h: ours; the denoiser library it links is under a licence this tree cannot take in, so nothing of it is here). The renderer
// reads what the plug-in describes (its compute shaders as SPIR-V, the images it keeps, the samplers, the constant block) and each frame the dispatches to record; this file holds the checks of that
// description, the arithmetic of the two passes of ours that put the mode's signals in its inputs and its outputs in the picture (rt_nrd_front.comp, rt_nrd_back.comp: the shaders have the same arithmetic
// written the same way), the camera's matrices as it takes them, and the switches.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "rt_nrd_shim.h"

namespace mkwvk::rt_nrd {

// ---- what the plug-in says it is -----------------------------------------------------------------------------------------------------------------------------------------------------------------
constexpr uint32_t kNormalEncoding = 2;      // (the normal's packing the front pass writes: 10, 10, 10 and 2 bits, rt_nrd_front.comp)
constexpr uint32_t kRoughnessEncoding = 1;   // (the linear roughness as it is)
constexpr uint32_t kMaxDescriptors = 40;     // (the most images a dispatch may bind: the push of the host's writer has room for this many)
constexpr uint32_t kMaxDispatchesCap = 96;   // (the most dispatches a frame may have)
constexpr uint32_t kMaxConstants = 4096;     // (the largest constant block the host's ring holds a slot for)

/// The bytes of a texel of an image the plug-in's pools hold (LSNRD_FMT_), 0 for a format the renderer does not make
inline uint32_t texel_bytes(uint32_t f) {
    switch (f) {
        case LSNRD_FMT_R8_UNORM: case LSNRD_FMT_R8_SNORM: case LSNRD_FMT_R8_UINT: case LSNRD_FMT_R8_SINT: return 1;
        case LSNRD_FMT_RG8_UNORM: case LSNRD_FMT_RG8_SNORM: case LSNRD_FMT_RG8_UINT: case LSNRD_FMT_RG8_SINT: case LSNRD_FMT_R16_UNORM: case LSNRD_FMT_R16_SNORM: case LSNRD_FMT_R16_UINT: case LSNRD_FMT_R16_SINT:
        case LSNRD_FMT_R16_SFLOAT: return 2;
        case LSNRD_FMT_RGBA8_UNORM: case LSNRD_FMT_RGBA8_SNORM: case LSNRD_FMT_RGBA8_UINT: case LSNRD_FMT_RGBA8_SINT: case LSNRD_FMT_RG16_UNORM: case LSNRD_FMT_RG16_SNORM: case LSNRD_FMT_RG16_UINT:
        case LSNRD_FMT_RG16_SINT: case LSNRD_FMT_RG16_SFLOAT: case LSNRD_FMT_R32_UINT: case LSNRD_FMT_R32_SINT: case LSNRD_FMT_R32_SFLOAT: case LSNRD_FMT_A2B10G10R10_UNORM: case LSNRD_FMT_A2B10G10R10_UINT:
        case LSNRD_FMT_B10G11R11_UFLOAT: return 4;
        case LSNRD_FMT_RGBA16_UNORM: case LSNRD_FMT_RGBA16_SNORM: case LSNRD_FMT_RGBA16_UINT: case LSNRD_FMT_RGBA16_SINT: case LSNRD_FMT_RGBA16_SFLOAT: case LSNRD_FMT_RG32_UINT: case LSNRD_FMT_RG32_SINT:
        case LSNRD_FMT_RG32_SFLOAT: return 8;
        case LSNRD_FMT_RGBA32_UINT: case LSNRD_FMT_RGBA32_SINT: case LSNRD_FMT_RGBA32_SFLOAT: return 16;
        default: return 0;
    }
}
/// The size of one of the plug-in's images for a picture of w x h: the picture's divided by `downsample` (rounded up)
inline uint32_t pool_extent(uint32_t full, uint32_t downsample) { return (full + std::max(downsample, 1u) - 1) / std::max(downsample, 1u); }
/// The bytes of a pool at a picture's size
inline uint64_t pool_bytes(const lsnrd_texture* t, uint32_t n, uint32_t w, uint32_t h) {
    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; i++) sum += static_cast<uint64_t>(pool_extent(w, t[i].downsample)) * pool_extent(h, t[i].downsample) * texel_bytes(t[i].format);
    return sum;
}

/// What a compute shader declares: its descriptors, and the capabilities it asks the device for
enum class Decl : uint8_t { kSampler = 1, kSampledImage, kStorageImage, kBlock, kCombined, kOther };
struct Binding {
    uint32_t set, binding;
    Decl kind;
};
/// The descriptors and the capabilities a SPIR-V module declares (the words of the module): false for text that is not a module. A resource that is an array counts as its element
inline bool scan_spirv(const uint32_t* w, size_t n, std::vector<Binding>& out, std::vector<uint32_t>& caps) {
    out.clear(), caps.clear();
    if (n < 5 || w[0] != 0x07230203u) return false;
    struct Ty {
        uint32_t op = 0, a = 0, b = 0;   // (op; the element or pointee; the image's `sampled`)
    };
    std::vector<Ty> ty;   // by id
    std::vector<uint32_t> set, bind;
    const auto grow = [&](uint32_t id) {
        const size_t need = static_cast<size_t>(id) + 1;
        if (need > (1u << 22)) return false;
        if (ty.size() < need) ty.resize(need), set.resize(need, 0xffffffffu), bind.resize(need, 0xffffffffu);
        return true;
    };
    struct Var {
        uint32_t id, type, storage;
    };
    std::vector<Var> vars;
    for (size_t i = 5; i < n;) {
        const uint32_t op = w[i] & 0xffffu, len = w[i] >> 16;
        if (!len || i + len > n) return false;
        switch (op) {
            case 17: if (len >= 2) caps.push_back(w[i + 1]); break;                                                  // OpCapability
            case 71: if (len >= 4 && grow(w[i + 1])) { if (w[i + 2] == 34) set[w[i + 1]] = w[i + 3]; else if (w[i + 2] == 33) bind[w[i + 1]] = w[i + 3]; } break;   // OpDecorate DescriptorSet, Binding
            case 26: if (len >= 2 && grow(w[i + 1])) ty[w[i + 1]] = {op, 0, 0}; break;                              // OpTypeSampler
            case 25: if (len >= 9 && grow(w[i + 1])) ty[w[i + 1]] = {op, 0, w[i + 7]}; break;                        // OpTypeImage
            case 27: if (len >= 3 && grow(w[i + 1])) ty[w[i + 1]] = {op, w[i + 2], 0}; break;                        // OpTypeSampledImage
            case 28: case 29: if (len >= 3 && grow(w[i + 1])) ty[w[i + 1]] = {op, w[i + 2], 0}; break;               // OpTypeArray, OpTypeRuntimeArray
            case 30: if (len >= 2 && grow(w[i + 1])) ty[w[i + 1]] = {op, 0, 0}; break;                              // OpTypeStruct
            case 32: if (len >= 4 && grow(w[i + 1])) ty[w[i + 1]] = {op, w[i + 3], w[i + 2]}; break;                 // OpTypePointer (a: the pointee, b: the storage class)
            case 59: if (len >= 4) vars.push_back({w[i + 2], w[i + 1], w[i + 3]}); break;                            // OpVariable
            default: break;
        }
        i += len;
    }
    for (const Var& v : vars) {
        if (v.id >= set.size() || set[v.id] == 0xffffffffu || bind[v.id] == 0xffffffffu) continue;   // (not a descriptor)
        if (v.type >= ty.size() || ty[v.type].op != 32) return false;
        uint32_t t = ty[v.type].a;
        for (int depth = 0; t < ty.size() && (ty[t].op == 28 || ty[t].op == 29) && depth < 4; depth++) t = ty[t].a;
        if (t >= ty.size()) return false;
        Decl kind = Decl::kOther;
        if (ty[t].op == 26) kind = Decl::kSampler;
        else if (ty[t].op == 25) kind = ty[t].b == 2 ? Decl::kStorageImage : Decl::kSampledImage;
        else if (ty[t].op == 27) kind = Decl::kCombined;
        else if (ty[t].op == 30 && v.storage == 2) kind = Decl::kBlock;   // (Uniform)
        out.push_back({set[v.id], bind[v.id], kind});
    }
    return true;
}

/// What a capability of a module needs of the device: 0 nothing more than a compute shader has, the bits of kNeed*, or kUnknown (a capability this build has never run)
enum : uint32_t { kNeedExtendedFormats = 1, kNeedReadNoFormat = 2, kNeedWriteNoFormat = 4, kUnknown = 0x80000000u };
inline uint32_t capability_need(uint32_t cap) {
    switch (cap) {
        case 1: return 0;                       // Shader
        case 49: return kNeedExtendedFormats;   // StorageImageExtendedFormats
        case 55: return kNeedReadNoFormat;      // StorageImageReadWithoutFormat
        case 56: return kNeedWriteNoFormat;     // StorageImageWriteWithoutFormat
        default: return kUnknown;
    }
}

/// Why the plug-in's description is refused ("" when it is taken): the layout's numbers the host's arrays and rings are made for
inline std::string layout_refusal(const lsnrd_library_info& li, const lsnrd_layout& l) {
    char text[200];
    if (li.abi != LSNRD_ABI) return std::snprintf(text, sizeof text, "its interface is version %u, this build's is %u", li.abi, LSNRD_ABI), text;
    if (li.normal_encoding != kNormalEncoding || li.roughness_encoding != kRoughnessEncoding)
        return std::snprintf(text, sizeof text, "it takes the normal packed as %u and the roughness as %u, the renderer writes %u and %u (build the shim with the library's default encodings)", li.normal_encoding, li.roughness_encoding, kNormalEncoding, kRoughnessEncoding), text;
    if (!l.pipelines_n || !l.pipelines || l.pipelines_n > 64) return "no pipelines, or more than 64";
    if (l.constants_bytes > kMaxConstants) return std::snprintf(text, sizeof text, "a constant block of %u bytes (the ring has %u)", l.constants_bytes, kMaxConstants), text;
    if (l.samplers_n != 2) return "it wants other than two samplers (nearest, linear)";
    if (l.constants_set == l.resources_set) return "the constants and the images in one set";
    if (l.max_descriptors > kMaxDescriptors) return std::snprintf(text, sizeof text, "a dispatch of %u images (the writer has room for %u)", l.max_descriptors, kMaxDescriptors), text;
    if (l.max_dispatches > kMaxDispatchesCap) return std::snprintf(text, sizeof text, "%u dispatches a frame (at most %u)", l.max_dispatches, kMaxDispatchesCap), text;
    for (uint32_t i = 0; i < l.permanent_n; i++)
        if (!texel_bytes(l.permanent[i].format)) return "a permanent image of a format the renderer does not make";
    for (uint32_t i = 0; i < l.transient_n; i++)
        if (!texel_bytes(l.transient[i].format)) return "a transient image of a format the renderer does not make";
    return "";
}

/// Whether a dispatch is one the host can record: its pipeline and pool indexes in range, a resource kind it has an image for, as many images as the pipeline reads and writes (reads first), room in the writer
inline std::string dispatch_refusal(const lsnrd_layout& l, const lsnrd_dispatch& d, bool with_validation) {
    if (d.pipeline >= l.pipelines_n) return "a pipeline that is not there";
    const lsnrd_pipeline& p = l.pipelines[d.pipeline];
    if (d.resources_n != p.textures + p.storages || d.resources_n > kMaxDescriptors || !d.resources) return "images other than its pipeline reads and writes";
    if (d.constants_bytes > l.constants_bytes || (d.constants_bytes && !d.constants)) return "a constant block larger than the layout's";
    if (!d.grid_w || !d.grid_h || d.grid_w > 65535 || d.grid_h > 65535) return "a grid that is empty or too large";
    for (uint32_t i = 0; i < d.resources_n; i++) {
        const lsnrd_resource& r = d.resources[i];
        const bool written = i >= p.textures;
        if ((r.storage != 0) != written) return "a written image among the read ones";
        switch (r.kind) {
            case LSNRD_RES_MOTION: break;   // (read, and written by the stabilization and the clear: the front pass makes it again each frame)
            case LSNRD_RES_NORMAL_ROUGHNESS: case LSNRD_RES_VIEW_Z: case LSNRD_RES_DIFFUSE_IN: case LSNRD_RES_SPECULAR_IN:
                if (written) return "an input written";
                break;
            case LSNRD_RES_DIFFUSE_OUT: case LSNRD_RES_SPECULAR_OUT: break;
            case LSNRD_RES_VALIDATION_OUT:
                if (!with_validation) return "the debug layer without it asked for";
                break;
            case LSNRD_RES_TRANSIENT: if (r.index >= l.transient_n) return "a transient image that is not there"; break;
            case LSNRD_RES_PERMANENT: if (r.index >= l.permanent_n) return "a permanent image that is not there"; break;
            default: return "a resource of a kind the renderer has no image for";
        }
    }
    return "";
}

/// The pipeline's declared descriptors against what the layout says it has: the images in the resources' set at the bindings the layout starts at (the n-th read one at texture_binding + n, the n-th written one at
/// storage_binding + n), the samplers and the block in the constants' set where the layout puts them. Empty: they agree
inline std::string declaration_refusal(const lsnrd_layout& l, const lsnrd_pipeline& p, const std::vector<Binding>& decl) {
    char text[160];
    for (const Binding& b : decl) {
        if (b.set == l.resources_set) {
            if (b.kind == Decl::kSampledImage && b.binding >= l.texture_binding && b.binding < l.texture_binding + p.textures) continue;
            if (b.kind == Decl::kStorageImage && b.binding >= l.storage_binding && b.binding < l.storage_binding + p.storages) continue;
        } else if (b.set == l.constants_set) {
            if (b.kind == Decl::kSampler && b.binding >= l.sampler_binding && b.binding < l.sampler_binding + l.samplers_n) continue;
            if (b.kind == Decl::kBlock && b.binding == l.constants_binding) continue;
        }
        return std::snprintf(text, sizeof text, "a descriptor (set %u, binding %u, kind %d) the layout does not account for", b.set, b.binding, static_cast<int>(b.kind)), text;
    }
    return "";
}

// ---- the camera as the plug-in takes it ------------------------------------------------------------------------------------------------------------------------------------------------------------
/// The camera's projection as the game has it (row major, OpenGL's depth, the upscaler's jitter in the third column: rt_views, vk_rt_mask.cpp) as the plug-in asks: without the jitter, the depth from 0 to 1, column major
inline void projection_for_plugin(const float gl_row_major[16], float out_col_major[16]) {
    float m[16];
    std::memcpy(m, gl_row_major, sizeof m);
    m[2] = 0.0f, m[6] = 0.0f;                                                   // (the jitter's place: the picture's centre moved)
    for (int c = 0; c < 4; c++) m[8 + c] = 0.5f * (m[8 + c] + m[12 + c]);       // (depth z' = (z + w) / 2)
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) out_col_major[c * 4 + r] = m[r * 4 + c];
}
/// A row major matrix as the plug-in asks, column major (the world to the view)
inline void transpose_for_plugin(const float row_major[16], float out_col_major[16]) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) out_col_major[c * 4 + r] = row_major[r * 4 + c];
}
/// The camera's jitter in pixels as the plug-in has it: the sample's place against the pixel's centre, which is the picture's shift taken back (the shift is in the clip space: x to the right, y up; the pixels' y goes down)
inline void jitter_pixels(const float clip[2], uint32_t w, uint32_t h, float out[2]) {
    out[0] = -clip[0] * 0.5f * static_cast<float>(w);
    out[1] = clip[1] * 0.5f * static_cast<float>(h);
}
/// a * b, row major
inline void mul(const float a[16], const float b[16], float out[16]) {
    float r[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
    std::memcpy(out, r, sizeof r);
}
/// The projection without its jitter times the view: world to clip, as the front pass projects a surface point for its motion
inline void world_to_clip_unjittered(const float view_row_major[16], const float gl_proj_row_major[16], float out[16]) {
    float p[16];
    std::memcpy(p, gl_proj_row_major, sizeof p);
    p[2] = 0.0f, p[6] = 0.0f;
    mul(p, view_row_major, out);
}

// ---- the inputs' encodings (rt_nrd_front.comp has them written the same way) -----------------------------------------------------------------------------------------------------------------------
inline float saturate(float x) { return std::min(std::max(x, 0.0f), 1.0f); }
/// The roughness's curve in the hit distance's normalization: 0 for a mirror, 1 for the roughest
inline float spec_curve(float roughness) { return (1.0f - std::exp2(-200.0f * roughness * roughness)) * std::sqrt(saturate(roughness)); }
/// The hit distance a signal's pixel is divided by: (a + |view z| * b) * lerp(c, 1, curve). A diffuse signal takes roughness 1
inline float hit_scale(float a, float b, float c, float view_z, float roughness) {
    const float t = spec_curve(roughness);
    return (a + std::fabs(view_z) * b) * (c + (1.0f - c) * t);
}
inline float normalized_hit(float hit, float a, float b, float c, float view_z, float roughness) { return saturate(hit / std::max(hit_scale(a, b, c, view_z, roughness), 1e-6f)); }
/// A radiance's luma and chroma as the plug-in's signal has them (Y, Co, Cg), and back
inline void to_ycocg(const float rgb[3], float out[3]) {
    out[0] = 0.25f * rgb[0] + 0.5f * rgb[1] + 0.25f * rgb[2];
    out[1] = 0.5f * rgb[0] - 0.5f * rgb[2];
    out[2] = -0.25f * rgb[0] + 0.5f * rgb[1] - 0.25f * rgb[2];
}
inline void from_ycocg(const float ycc[3], float out[3]) {
    const float t = ycc[0] - ycc[2];
    out[0] = std::max(t + ycc[1], 0.0f), out[1] = std::max(ycc[0] + ycc[2], 0.0f), out[2] = std::max(t - ycc[1], 0.0f);
}
/// The normal and the roughness in 10, 10, 10 and 2 bits as the plug-in reads them (encoding 2): the normal divided by the sum of its components' magnitudes, two of its coordinates turned a quarter of the way round
/// (x + y, y - x, halved, moved to 0..1), the roughness (kept above 3/1024 so that its sign shows) with the sign of the normal's z in the third channel; the last two bits are the material, 0
inline uint32_t pack_normal(const float n[3], float roughness) {
    const float s = std::fabs(n[0]) + std::fabs(n[1]) + std::fabs(n[2]);
    const float x = n[0] / std::max(s, 1e-9f), y = n[1] / std::max(s, 1e-9f), z = n[2];
    const float c0 = (x + y) * 0.5f + 0.5f, c1 = (y - x) * 0.5f + 0.5f;
    const float r = std::max(saturate(roughness), 1.5f / 512.0f);
    const float c2 = (z < 0.0f ? -r : r) * 0.5f + 0.5f;
    const auto q = [](float v) { return static_cast<uint32_t>(std::lround(saturate(v) * 1023.0f)); };
    return q(c0) | (q(c1) << 10) | (q(c2) << 20);
}
inline void unpack_normal(uint32_t p, float n[3], float* roughness) {
    const float c0 = static_cast<float>(p & 1023u) / 1023.0f, c1 = static_cast<float>((p >> 10) & 1023u) / 1023.0f, c2 = static_cast<float>((p >> 20) & 1023u) / 1023.0f;
    const float t = c2 * 2.0f - 1.0f;
    const float x = c0 - c1, y = c0 + c1 - 1.0f;
    float z = 1.0f - std::fabs(x) - std::fabs(y);
    if (t < 0.0f) z = -z;
    const float l = std::sqrt(x * x + y * y + z * z);
    n[0] = x / l, n[1] = y / l, n[2] = z / l, *roughness = std::fabs(t);
}

// ---- the switches ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
/// The words of RX_VK_RT_PT_CTL (and RX_VK_RT_PT_NRD_<NAME> at the start) that the plug-in's settings have: -1 is "the plug-in's own default"
struct Params {
    int accum = -1, fast = -1, stab = -1, fix = -1, firefly = -1, reconstruct = -1;
    float prepass_d = -1.0f, prepass_s = -1.0f, blur_min = -1.0f, blur_max = -1.0f, hit_a = -1.0f, hit_b = -1.0f, hit_c = -1.0f, responsive = -1.0f, lobe = -1.0f, rough = -1.0f, plane = -1.0f;
    bool validate = false;   // (the plug-in's debug layer over the picture)
    bool retry = false;      // (nrdretry=1, once: forget a refusal and try again)
};
inline bool word(Params& p, const char* w) {
    const auto value = [&](const char* name) -> const char* {
        const size_t n = std::strlen(name);
        return !std::strncmp(w, name, n) && w[n] == '=' ? w + n + 1 : nullptr;
    };
    const auto whole = [](const char* v, int lo, int hi, int otherwise) {
        const long d = std::strtol(v, nullptr, 10);
        return d >= lo && d <= hi ? static_cast<int>(d) : otherwise;
    };
    const auto real = [](const char* v, float lo, float hi, float otherwise) {
        const double d = std::atof(v);
        return d >= lo && d <= hi ? static_cast<float>(d) : otherwise;
    };
    const char* v;
    if ((v = value("nrdaccum"))) p.accum = whole(v, 0, 63, p.accum);
    else if ((v = value("nrdfast"))) p.fast = whole(v, 0, 63, p.fast);
    else if ((v = value("nrdstab"))) p.stab = whole(v, 0, 63, p.stab);
    else if ((v = value("nrdfix"))) p.fix = whole(v, 0, 5, p.fix);
    else if ((v = value("nrdfirefly"))) p.firefly = whole(v, 0, 1, p.firefly);
    else if ((v = value("nrdreconstruct"))) p.reconstruct = whole(v, 0, 2, p.reconstruct);
    else if ((v = value("nrdprepassd"))) p.prepass_d = real(v, 0.0f, 200.0f, p.prepass_d);
    else if ((v = value("nrdprepasss"))) p.prepass_s = real(v, 0.0f, 200.0f, p.prepass_s);
    else if ((v = value("nrdblurmin"))) p.blur_min = real(v, 0.0f, 100.0f, p.blur_min);
    else if ((v = value("nrdblurmax"))) p.blur_max = real(v, 0.0f, 200.0f, p.blur_max);
    else if ((v = value("nrdhita"))) p.hit_a = real(v, 0.001f, 1000.0f, p.hit_a);
    else if ((v = value("nrdhitb"))) p.hit_b = real(v, 0.0001f, 100.0f, p.hit_b);
    else if ((v = value("nrdhitc"))) p.hit_c = real(v, 1.0f, 1000.0f, p.hit_c);
    else if ((v = value("nrdresponsive"))) p.responsive = real(v, 0.0f, 1.0f, p.responsive);
    else if ((v = value("nrdlobe"))) p.lobe = real(v, 0.0f, 1.0f, p.lobe);
    else if ((v = value("nrdrough"))) p.rough = real(v, 0.0f, 1.0f, p.rough);
    else if ((v = value("nrdplane"))) p.plane = real(v, 0.0f, 1.0f, p.plane);
    else if ((v = value("nrdvalidate"))) p.validate = std::atoi(v) != 0;
    else if ((v = value("nrdretry"))) p.retry = std::atoi(v) != 0;
    else return false;
    return true;
}
inline Params from_env() {
    Params p;
    static const struct { const char* env; const char* word; } map[] = {
        {"RX_VK_RT_PT_NRD_ACCUM", "nrdaccum"}, {"RX_VK_RT_PT_NRD_FAST", "nrdfast"}, {"RX_VK_RT_PT_NRD_STAB", "nrdstab"}, {"RX_VK_RT_PT_NRD_FIX", "nrdfix"}, {"RX_VK_RT_PT_NRD_FIREFLY", "nrdfirefly"},
        {"RX_VK_RT_PT_NRD_RECONSTRUCT", "nrdreconstruct"}, {"RX_VK_RT_PT_NRD_PREPASSD", "nrdprepassd"}, {"RX_VK_RT_PT_NRD_PREPASSS", "nrdprepasss"}, {"RX_VK_RT_PT_NRD_BLURMIN", "nrdblurmin"},
        {"RX_VK_RT_PT_NRD_BLURMAX", "nrdblurmax"}, {"RX_VK_RT_PT_NRD_HITA", "nrdhita"}, {"RX_VK_RT_PT_NRD_HITB", "nrdhitb"}, {"RX_VK_RT_PT_NRD_HITC", "nrdhitc"}, {"RX_VK_RT_PT_NRD_RESPONSIVE", "nrdresponsive"},
        {"RX_VK_RT_PT_NRD_LOBE", "nrdlobe"}, {"RX_VK_RT_PT_NRD_ROUGH", "nrdrough"}, {"RX_VK_RT_PT_NRD_PLANE", "nrdplane"}, {"RX_VK_RT_PT_NRD_VALIDATE", "nrdvalidate"}};
    for (const auto& m : map) {
        const char* e = std::getenv(m.env);
        if (!e || !*e) continue;
        char text[96];
        std::snprintf(text, sizeof text, "%s=%s", m.word, e);
        word(p, text);
    }
    return p;
}
/// The plug-in's settings: its defaults with these words over them
inline void apply(const Params& p, lsnrd_settings& s) {
    if (p.accum >= 0) s.max_accumulated = static_cast<uint32_t>(p.accum);
    if (p.fast >= 0) s.max_fast_accumulated = static_cast<uint32_t>(p.fast);
    if (p.stab >= 0) s.max_stabilized = static_cast<uint32_t>(p.stab);
    if (p.fix >= 0) s.history_fix_frames = static_cast<uint32_t>(p.fix);
    if (p.firefly >= 0) s.anti_firefly = static_cast<uint32_t>(p.firefly);
    if (p.reconstruct >= 0) s.hit_reconstruction = static_cast<uint32_t>(p.reconstruct);
    if (p.prepass_d >= 0.0f) s.prepass_diffuse = p.prepass_d;
    if (p.prepass_s >= 0.0f) s.prepass_specular = p.prepass_s;
    if (p.blur_min >= 0.0f) s.min_blur = p.blur_min;
    if (p.blur_max >= 0.0f) s.max_blur = p.blur_max;
    if (p.hit_a >= 0.0f) s.hit_a = p.hit_a;
    if (p.hit_b >= 0.0f) s.hit_b = p.hit_b;
    if (p.hit_c >= 0.0f) s.hit_c = p.hit_c;
    if (p.responsive >= 0.0f) s.responsive_roughness = p.responsive;
    if (p.lobe >= 0.0f) s.lobe_angle = p.lobe;
    if (p.rough >= 0.0f) s.roughness_fraction = p.rough;
    if (p.plane >= 0.0f) s.plane_distance = p.plane;
    // (the accumulation's own length can not pass the longest memory: the fast one and the stabilized one are kept within it)
    s.max_fast_accumulated = std::min(s.max_fast_accumulated, std::max(s.max_accumulated, 1u));
    s.max_stabilized = std::min(s.max_stabilized, s.max_accumulated);
}

/// Objects let go (images, pipelines, rings) are freed once the game's frame number has advanced 8 frames since (command buffers of the frames before may use them), or at once when `all`
inline bool dead_due(uint64_t now, uint64_t since, bool all) { return all || now - since >= 8; }
/// Whether a frame counts as the plug-in's use for the idle count: wanted, and not failed (a failed plug-in's images are let go after 300 frames)
inline bool counts_in_use(bool wanted, bool failed) { return wanted && !failed; }

/// What a frame's restart is: the mode's own reasons (a jump of the lights, the first frame, a camera that cut) or the frame before's matrices not being the previous frame's
inline bool frame_gap_restart(uint64_t last_frame, uint64_t now, bool have_last) { return !have_last || now < last_frame || now - last_frame > 2; }

}  // namespace mkwvk::rt_nrd
