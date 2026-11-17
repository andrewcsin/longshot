// The path-traced mode's denoiser plug-in rules (gpu/vk/rt_nrd_policy.h, rt_nrd_shim.h), run on invented values. tests/test_rt_nrd.py builds and runs this. No Vulkan, no game, no plug-in.
#include "../gpu/vk/rt_nrd_policy.h"

#include <cmath>
#include <cstdio>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace nr = mkwvk::rt_nrd;

static bool near(float a, float b, float tol = 1e-4f) { return std::fabs(a - b) <= tol * (1.0f + std::fabs(a) + std::fabs(b)); }

// a SPIR-V module of a few instructions, as a compute shader of the plug-in would declare its descriptors
static void op(std::vector<uint32_t>& m, uint32_t code, std::vector<uint32_t> words) { m.push_back((static_cast<uint32_t>(words.size() + 1) << 16) | code); m.insert(m.end(), words.begin(), words.end()); }

int main() {
    // ---- formats and pools
    CHECK("texels", nr::texel_bytes(LSNRD_FMT_R8_UNORM) == 1 && nr::texel_bytes(LSNRD_FMT_R16_SFLOAT) == 2 && nr::texel_bytes(LSNRD_FMT_RGBA16_SFLOAT) == 8 && nr::texel_bytes(LSNRD_FMT_B10G11R11_UFLOAT) == 4 &&
                   nr::texel_bytes(LSNRD_FMT_RGBA32_SFLOAT) == 16 && nr::texel_bytes(LSNRD_FMT_NONE) == 0 && nr::texel_bytes(LSNRD_FMT_COUNT) == 0);
    {
        bool every = true;
        for (uint32_t f = 1; f < LSNRD_FMT_COUNT; f++) every = every && nr::texel_bytes(f) != 0;
        CHECK("every format the interface names has a size", every);
    }
    CHECK("a downsampled image rounds up", nr::pool_extent(1707, 1) == 1707 && nr::pool_extent(1707, 2) == 854 && nr::pool_extent(960, 4) == 240 && nr::pool_extent(5, 0) == 5);
    {
        const lsnrd_texture pool[3] = {{LSNRD_FMT_RGBA16_SFLOAT, 1}, {LSNRD_FMT_R8_UNORM, 2}, {LSNRD_FMT_R16_SFLOAT, 1}};
        CHECK("a pool's bytes", nr::pool_bytes(pool, 3, 1707, 960) == 1707ull * 960 * 8 + 854ull * 480 * 1 + 1707ull * 960 * 2 && nr::pool_bytes(pool, 0, 1707, 960) == 0);
    }

    // ---- the declarations of a module
    {
        std::vector<uint32_t> m = {0x07230203u, 0x00010600u, 0, 40, 0};
        op(m, 17, {1});                      // Shader
        op(m, 17, {56});                     // StorageImageWriteWithoutFormat
        op(m, 26, {10});                     // a sampler
        op(m, 25, {11, 2, 1, 0, 0, 0, 1, 0});   // an image: read
        op(m, 25, {12, 2, 1, 0, 0, 0, 2, 0});   // an image: written
        op(m, 30, {13});                     // a block
        op(m, 28, {18, 11, 5});              // an array of the read image
        op(m, 32, {14, 0, 10}), op(m, 32, {15, 0, 11}), op(m, 32, {16, 0, 12}), op(m, 32, {17, 2, 13}), op(m, 32, {19, 0, 18});
        op(m, 59, {14, 20, 0}), op(m, 59, {15, 21, 0}), op(m, 59, {16, 22, 0}), op(m, 59, {17, 23, 2}), op(m, 59, {19, 24, 0}), op(m, 59, {15, 25, 6});   // (the last: a variable that is not a descriptor)
        for (uint32_t v = 20; v <= 24; v++) op(m, 71, {v, 34, v == 20 || v == 23 ? 1u : 0u}), op(m, 71, {v, 33, v == 20 ? 0u : v == 23 ? 2u : v == 21 ? 20u : v == 22 ? 3u : 24u});
        std::vector<nr::Binding> out;
        std::vector<uint32_t> caps;
        CHECK("a module is scanned", nr::scan_spirv(m.data(), m.size(), out, caps) && out.size() == 5 && caps.size() == 2 && caps[1] == 56);
        CHECK("its descriptors", out[0].set == 1 && out[0].binding == 0 && out[0].kind == nr::Decl::kSampler && out[1].set == 0 && out[1].binding == 20 && out[1].kind == nr::Decl::kSampledImage &&
                                     out[2].set == 0 && out[2].binding == 3 && out[2].kind == nr::Decl::kStorageImage && out[3].set == 1 && out[3].binding == 2 && out[3].kind == nr::Decl::kBlock &&
                                     out[4].set == 0 && out[4].binding == 24 && out[4].kind == nr::Decl::kSampledImage);
        CHECK("the capabilities' needs", nr::capability_need(1) == 0 && nr::capability_need(56) == nr::kNeedWriteNoFormat && nr::capability_need(55) == nr::kNeedReadNoFormat && nr::capability_need(49) == nr::kNeedExtendedFormats &&
                                            nr::capability_need(9) == nr::kUnknown && nr::capability_need(22) == nr::kUnknown);
        std::vector<uint32_t> bad = m;
        bad[0] = 0;
        CHECK("not a module", !nr::scan_spirv(bad.data(), bad.size(), out, caps) && !nr::scan_spirv(m.data(), 3, out, caps));
        std::vector<uint32_t> cut = m;
        cut.resize(cut.size() - 2);
        CHECK("a module cut in an instruction", !nr::scan_spirv(cut.data(), cut.size(), out, caps));
        std::vector<uint32_t> zero = {0x07230203u, 0x00010600u, 0, 4, 0, 0};
        CHECK("an instruction with no length", !nr::scan_spirv(zero.data(), zero.size(), out, caps));
    }

    // ---- the layout and the dispatches
    lsnrd_library_info li{};
    li.abi = LSNRD_ABI, li.normal_encoding = nr::kNormalEncoding, li.roughness_encoding = nr::kRoughnessEncoding;
    static const uint32_t code[2] = {0x07230203u, 0};
    lsnrd_pipeline pipes[2] = {};
    pipes[0].spirv = code, pipes[0].spirv_bytes = 8, pipes[0].textures = 2, pipes[0].storages = 1, pipes[0].has_constants = 1;
    pipes[1] = pipes[0];
    lsnrd_texture perm[1] = {{LSNRD_FMT_RGBA16_SFLOAT, 1}}, trans[2] = {{LSNRD_FMT_R8_UNORM, 1}, {LSNRD_FMT_R16_SFLOAT, 2}};
    lsnrd_layout l{};
    l.pipelines_n = 2, l.pipelines = pipes, l.permanent_n = 1, l.permanent = perm, l.transient_n = 2, l.transient = trans;
    l.constants_bytes = 912, l.samplers_n = 2, l.sampler_binding = 0, l.constants_binding = 2, l.constants_set = 1, l.resources_set = 0, l.texture_binding = 20, l.storage_binding = 3, l.max_descriptors = 25, l.max_dispatches = 36;
    CHECK("a layout the host takes", nr::layout_refusal(li, l).empty());
    {
        lsnrd_library_info a = li;
        a.abi = LSNRD_ABI + 1;
        CHECK("another interface version", !nr::layout_refusal(a, l).empty());
        a = li, a.normal_encoding = 4;
        CHECK("another normal packing", !nr::layout_refusal(a, l).empty());
        a = li, a.roughness_encoding = 0;
        CHECK("another roughness packing", !nr::layout_refusal(a, l).empty());
        lsnrd_layout b = l;
        b.pipelines_n = 0;
        CHECK("no pipelines", !nr::layout_refusal(li, b).empty());
        b = l, b.constants_bytes = nr::kMaxConstants + 1;
        CHECK("a constant block past the ring's slot", !nr::layout_refusal(li, b).empty());
        b = l, b.samplers_n = 3;
        CHECK("other samplers", !nr::layout_refusal(li, b).empty());
        b = l, b.constants_set = 0;
        CHECK("one set for both", !nr::layout_refusal(li, b).empty());
        b = l, b.max_descriptors = nr::kMaxDescriptors + 1;
        CHECK("more images than the writer holds", !nr::layout_refusal(li, b).empty());
        b = l, b.max_dispatches = nr::kMaxDispatchesCap + 1;
        CHECK("more dispatches than the ring", !nr::layout_refusal(li, b).empty());
        lsnrd_texture odd[1] = {{LSNRD_FMT_NONE, 1}};
        b = l, b.permanent = odd;
        CHECK("an image of no format", !nr::layout_refusal(li, b).empty());
    }
    lsnrd_resource res[3] = {{LSNRD_RES_MOTION, 0, 0}, {LSNRD_RES_TRANSIENT, 1, 0}, {LSNRD_RES_DIFFUSE_OUT, 0, 1}};
    static const uint8_t block[16] = {};
    lsnrd_dispatch d{};
    d.name = "x", d.pipeline = 1, d.grid_w = 107, d.grid_h = 60, d.resources_n = 3, d.resources = res, d.constants = block, d.constants_bytes = 16;
    CHECK("a dispatch the host can record", nr::dispatch_refusal(l, d, false).empty());
    {
        lsnrd_dispatch e = d;
        e.pipeline = 2;
        CHECK("a pipeline that is not there", !nr::dispatch_refusal(l, e, false).empty());
        e = d, e.resources_n = 2;
        CHECK("images other than the pipeline's", !nr::dispatch_refusal(l, e, false).empty());
        e = d, e.constants_bytes = 913;
        CHECK("a constant block past the layout's", !nr::dispatch_refusal(l, e, false).empty());
        e = d, e.grid_w = 0;
        CHECK("an empty grid", !nr::dispatch_refusal(l, e, false).empty());
        lsnrd_resource r2[3] = {res[0], res[1], res[2]};
        r2[1].index = 2;
        e = d, e.resources = r2;
        CHECK("a transient image that is not there", !nr::dispatch_refusal(l, e, false).empty());
        r2[1] = res[1], r2[0].kind = LSNRD_RES_PERMANENT, r2[0].index = 1;
        CHECK("a permanent image that is not there", !nr::dispatch_refusal(l, e, false).empty());
        r2[0] = res[0], r2[0].storage = 1;
        CHECK("a written one among the read", !nr::dispatch_refusal(l, e, false).empty());
        r2[0] = res[0], r2[2].kind = LSNRD_RES_VIEW_Z;
        CHECK("an input written", !nr::dispatch_refusal(l, e, false).empty());
        r2[2].kind = LSNRD_RES_MOTION;
        CHECK("the motion may be written (the library patches it in place)", nr::dispatch_refusal(l, e, false).empty());
        r2[2] = res[2], r2[2].kind = LSNRD_RES_VALIDATION_OUT;
        CHECK("the debug layer only when asked for", !nr::dispatch_refusal(l, e, false).empty() && nr::dispatch_refusal(l, e, true).empty());
        r2[2] = res[2], r2[2].kind = LSNRD_RES_NONE;
        CHECK("a kind it has no image for", !nr::dispatch_refusal(l, e, false).empty());
    }
    {
        std::vector<nr::Binding> decl = {{0, 20, nr::Decl::kSampledImage}, {0, 21, nr::Decl::kSampledImage}, {0, 3, nr::Decl::kStorageImage}, {1, 2, nr::Decl::kBlock}, {1, 1, nr::Decl::kSampler}};
        CHECK("declarations the layout accounts for", nr::declaration_refusal(l, pipes[0], decl).empty());
        decl.push_back({0, 22, nr::Decl::kSampledImage});
        CHECK("a third read image the pipeline does not have", !nr::declaration_refusal(l, pipes[0], decl).empty());
        decl.pop_back(), decl.push_back({0, 4, nr::Decl::kStorageImage});
        CHECK("a second written image the pipeline does not have", !nr::declaration_refusal(l, pipes[0], decl).empty());
        decl.pop_back(), decl.push_back({2, 0, nr::Decl::kSampledImage});
        CHECK("a set the layout has not", !nr::declaration_refusal(l, pipes[0], decl).empty());
        decl.pop_back(), decl.push_back({1, 2, nr::Decl::kSampler});
        CHECK("a sampler where the block is", !nr::declaration_refusal(l, pipes[0], decl).empty());
    }

    // ---- the camera
    {
        // a perspective projection as the game's (row major, OpenGL's depth), with the upscaler's jitter in its third column
        const float n = 0.1f, f = 1000.0f, sx = 0.5625f, sy = 1.0f, jx = 0.002f, jy = -0.003f;
        const float gl[16] = {sx, 0, -jx, 0, 0, sy, -jy, 0, 0, 0, -(f + n) / (f - n), -2 * f * n / (f - n), 0, 0, -1, 0};
        float col[16];
        nr::projection_for_plugin(gl, col);
        const auto clip = [&](const float v[4], float out[4]) {
            for (int r = 0; r < 4; r++) out[r] = col[0 * 4 + r] * v[0] + col[1 * 4 + r] * v[1] + col[2 * 4 + r] * v[2] + col[3 * 4 + r] * v[3];
        };
        float c[4];
        const float near_p[4] = {0, 0, -n, 1}, far_p[4] = {0, 0, -f, 1}, side[4] = {1.0f, 0.5f, -2.0f, 1};
        clip(near_p, c);
        CHECK("the near plane is depth 0", near(c[2] / c[3], 0.0f, 1e-3f));
        clip(far_p, c);
        CHECK("the far plane is depth 1", near(c[2] / c[3], 1.0f, 1e-3f));
        clip(side, c);
        CHECK("no jitter in it: a point to the side is where the plain projection puts it", near(c[0] / c[3], sx * 1.0f / 2.0f, 1e-5f) && near(c[1] / c[3], sy * 0.5f / 2.0f, 1e-5f) && near(c[3], 2.0f, 1e-6f));
        const float view[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 6, 7, 1};
        float t[16];
        nr::transpose_for_plugin(view, t);
        CHECK("a matrix is turned to columns", t[0] == 1 && t[3] == 5 && t[7] == 6 && t[11] == 7 && t[15] == 1 && t[12] == 0);
        float vp[16];
        const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        nr::world_to_clip_unjittered(identity, gl, vp);
        CHECK("the world to the clip without the jitter", vp[2] == 0.0f && vp[6] == 0.0f && vp[0] == sx && vp[5] == sy && vp[14] == gl[14]);
        float a[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}, b[16], r[16];
        nr::transpose_for_plugin(a, b);
        nr::mul(identity, a, r);
        CHECK("a matrix times the identity", std::memcmp(r, a, sizeof r) == 0);
        const float clip_jitter[2] = {0.002f, -0.003f};
        float px[2];
        nr::jitter_pixels(clip_jitter, 1000, 500, px);
        CHECK("the jitter in pixels: the picture's shift taken back, y turned over", near(px[0], -1.0f) && near(px[1], -0.75f));
        CHECK("a frame whose camera of the frame before is not the one before's restarts", nr::frame_gap_restart(0, 5, false) && !nr::frame_gap_restart(4, 5, true) && !nr::frame_gap_restart(3, 5, true) && nr::frame_gap_restart(2, 5, true) &&
                                                                                          nr::frame_gap_restart(9, 5, true));
    }

    // ---- the inputs' encodings
    {
        CHECK("the hit distance's curve: a mirror 0, the roughest 1", near(nr::spec_curve(0.0f), 0.0f) && near(nr::spec_curve(1.0f), 1.0f) && nr::spec_curve(0.3f) > nr::spec_curve(0.1f) && nr::spec_curve(0.1f) > 0.0f);
        CHECK("its scale: the rough surfaces' own, the smooth ones' c times that", near(nr::hit_scale(3.0f, 0.1f, 20.0f, -10.0f, 1.0f), 4.0f) && near(nr::hit_scale(3.0f, 0.1f, 20.0f, -10.0f, 0.0f), 80.0f) &&
                                                                                       near(nr::hit_scale(3.0f, 0.1f, 20.0f, 10.0f, 1.0f), nr::hit_scale(3.0f, 0.1f, 20.0f, -10.0f, 1.0f)));
        CHECK("normalized: saturated, 1 for a ray that left the scene", near(nr::normalized_hit(2.0f, 3.0f, 0.1f, 20.0f, -10.0f, 1.0f), 0.5f) && nr::normalized_hit(1000.0f, 3.0f, 0.1f, 20.0f, -10.0f, 1.0f) == 1.0f && nr::normalized_hit(0.0f, 3.0f, 0.1f, 20.0f, -10.0f, 1.0f) == 0.0f);
        const float rgb[3] = {0.8f, 0.4f, 0.1f};
        float ycc[3], back[3];
        nr::to_ycocg(rgb, ycc);
        nr::from_ycocg(ycc, back);
        CHECK("Y, Co, Cg and back", near(ycc[0], 0.25f * 0.8f + 0.5f * 0.4f + 0.25f * 0.1f) && near(back[0], rgb[0]) && near(back[1], rgb[1]) && near(back[2], rgb[2]));
        const float neg[3] = {-1.0f, 0.0f, 0.0f};
        float negy[3], negb[3];
        nr::to_ycocg(neg, negy), nr::from_ycocg(negy, negb);
        CHECK("a negative light is cut at 0 on the way back", negb[0] >= 0.0f && negb[1] >= 0.0f && negb[2] >= 0.0f);
        const float normals[][3] = {{0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {0, -1, 0}, {0.577350269f, 0.577350269f, 0.577350269f}, {-0.3f, 0.5f, -0.8124038f}, {0.6f, -0.6f, 0.5291503f}, {0.9f, 0.1f, -0.4242641f}};
        bool every = true;
        for (const auto& v : normals) {
            for (float rough : {0.0f, 0.04f, 0.5f, 1.0f}) {
                float o[3], ro;
                nr::unpack_normal(nr::pack_normal(v, rough), o, &ro);
                const float dot = o[0] * v[0] + o[1] * v[1] + o[2] * v[2];
                every = every && dot > 0.9995f && std::fabs(ro - std::max(rough, 1.5f / 512.0f)) < 0.002f;
            }
        }
        CHECK("a normal and a roughness in 10, 10, 10 and 2 bits and back", every);
        CHECK("the material bits are 0", (nr::pack_normal(normals[0], 0.5f) >> 30) == 0);
        const uint32_t up = nr::pack_normal(normals[0], 0.5f), down = nr::pack_normal(normals[1], 0.5f);
        CHECK("the sign of z is in the third channel", ((up >> 20) & 1023u) > 512u && ((down >> 20) & 1023u) < 512u && (up & 1023u) == (down & 1023u));
    }

    // ---- the switches
    {
        nr::Params p;
        CHECK("the defaults are the plug-in's", p.accum == -1 && p.prepass_d < 0.0f && !p.validate);
        CHECK("the words", nr::word(p, "nrdaccum=20") && p.accum == 20 && nr::word(p, "nrdaccum=99") && p.accum == 20 && nr::word(p, "nrdfast=4") && p.fast == 4 && nr::word(p, "nrdprepassd=0") && p.prepass_d == 0.0f &&
                               nr::word(p, "nrdvalidate=1") && p.validate && nr::word(p, "nrdhita=2.5") && p.hit_a == 2.5f && nr::word(p, "nrdreconstruct=1") && p.reconstruct == 1 && !nr::word(p, "denoise=2") && !nr::word(p, "nrdaccum") &&
                               !nr::word(p, "bounce=1"));
        lsnrd_settings s{};
        s.max_accumulated = 30, s.max_fast_accumulated = 6, s.max_stabilized = 63, s.prepass_diffuse = 30.0f, s.hit_a = 3.0f;
        nr::apply(p, s);
        CHECK("the words over the defaults, the stabilized and the fast memory kept within the longest", s.max_accumulated == 20 && s.max_fast_accumulated == 4 && s.max_stabilized == 20 && s.prepass_diffuse == 0.0f && s.hit_a == 2.5f);
        nr::Params q;
        lsnrd_settings t{};
        t.max_accumulated = 30, t.max_fast_accumulated = 6, t.max_stabilized = 63, t.prepass_diffuse = 30.0f;
        nr::apply(q, t);
        CHECK("no word, no change but the memory kept within the longest", t.max_accumulated == 30 && t.max_fast_accumulated == 6 && t.max_stabilized == 30 && t.prepass_diffuse == 30.0f);
        nr::Params z;
        nr::word(z, "nrdaccum=0");
        lsnrd_settings u{};
        u.max_accumulated = 30, u.max_fast_accumulated = 6, u.max_stabilized = 63;
        nr::apply(z, u);
        CHECK("an accumulation of 0 frames keeps the fast memory at 1 at most", u.max_accumulated == 0 && u.max_fast_accumulated == 1 && u.max_stabilized == 0);
    }
    // ---- the deferred free, the failed plug-in's idleness, the retry word
    CHECK("an object let go waits 8 frames, or goes at once", !nr::dead_due(100, 100, false) && !nr::dead_due(107, 100, false) && nr::dead_due(108, 100, false) && nr::dead_due(100, 100, true));
    CHECK("a failed plug-in is not in use", nr::counts_in_use(true, false) && !nr::counts_in_use(true, true) && !nr::counts_in_use(false, false));
    {
        nr::Params p;
        CHECK("nrdretry", !p.retry && nr::word(p, "nrdretry=1") && p.retry && nr::word(p, "nrdretry=0") && !p.retry && !nr::word(p, "nrdretry"));
    }
    std::puts("ok");
    return 0;
}
