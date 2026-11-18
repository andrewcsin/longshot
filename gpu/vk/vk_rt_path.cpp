// The path-traced mode (vk_rt_path.h, rt_pt_policy.h, shaders/rt_pt.comp, rt_pt_median.comp, rt_pt_luma.comp, docs/ray-tracing.md, Path-traced mode; design: work/rt/research/design-path-traced-mode.md).
// RX_VK_RT bit 64. Ours, not #727's.
//
// THE FRAME. A lit program stores the guides (vk_rt_guides.cpp); at the fog's composite into the scene (the opaque world is lit, nothing hazed yet) this pass runs over them:
//   luma     (a frame that is logged) the scene's colour's mean luminance over the opaque world, before the composite;
//   pass     rt_pt.comp: the pixels classed, the calibration's histograms, the views, and in `sun` mode the picture of the covered pixels, accumulated while the camera stands;
//   median   rt_pt_median.comp: the factor between the game's light values and the picture's, from the histograms, kept for the frames after;
// then the game's fog composite runs on our colour, and at the first draw into the scene after it
//   luma     the mean again: where the fog is (in the lit shaders: the two agree; in the composite: they differ).
// The lantern lights' deferred pass runs after this one and adds its light on top of the picture (there are no lights in the path mode yet: P2).
//
// WHAT IT READS FROM THE GAME: a lit draw's light block (the sun's colour, the hemisphere's) and scene block (the cube's decode) once a frame (note_draw, called from vk_draw.cpp), and the environment
// cube the lit programs sample: the fragment stage's cube descriptor of that draw, resolved through the game's handle (as vk_rt_census.cpp does), viewed as a cube at the pass.
//
// SWITCHES: RX_VK_RT=64 (or any bits with it); RX_VK_RT_PT=probe|sun|off and the words of rt_pt_policy.h Live (RX_VK_RT_PT_VIEW, _SUNGAIN, _SKY, _FACTOR, _CALPCT, _SKYLEVEL, _CONE, _CAP, _SETTLE, _LOG,
// _SKYCOLOR), live through RX_VK_RT_PT_CTL (the file's words, once a frame; `reset` restarts the accumulation once).
// STATUS LINE: `vk: rt path:` every frame for the first RX_VK_RT_PT_LOG frames the pass runs, then every 600.
#include "vk_rt_path.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "rt_di_policy.h"
#include "rt_toggle.h"   // (the Ray tracing: show row and its key)   // (kInjectScale: the lights of ours in the picture's units)
#include "rt_pt_policy.h"
#include "vk_gprof.h"
#include "vk_menu.h"    // (opts.rt_shown)
#include "vk_rt_refl_buf.h"   // (the buffer way keeps every pixel's request: the skip is for the inline way)
#include "vk_rt_glass.h"   // (the probe: what the eye meets at a pixel; glasspick)
#include "vk_rt_temple.h"   // (ours, not #727's: inside a building the rays' mask, rt_temple_policy.h)
#include "vk_rt_emitters.h"   // (how many lights the grid holds)
#include "vk_rt_alphax.h"   // (the exact test of the cut-outs' candidates: the rows, ours, not #727's)
#include "vk_rt_bindless.h"   // (the game's textures a bounce hit's colour is made of)
#include "vk_rt_hit.h"   // (the cut-outs' bits, where the device has no micromaps)
#include "vk_rt_hitrec.h"   // (the records and the residuals: RX_VK_RT_HIT=1)
#include "vk_rt_nrd.h"   // (denoise=2: the denoiser plug-in, ours, not #727's)
#include "vk_rt_show.h"   // (LampRules: the shadow rays of the lights are the Lamps picture's)
#include "rt_water_spirv.h"   // (the water's game lighting made zero in a patched variant of its program)
#include "vk_progcache.h"      // (make_module)
#include "vk_shader.h"
#include "vk_texture.h"

#include "rt_pd_policy.h"   // (D1: the denoiser's rules)
#include "shaders/rt_pd_atrous_comp_spv.h"
#include "shaders/rt_pd_compose_comp_spv.h"
#include "shaders/rt_pd_temporal_comp_spv.h"
#include "shaders/rt_volume_fill_comp_spv.h"
#include "shaders/rt_volume_check_comp_spv.h"
#include "shaders/rt_volume_cal_comp_spv.h"
#include "rt_volume_math.h"   // (ours: the calibration's thresholds, shared with the CPU model)
#include "shaders/rt_pt_alpha_comp_spv.h"
#include "shaders/rt_pt_bounce_alpha_comp_spv.h"
#include "shaders/rt_pt_bounce_alpha_fetch_comp_spv.h"
#include "shaders/rt_pt_bounce_comp_spv.h"
#include "shaders/rt_pt_bounce_full_comp_spv.h"
#include "shaders/rt_pt_hit_alpha_comp_spv.h"
#include "shaders/rt_pt_hit_alpha_exact_comp_spv.h"
#include "shaders/rt_pt_hit_alpha_exact_fetch_comp_spv.h"
#include "shaders/rt_pt_hit_alpha_fetch_comp_spv.h"
#include "shaders/rt_pt_hit_comp_spv.h"
#include "shaders/rt_pt_hit_full_comp_spv.h"
#include "shaders/rt_pt_comp_spv.h"
#include "shaders/rt_pt_copy_comp_spv.h"
#include "shaders/rt_pt_late_comp_spv.h"
#include "shaders/rt_pt_luma_comp_spv.h"
#include "shaders/rt_pt_mark_comp_spv.h"
#include "shaders/rt_pt_copy_guide_comp_spv.h"
#include "shaders/rt_pt_pixel_comp_spv.h"
#include "shaders/rt_pt_albedo_comp_spv.h"
#include "shaders/rt_flame_measure16_comp_spv.h"
#include "shaders/rt_flame_measure_comp_spv.h"   // (ours, not #727's: a flame mesh's colour measured from the picture, rt_flame_mesh.h)
#include "rt_flame_mesh.h"
#include "shaders/rt_pt_median_comp_spv.h"
#include "shaders/rt_pt_omm_comp_spv.h"
#include "shaders/rt_pt_slots_comp_spv.h"

#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk {
uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset);   // (vk_shader.cpp)
}

namespace mkwvk::rt::path {
namespace {

namespace pol = mkwvk::rt_pt;
namespace pd = mkwvk::rt_pd;

constexpr uint64_t kFog = 0x1a7482c0ec9991eaull;   // (the fog's composite: the opaque scene is lit before its first draw)
constexpr uint32_t kLightBlock = 0x4240, kSceneBlock = 0x3500;   // (the fragment stage's light block and the scene's block, by their sizes: docs/ray-tracing.md)
constexpr uint32_t kCalibBytes = 64 + (49152 + 32768) * 4;   // (16 floats, 4096 slots' sums and means (four words each), and 16384 instances' counts of bright covered pixels with no record)
constexpr uint32_t kCountersBytes = 832 * 4, kFrameBytes = 768, kFrameSlots = 8, kDummyBytes = 256;
/// A frame's block in the ring: two for each frame, the full-size pass's (kind 0) and the scaled indirect pass's (kind 1)
constexpr uint64_t frame_offset(uint64_t frame, uint32_t kind) { return (static_cast<uint64_t>(frame % kFrameSlots) * 2 + kind) * kFrameBytes; }
constexpr VkDescriptorType kSampler = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kStorage = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kBuffer = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           kUniform = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kStructure = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;

/// The writes of a push: at most kMaxWrites bindings, kMaxBuffers of them buffers. The main pass pushes 11 (13 with the cut-outs' tables), 5 of them buffers (3 + 2); a write past the arrays is refused
/// and the pass does not run (the reflection buffer's push once overflowed these and the driver crashed)
constexpr uint32_t kMaxWrites = 24, kMaxBuffers = 16;
struct Writes {
    VkWriteDescriptorSet w[kMaxWrites]{};
    VkDescriptorImageInfo image[kMaxWrites]{};
    VkDescriptorBufferInfo buffer[kMaxBuffers]{};
    VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    bool overflow = false;
    uint32_t n = 0, buffers = 0;
    VkWriteDescriptorSet& next(VkDescriptorType type) {
        if (n >= kMaxWrites) return overflow = true, w[kMaxWrites - 1];
        VkWriteDescriptorSet& x = w[n];
        x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, x.dstBinding = n, x.descriptorCount = 1, x.descriptorType = type;
        return n++, x;
    }
    void sampled(VkSampler s, VkImageView v) {
        if (n >= kMaxWrites) return void(overflow = true);
        image[n] = {s, v, VK_IMAGE_LAYOUT_GENERAL};
        const uint32_t at = n;
        next(kSampler).pImageInfo = &image[at];
    }
    void stored(VkImageView v) {
        if (n >= kMaxWrites) return void(overflow = true);
        image[n] = {VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL};
        const uint32_t at = n;
        next(kStorage).pImageInfo = &image[at];
    }
    void buffer_of(VkDescriptorType type, VkBuffer b, VkDeviceSize offset, VkDeviceSize range) {
        if (buffers >= kMaxBuffers || n >= kMaxWrites) return void(overflow = true);
        buffer[buffers] = {b, offset, range};
        next(type).pBufferInfo = &buffer[buffers++];
    }
    void storage_buffer(VkBuffer b, VkDeviceSize offset, VkDeviceSize range) { buffer_of(kBuffer, b, offset, range); }
    void uniform_buffer(VkBuffer b, VkDeviceSize offset, VkDeviceSize range) { buffer_of(kUniform, b, offset, range); }
    void structure(VkAccelerationStructureKHR a) {
        if (n >= kMaxWrites) return void(overflow = true);
        tlas = a, as.accelerationStructureCount = 1, as.pAccelerationStructures = &tlas;
        next(kStructure).pNext = &as;
    }
};

struct Pipe {
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    bool tried = false;
};
struct Image {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t width = 0, height = 0;
    uint64_t bytes = 0;   // (what its memory is: counted into State::bytes_live while it is held, bytes_pending while it waits to be freed)
};

/// The game's light block as a lit draw has it, and the environment cube it binds
struct Light {
    uint64_t frame = 0;
    bool known = false;
    float decode[2]{1.0f, 1.0f}, sun[3]{}, sky[3]{}, ground[3]{}, ambient_scale = 0.0f;
    uint64_t cube_frame = 0;
    Texture* cube = nullptr;
    nvn_tex cube_nt{};
    nvn_view cube_nv{};
    bool cube_has_view = false;
    uint32_t cube_id = 0;
};
/// The block of ours the pass reads (rt_pt.comp PtFrame, std140, row major): 272 bytes
struct Frame {
    float inv_view_proj[16];
    float eye[4], sun[4], sun_col[4], sky_col[4], decode[4];
    int32_t size[4], frame[4];
    float bias[4], stop[4], lunit[4];
    int32_t lights[4];
    float hit[4], bounce[4], more[4], mover[4];
    float prev_view_proj[16];
    int32_t scaled[4];
    int32_t probe[4];
    float emis[4];
    float lightx[4];
    int32_t cuts[4];
    float prev_eye[4];
    float emit[4];   // (emitsample: on, candidates, cut, the glow strength: emitgain if written, else the menu row's)
    float emit2[4];  // (emitfull: on, the diffuse history's frames, the highlight's, the reuse cap)
    float vol0[4], vol1[4];   // (ours: the fog volume, rt_pt.comp: the mode, the steps, the finest cell, the gain; the far plane)
    float jit[4];    // (xy: a static point's displacement by the jitter, texels; z: bilinear history fetch)
};
static_assert(sizeof(Frame) <= kFrameBytes);
static_assert(sizeof(Frame) == 544, "rt_pt.comp's block");

struct State {
    std::mutex mu;
    pol::Live live = pol::live_from_env();
    pd::Settings dn = pd::from_env();
    std::string ctl_last;
    // made once
    bool tried = false, ready = false;
    Pipe main, bounce, hit, hit_exact, median, luma, mark, copy, copy_guide, late_pass, slots, pd_temporal, pd_atrous, pd_compose;
    bool hit_told = false;
    const char* hit_why = "";
    bool hit_in_use = false, bounce_used = false;
    VkSampler point = VK_NULL_HANDLE, linear = VK_NULL_HANDLE;
    VkBuffer counters = VK_NULL_HANDLE, calib = VK_NULL_HANDLE, frames = VK_NULL_HANDLE, dummy = VK_NULL_HANDLE;
    VmaAllocation counters_memory = nullptr, calib_memory = nullptr, frames_memory = nullptr, dummy_memory = nullptr;
    uint8_t* counters_at = nullptr;
    float* calib_at = nullptr;
    uint8_t* frames_at = nullptr;
    Image dummy_cube;       // (1 x 1, six faces: stands in for the game's cube)
    VkImageView dummy_cube_view = VK_NULL_HANDLE;
    // the images made and freed, for the status line: what is held now, what waits for its frames to pass (free_dead), how many were made and freed since the start
    uint32_t imgs_made = 0, imgs_freed = 0;
    uint64_t bytes_live = 0, bytes_pending = 0;
    // the late layers (latecopy): the scene's colour before the first late draw of the frame and at the fog's composite, and what the draws of the frame have said so far
    struct CurDraw {   // (the draw being recorded, as pt_note_draw saw it: the hook before it (before_late_draw) reads it)
        uint64_t key = 0, frame = 0;
        bool colour = false, blended = false, patched = false;
        uint32_t depth_test = 0, depth_write = 0, depth_func = 0, offset = 0, a2c = 0, mask = 0, src = 0, dst = 0;
        int scissor[2]{};
    } cur;
    // (the pixel history probe, pixhist=x,y: a 1 x 1 copy of the pixel into a host-visible buffer before each draw into the scene, read some frames later)
    struct PixEntry {
        uint64_t frame = 0, key = 0, target = 0;
        uint32_t slot = 0, src = 0, dst = 0, blended = 0, depth_test = 0, depth_write = 0, depth_func = 0, patched = 0, mask = 0;
        bool after_fog = false, closing = false;
        uint64_t geometry = 0;   // (ours: the scene's hash of the draw's geometry, and what the intake did with it: SceneDrawFacts)
        SceneDrawFacts facts;
    };
    Pipe pixel, albedo_fix;
    // (ours, not #727's: the measured draws' colour from the picture, flame_measure_hook: the target's colour before the first draw of a run in `fm_copy`, the groups' sums, the draws' rectangles and records, the host-visible result)
    Pipe fm_pipe, fm_pipe16;   // (the scene colour's format, and half floats: a particle layer)
    Image fm_copy;
    VkFormat fm_format = VK_FORMAT_UNDEFINED;
    VkBuffer fm_sums = VK_NULL_HANDLE, fm_res = VK_NULL_HANDLE, fm_groups = VK_NULL_HANDLE, fm_jobs = VK_NULL_HANDLE;
    VmaAllocation fm_sums_mem = nullptr, fm_res_mem = nullptr, fm_groups_mem = nullptr, fm_jobs_mem = nullptr;
    uint32_t* fm_res_at = nullptr;
    bool fm_failed = false;
    struct FmJob {   // (a measured draw of a batch: the slot of its light's record, the place of its result, its rectangle, area and the pixels it needs)
        uint32_t slot = 0, res_at = 0;
        rt_flame_mesh::Job job;
    };
    struct FmBatch {   // (the measured draws of a run of consecutive draws into one target: one copy before the first, one reduction after the last)
        bool on = false, half = false, behind = false, after = false;   // (behind: the draws are a glass pane's: the colour before them is what is measured; after: opaque unlit draws': the colour they wrote)
        uint64_t frame = 0;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        uint32_t width = 0, height = 0, n = 0;
        FmJob jobs[rt_flame_mesh::kJobsMax];
    } fm_batch;
    struct FmEntry {
        uint64_t frame = 0;
        uint32_t slot = 0, res_at = 0;
    };
    std::vector<FmEntry> fm_entries;
    uint32_t fm_n = 0, fm_total = 0, fm_batches = 0, fm_draws_total = 0;
    uint64_t fm_frame = ~0ull;
    VkBuffer pix_buf = VK_NULL_HANDLE;
    VmaAllocation pix_mem = nullptr;
    float* pix_at = nullptr;
    int pix_left = 0, pix_px = 0, pix_py = 0, pix_w = 0, pix_h = 0;
    float pix_x = -1.0f, pix_y = -1.0f;
    uint32_t pix_n = 0;
    uint64_t pix_frame = ~0ull;
    bool pix_dirty = false, pix_failed = false;
    bool pix_glass = false;   // (ours: the pixel history under way is a glass pick, `glassdraw=`)
    VkImageView pix_view = VK_NULL_HANDLE;
    std::vector<PixEntry> pix_entries;
    Image before, after, before_guide;   // (before_guide: the albedo guide at the last copy, RGBA8)
    uint32_t late_guided = 0, late_copies = 0, late_dirty_frames = 0;
    uint64_t main_area = 0;   // (the area of the largest scene view seen: the main scene's; a target a quarter of it or less is a small scene of the game's, a 128 x 128 preview, and no part of the mode's)
    bool small_told = false;
    std::map<uint64_t, uint32_t> unguided;   // (the opaque colour draws into the scene of a program the guide patch did not take, by program, since the last status: their pixels are the game's own colour, the mode does not light them)
    bool late_taken = false, late_dirty = false, late_stale = false, late_guide_copied = false;   // (stale: a guided draw came after the last copy)
    uint32_t late_recopies = 0, late_recopy_total = 0;      // (the copies taken again this frame, and since the start)
    // the late probe (RX_VK_RT_PT_LATE=<frames>): the draws before the fog's composite that write colour, by program and state, to find what writes a pixel the guides do not know of (docs, Path-traced mode)
    std::map<std::string, std::pair<uint32_t, uint32_t>> late;   // (by program and state: the draws, and the guided draws before the first)
    std::atomic<int> late_left{[] {
        const char* e = getenv("RX_VK_RT_PT_LATE");
        return e && *e ? std::min(std::max(std::atoi(e), 0), 1000) : 0;
    }()};   // (frames the probe still logs: the environment's at the start, `lateprobe=` live)
    uint64_t late_frame = 0;
    uint32_t dn_idle = 0, off_idle = 0;   // (frames the denoiser's images have had no use, the mode has been off)
    Image sunh;             // (the sun's per-pixel history (RGBA16F, two layers by the run's parity, kHistLayers): the sun's light and the number of frames it holds; the motion vectors of the stamps carry it across a moving camera)
    Image hist, mom, filt;  // (D1: the signals' history by the frame's parity (RGBA32F, 4 layers: diffuse, specular), the luminance moments (RGBA16F, 2), the filter's two signals (RGBA16F, 4))
    bool dn_told = false, dn_failed = false, dn_in_use = false;
    bool sun_exact = false;      // (the frame's pass had the exact test)
    bool told_bits = false;      // (the bits asked and run, said once)
    int scale_in_use = 1, sample_at[2]{};   // (the scale the frame's trace pass used, and its sample pixel in a block)
    bool split_last = false;      // (the frame before's pass was the split one: denoise=2)
    uint32_t mask_level_tmp = 0, mask_layer_tmp = 0;   // (the light mask's level and layer of this frame)
    int depth_last = 0;           // (the path's depth of the frame before, and the bounce strength: a change restarts)
    float bounce_last = 0.0f;
    int scale_last = 1;           // (the indirect light's scale of the frame before: a change restarts)
    uint32_t nrd_retries = 0;
    bool nrd_told = false, nrd_in_use = false;   // (denoise=2: its refusal said once; the plug-in ran the frame before)
    uint8_t dn_engine = 0;                       // (the engine that made the last run's history: 0 none, 1 the mode's own, 2 the plug-in)
    pol::Drift drift;            // (the sun's change a frame, smoothed)
    uint32_t memory_cap = 0, capped_frames = 0, light_cuts = 0, sun_drifts = 0;   // (the memory the accumulation may have this frame; the frames it was held below the cap; the cuts for small changes of the lights; the frames the sun changed without a restart)
    bool was_hidden = false;     // (the game's own picture was shown since the last run: the Ray tracing: show row)
    bool dn_last_ran = false;    // (the last run had the denoiser: its history is the run before's)
    uint32_t runs = 0;           // (runs of the pass: the parity of the stamps and of the history by it, so that frames the pass stood aside for leave the run before's the previous one)
    float eye_last[3]{};         // (the camera's place in the frame before, whether or not the pass ran)
    uint64_t eye_frame = 0;
    uint32_t still_frames = 0;   // (frames the camera has stood, 1 on the first)
    Image accum;            // (RGBA32F, five times the scene's width, rt_pt_policy.h kPlanes)
    uint32_t width = 0, height = 0;
    std::vector<std::pair<Image, uint64_t>> dead;
    // views of the game's textures, kept by the image's handle: all go when any texture does
    struct Kept {
        VkImage image;
        uint32_t aspect;
        VkImageView view;
    };
    std::vector<Kept> views;
    uint64_t views_gen = 0;
    std::vector<std::pair<VkImageView, uint64_t>> dead_views;
    // the game's lighting as read
    Light light;
    // the game's fog volume (ours, docs/ray-tracing.md, The fog volume): what the composite 1a7482c0ec9991ea has bound and the world-space store the rays gather from
    struct Volume {
        bool known = false;          // (the composite's block and its two 3D textures were read this or the frame before)
        uint64_t frame = 0, texture_ids[2]{};
        Texture* tau = nullptr;      // (fs_tex2_28: the optical depth, cumulative)
        Texture* ins = nullptr;      // (fs_tex2_20: the in-scatter, cumulative)
        nvn_tex nt[2]{};
        nvn_view nv[2]{};
        bool has_view[2]{};
        float c4[6]{};               // (c4[380] near, c4[381] far, c4[382] the slice exponent, c4[384] and c4[385] the textures' scale of u and v, c4[386] the slice scale)
        std::string why = "no fog composite seen";
        bool ran = false, told = false, clear_next = true;
        uint64_t fills = 0, cleared = 0, dump_frame = 0, dumps = 0;
        uint64_t cleared_jump = 0, cleared_gap = 0, cleared_ids = 0;   // (what cleared the store: a camera jump over 50 m, a gap of over 1800 frames with no fog composite, volumes that are neither of the two pairs the game swaps between)
        uint64_t pair_ids[2][2]{};                                     // (the two pairs of volumes the game swaps between frame by frame: their texture ids)
        std::string refused;         // (the last reason the fill did not run, told once each time it changes)
        float eye_last[3]{};
        uint64_t eye_frame = 0;
    } vol;
    // (ours: the sky the mode's last pass used, for the reflection views: the cube's view, its decode and the sky's gain, and the frame)
    VkImageView sky_view = VK_NULL_HANDLE;
    float sky_decode[4]{}, sky_colour[4]{};
    bool sky_cube = false;
    uint64_t sky_frame = 0;
    Image vol_store, vol_owner, vol_dummy;   // (the store: rgba16f 64 x 64 x 192; its owner stamps r32ui; a 1 x 1 x 1 stand-in)
    VkBuffer vol_ubo = VK_NULL_HANDLE;
    VmaAllocation vol_ubo_memory = nullptr;
    uint8_t* vol_ubo_at = nullptr;
    Pipe vol_fill, vol_check, vol_cal_pipe;   // (the calibration's resolve pass)
    VkBuffer vol_cal = VK_NULL_HANDLE;        // (the calibration's sums of the frame (words 0 .. 31, cleared each frame) and its state (32 ..): rt_volume_cal.comp; host-visible, the status reads it)
    VmaAllocation vol_cal_memory = nullptr;
    volatile uint32_t* vol_cal_at = nullptr;
    std::string vol_made_why;   // (why the store's pieces could not be made, once: volume_make)
    float ambient_scale = 0.0f;
    // the frame
    uint64_t frame = 0, fog_frame = 0, frames_run = 0, first_run = 0;
    bool after_pending = false, luma_target_set = false;
    Texture* luma_color = nullptr;
    uint32_t luma_level = 0, luma_layer = 0;
    std::atomic<uint64_t> shown_frame{0}, refl_skipped{0};   // (the last frame the picture was shown; lit draws whose reflection was skipped since the start)
    uint64_t written[pol::kSlots]{};   // (the frame a slot was written in, 0: never)
    float probe_now[3]{-1.0f, -1.0f, 0.0f};   // (this frame's probe place, copied to probe_at with the slot)
    float probe_at[pol::kSlots][3]{};  // (the probe's place the slot's frame had (fractions, -1 none) and whether it was glasspick's (1) or probepixel's (0))
    uint32_t slot_now = 0;
    // the accumulation
    pol::Camera cam;
    bool have_cam = false, need_clear = true, sun_dir_known = false, camera_moved = false;
    float prev_eye[3]{};
    uint32_t since_reset = 0, acc_frames = 0, held = 0;
    uint32_t resets[6]{};
    // the log
    uint32_t told = 0, di_aside = 0, game_lamps = 0, grid_lights = 0;
    uint64_t lights_picture = 0;   // (the frame whose picture has the lights in it)
    bool lights_grid = false, lights_list = false;
    bool told_cube = false, told_no_light = false, told_lights = false;
    const char* cube_why = "no lit draw has shown its bindings yet";
};
State& st() {
    static State& s = *new State;   // (never destroyed: the game's threads may come while the process leaves)
    return s;
}
/// (k.mu held)
std::string unguided_report() {
    State& k = st();
    std::vector<std::pair<uint32_t, uint64_t>> by;
    for (const auto& [key, n] : k.unguided) by.push_back({n, key});
    k.unguided.clear();
    std::sort(by.rbegin(), by.rend());
    std::string out;
    char b[48];
    for (size_t i = 0; i < by.size() && i < 12; i++) {
        std::snprintf(b, sizeof b, "%s%016llx %u", i ? ", " : "", static_cast<unsigned long long>(by[i].second), by[i].first);
        out += b;
    }
    return out;
}


bool scene_sized(const DrawTargets& at) {
    const View& v = view();
    return at.n && at.color[0] && at.color_format[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && v.valid && v.frame == texture_frame_no() && at.width == v.width && at.height == v.height;
}

void free_dead(State& k) {
    const uint64_t now = texture_frame_no();
    for (size_t i = 0; i < k.dead.size();) {
        if (now - k.dead[i].second < 8) {
            i++;
            continue;
        }
        const Image& im = k.dead[i].first;
        if (im.view) vkDestroyImageView(dev.device, im.view, nullptr);
        destroy_image(im.image, im.memory);
        k.imgs_freed++, k.bytes_pending -= std::min(k.bytes_pending, im.bytes);
        k.dead.erase(k.dead.begin() + static_cast<ptrdiff_t>(i));
    }
    for (size_t i = 0; i < k.dead_views.size();) {
        if (now - k.dead_views[i].second < 8) {
            i++;
            continue;
        }
        vkDestroyImageView(dev.device, k.dead_views[i].first, nullptr);
        k.dead_views.erase(k.dead_views.begin() + static_cast<ptrdiff_t>(i));
    }
}

/// A view of one of the game's textures (its colour or depth). Kept by the image's handle, so they all go when any texture does: a handle may then be another image's
VkImageView game_view(State& k, const Texture* tex, VkImageAspectFlags aspect, uint32_t level, uint32_t layer) {
    const uint64_t gen = texture_destroy_generation();
    if (gen != k.views_gen) {
        for (const State::Kept& v : k.views) k.dead_views.push_back({v.view, texture_frame_no()});
        k.views.clear(), k.views_gen = gen;
    }
    for (const State::Kept& v : k.views)
        if (v.image == tex->image && v.aspect == static_cast<uint32_t>(aspect)) return v.view;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = tex->image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = tex->format;
    vc.subresourceRange = {aspect, level, 1, layer, 1};
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(dev.device, &vc, nullptr, &view) != VK_SUCCESS) return VK_NULL_HANDLE;
    k.views.push_back({tex->image, static_cast<uint32_t>(aspect), view});
    return view;
}

bool make_image(VkCommandBuffer cmd, Image& im, VkFormat format, uint32_t width, uint32_t height, uint32_t layers, bool cube) {
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ic.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ic.imageType = VK_IMAGE_TYPE_2D, ic.format = format, ic.extent = {width, height, 1}, ic.mipLevels = 1, ic.arrayLayers = layers;
    ic.samples = VK_SAMPLE_COUNT_1_BIT, ic.tiling = VK_IMAGE_TILING_OPTIMAL;
    ic.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!create_image(ic, im.image, im.memory)) return false;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = im.image, vc.viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE : layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, vc.format = format;
    vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
    if (vkCreateImageView(dev.device, &vc, nullptr, &im.view) != VK_SUCCESS) return false;
    im.width = width, im.height = height;
    im.bytes = static_cast<uint64_t>(width) * height * layers * (format == VK_FORMAT_R32G32B32A32_SFLOAT ? 16u : format == VK_FORMAT_B10G11R11_UFLOAT_PACK32 ? 4u : 8u);   // (the formats made here)
    State& held = st();   // (the caller holds its lock)
    held.imgs_made++, held.bytes_live += im.bytes;
    VkImageMemoryBarrier2 ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    ib.srcStageMask = VK_PIPELINE_STAGE_2_NONE, ib.srcAccessMask = VK_ACCESS_2_NONE;
    ib.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    ib.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = im.image, ib.subresourceRange = vc.subresourceRange;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &ib;
    vkCmdPipelineBarrier2(cmd, &di);
    const VkClearColorValue black{};
    vkCmdClearColorImage(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &vc.subresourceRange);
    return true;
}

/// A 3D image of the volume store (ours): the layout as make_image's, general, cleared
bool make_image3d(VkCommandBuffer cmd, Image& im, VkFormat format, uint32_t width, uint32_t height, uint32_t depth, uint32_t texel_bytes) {
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ic.imageType = VK_IMAGE_TYPE_3D, ic.format = format, ic.extent = {width, height, depth}, ic.mipLevels = 1, ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT, ic.tiling = VK_IMAGE_TILING_OPTIMAL;
    ic.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!create_image(ic, im.image, im.memory)) return false;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = im.image, vc.viewType = VK_IMAGE_VIEW_TYPE_3D, vc.format = format;
    vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(dev.device, &vc, nullptr, &im.view) != VK_SUCCESS) return false;
    im.width = width, im.height = height;
    im.bytes = static_cast<uint64_t>(width) * height * depth * texel_bytes;
    State& held = st();   // (the caller holds its lock)
    held.imgs_made++, held.bytes_live += im.bytes;
    VkImageMemoryBarrier2 ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    ib.srcStageMask = VK_PIPELINE_STAGE_2_NONE, ib.srcAccessMask = VK_ACCESS_2_NONE;
    ib.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    ib.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = im.image, ib.subresourceRange = vc.subresourceRange;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &ib;
    vkCmdPipelineBarrier2(cmd, &di);
    const VkClearColorValue black{};
    vkCmdClearColorImage(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &vc.subresourceRange);
    return true;
}
void let_go(State& k, Image& im) {
    if (im.image) k.dead.push_back({im, texture_frame_no()}), k.bytes_live -= std::min(k.bytes_live, im.bytes), k.bytes_pending += im.bytes;
    im = Image{};
}

/// One compute pipeline with push descriptors and push constants, tried once (vk_rt_di_def.cpp make_pipe's way)
bool make_pipe(Pipe& p, const uint32_t* code, size_t bytes, const std::vector<VkDescriptorType>& bindings, uint32_t push, const char* what, VkDescriptorSetLayout second = VK_NULL_HANDLE) {
    if (p.pipeline) return true;
    if (p.tried) return false;
    p.tried = true;
    std::vector<VkDescriptorSetLayoutBinding> b;
    for (size_t i = 0; i < bindings.size(); i++) b.push_back({static_cast<uint32_t>(i), bindings[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = static_cast<uint32_t>(b.size()), li.pBindings = b.data();
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return logf("vk: rt path: the %s's set layout was not made", what), false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    const VkDescriptorSetLayout sets[2] = {set, second};
    pi.setLayoutCount = second ? 2 : 1, pi.pSetLayouts = sets;
    if (push) pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &p.layout) != VK_SUCCESS) return logf("vk: rt path: the %s's layout was not made", what), false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = bytes, mi.pCode = code;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return logf("vk: rt path: the %s's module was not made", what), false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = p.layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p.pipeline) != VK_SUCCESS) p.pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    if (!p.pipeline) logf("vk: rt path: the %s pipeline was not made", what);
    return p.pipeline != VK_NULL_HANDLE;
}
void run(VkCommandBuffer cmd, const Pipe& p, const Writes& w, uint32_t width, uint32_t height, const void* push, uint32_t push_size, VkDescriptorSet second = VK_NULL_HANDLE) {
    if (w.overflow) return;   // (never pushed: see kMaxWrites)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, w.n, w.w);
    if (second) vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 1, 1, &second, 0, nullptr);
    if (push_size) vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size, push);
    vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
}

/// The pass's pipeline for the device's cut-out build, and the two small ones (k.mu held; once)
bool make_pipes(State& k) {
    // (binding types in rt_pt.comp's order: the structure, the depth and the three guides, the scene's colour, the accumulation, the counters, the calibration, the cube, the block; the cut-outs' two tables)
    // (rt_pt.comp's bindings: + the game's lamps' list, the light grid, the materials)
    std::vector<VkDescriptorType> b = {kStructure, kSampler, kSampler, kSampler, kSampler, kStorage, kStorage, kBuffer, kBuffer, kSampler, kUniform, kBuffer, kBuffer, kBuffer};
    if (scene_alpha()) b.push_back(kBuffer), b.push_back(kBuffer);
    b.push_back(kStorage);   // (the sun's history)
    b.push_back(kSampler);   // (the game's light mask: the occlusion, the last binding)
    b.push_back(kSampler);   // (ours: the fog volume's store, after it)
    b.push_back(kSampler);   // (ours, the EMISSION GUIDE: its image, after that)
    const bool ok = scene_alpha()  ? make_pipe(k.main, RT_PT_ALPHA_COMP_SPV, sizeof RT_PT_ALPHA_COMP_SPV, b, 0, "pass, cut-outs by their bits")
                    : scene_cuts() ? make_pipe(k.main, RT_PT_OMM_COMP_SPV, sizeof RT_PT_OMM_COMP_SPV, b, 0, "pass, micromaps")
                                   : make_pipe(k.main, RT_PT_COMP_SPV, sizeof RT_PT_COMP_SPV, b, 0, "pass");
    return ok && make_pipe(k.median, RT_PT_MEDIAN_COMP_SPV, sizeof RT_PT_MEDIAN_COMP_SPV, {kBuffer, kBuffer}, 16, "calibration") &&
           make_pipe(k.luma, RT_PT_LUMA_COMP_SPV, sizeof RT_PT_LUMA_COMP_SPV, {kStorage, kSampler, kBuffer}, 16, "fog measurement");
}

/// The denoiser's three pipelines (D1), made when first wanted (k.mu held; once): the guides' normal, albedo and specular, the trace pass's image, the history, the moments, the filter's signals, the scene,
/// the trace pass's block, the counters
bool make_denoise_pipes(State& k) {
    const std::vector<VkDescriptorType> b = {kSampler, kSampler, kSampler, kStorage, kStorage, kStorage, kStorage, kStorage, kUniform, kBuffer};
    return make_pipe(k.pd_temporal, RT_PD_TEMPORAL_COMP_SPV, sizeof RT_PD_TEMPORAL_COMP_SPV, b, 64, "denoiser's temporal pass") && make_pipe(k.pd_atrous, RT_PD_ATROUS_COMP_SPV, sizeof RT_PD_ATROUS_COMP_SPV, b, 64, "denoiser's filter") &&
           make_pipe(k.pd_compose, RT_PD_COMPOSE_COMP_SPV, sizeof RT_PD_COMPOSE_COMP_SPV, b, 64, "denoiser's composition");
}

/// The pass with the bounce (P3), made when first wanted (k.mu held): the four builds the reflection buffer's pass has (FULL: micromaps and position fetch; plain; the cut-outs' bits with and without position
/// fetch), with the hit's colour from the game's textures (the bindless table is set 1) when `with_hit`
bool make_bounce_pipe(State& k, bool with_hit) {
    Pipe& p = with_hit ? k.hit : k.bounce;
    if (p.pipeline) return true;
    if (p.tried) return false;
    std::vector<VkDescriptorType> b = {kStructure, kSampler, kSampler, kSampler, kSampler, kStorage, kStorage, kBuffer, kBuffer, kSampler, kUniform, kBuffer, kBuffer, kBuffer};
    if (scene_alpha()) b.push_back(kBuffer), b.push_back(kBuffer);
    if (with_hit) b.push_back(kBuffer), b.push_back(kBuffer);   // (the records, the residuals)
    b.push_back(kStorage);   // (the sun's history)
    b.push_back(kSampler);   // (the game's light mask: the occlusion, the last binding)
    b.push_back(kSampler);   // (ours: the fog volume's store, after it)
    b.push_back(kSampler);   // (ours, the EMISSION GUIDE: its image, after that)
    VkDescriptorSetLayout second = VK_NULL_HANDLE;
    if (with_hit && !(second = bindless::layout())) return p.tried = true, false;
    const bool fetch = scene_position_fetch();
    const uint32_t* code;
    size_t bytes;
    const char* what;
#define PT_PICK(name, text) code = name, bytes = sizeof name, what = text
    if (scene_alpha()) {
        if (fetch) with_hit ? (PT_PICK(RT_PT_HIT_ALPHA_FETCH_COMP_SPV, "pass with the bounce and the hit's colour, cut-outs by their bits, position fetch"), 0) : (PT_PICK(RT_PT_BOUNCE_ALPHA_FETCH_COMP_SPV, "pass with the bounce, cut-outs by their bits, position fetch"), 0);
        else with_hit ? (PT_PICK(RT_PT_HIT_ALPHA_COMP_SPV, "pass with the bounce and the hit's colour, cut-outs by their bits"), 0) : (PT_PICK(RT_PT_BOUNCE_ALPHA_COMP_SPV, "pass with the bounce, cut-outs by their bits"), 0);
    } else if (scene_cuts() && fetch) {
        with_hit ? (PT_PICK(RT_PT_HIT_FULL_COMP_SPV, "pass with the bounce and the hit's colour, micromaps and position fetch"), 0) : (PT_PICK(RT_PT_BOUNCE_FULL_COMP_SPV, "pass with the bounce, micromaps and position fetch"), 0);
    } else {
        with_hit ? (PT_PICK(RT_PT_HIT_COMP_SPV, "pass with the bounce and the hit's colour"), 0) : (PT_PICK(RT_PT_BOUNCE_COMP_SPV, "pass with the bounce"), 0);
    }
#undef PT_PICK
    return make_pipe(p, code, bytes, b, 0, what, second);
}

/// The hit's build with the exact test of the cut-outs' candidates in the game's texture (sunalpha=exact): the hit's bindings with the exact rows' buffer between the cut-outs' tables and the records; the bindless table is its
/// set 1 as the hit's (k.mu held; once)
bool make_exact_pipe(State& k) {
    Pipe& p = k.hit_exact;
    if (p.pipeline) return true;
    if (p.tried) return false;
    VkDescriptorSetLayout second = VK_NULL_HANDLE;
    if (!scene_alpha() || !alphax::variants() || !(second = bindless::layout())) return p.tried = true, false;
    std::vector<VkDescriptorType> b = {kStructure, kSampler, kSampler, kSampler, kSampler, kStorage, kStorage, kBuffer, kBuffer, kSampler, kUniform, kBuffer, kBuffer, kBuffer, kBuffer, kBuffer, kBuffer, kBuffer, kBuffer};
    b.push_back(kStorage);   // (the sun's history)
    b.push_back(kSampler);   // (the game's light mask: the occlusion, the last binding)
    b.push_back(kSampler);   // (ours: the fog volume's store, after it)
    b.push_back(kSampler);   // (ours, the EMISSION GUIDE: its image, after that)
    return scene_position_fetch() ? make_pipe(p, RT_PT_HIT_ALPHA_EXACT_FETCH_COMP_SPV, sizeof RT_PT_HIT_ALPHA_EXACT_FETCH_COMP_SPV, b, 0, "pass with the bounce, the hit's colour and the exact test, position fetch", second)
                                  : make_pipe(p, RT_PT_HIT_ALPHA_EXACT_COMP_SPV, sizeof RT_PT_HIT_ALPHA_EXACT_COMP_SPV, b, 0, "pass with the bounce, the hit's colour and the exact test", second);
}


// ---- the game's fog volume (ours, docs/ray-tracing.md, The fog volume) ---------------------------------------------------------------------------------------------------------------------------------
/// The store, its owner stamps, the stand-in for a pass that has none, the fill pass and its block's buffer (k.mu held; made once, when the volume is asked for)
bool volume_make(VkCommandBuffer cmd, State& k, std::string& why) {
    if (k.vol_fill.pipeline && k.vol_store.image && k.vol_owner.image && k.vol_dummy.image && k.vol_ubo && k.vol_cal && k.vol_cal_pipe.pipeline) return true;
    if (!k.vol_made_why.empty()) return why = k.vol_made_why, false;   // (tried once: its cause, said)
    const auto fail = [&](const std::string& what) { return k.vol_made_why = what, why = what, logf("vk: rt path: the fog volume: %s", what.c_str()), false; };
    // (what the device offers for the store's images, asked before they are made and printed once)
    const struct { VkFormat format; const char* name; VkImageUsageFlags usage; } want[2] = {
        {VK_FORMAT_R16G16B16A16_SFLOAT, "the store (rgba16f)", VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT},
        {VK_FORMAT_R32_UINT, "the owner stamps (r32ui)", VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT}};
    for (const auto& w : want) {
        VkImageFormatProperties fp{};
        const VkResult r = vkGetPhysicalDeviceImageFormatProperties(dev.physical, w.format, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL, w.usage, 0, &fp);
        logf("vk: rt path: the fog volume: the device's answer for %s as a 3D image with storage, sampled and transfer-dst usage: result %d, largest extent %ux%ux%u", w.name, static_cast<int>(r), fp.maxExtent.width, fp.maxExtent.height, fp.maxExtent.depth);
        if (r != VK_SUCCESS || fp.maxExtent.depth < 192) return fail(std::string(w.name) + " is not offered as a 3D storage image of 64 x 64 x 192 (result " + std::to_string(static_cast<int>(r)) + ")");
    }
    if (!k.vol_dummy.image && !make_image3d(cmd, k.vol_dummy, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 1, 8)) return fail("the 1 x 1 x 1 stand-in image was not made (create_image or its view failed)");
    if (!k.vol_store.image && !make_image3d(cmd, k.vol_store, VK_FORMAT_R16G16B16A16_SFLOAT, 64, 64, 192, 8)) return fail("the store image (rgba16f 64 x 64 x 192) was not made (create_image or its view failed)");
    if (!k.vol_owner.image && !make_image3d(cmd, k.vol_owner, VK_FORMAT_R32_UINT, 64, 64, 192, 4)) return fail("the owner stamps' image (r32ui 64 x 64 x 192) was not made (create_image or its view failed)");
    void* at = nullptr;
    if (!k.vol_ubo && (!create_buffer(static_cast<uint64_t>(kFrameSlots) * 512, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, k.vol_ubo, k.vol_ubo_memory, &at) || !at)) return fail("the fill block's buffer was not made");
    if (at) k.vol_ubo_at = static_cast<uint8_t*>(at), std::memset(at, 0, static_cast<size_t>(kFrameSlots) * 512);
    {
        void* cal_at = nullptr;
        if (!k.vol_cal && (!create_buffer(256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, k.vol_cal, k.vol_cal_memory, &cal_at) || !cal_at)) return fail("the calibration's buffer was not made");
        if (cal_at) k.vol_cal_at = static_cast<volatile uint32_t*>(cal_at), std::memset(cal_at, 0, 256), k.vol_cal_at[32] = 0x3f800000u;   // (the state starts at a factor of 1, not trusted)
    }
    // (make_pipe tries a pipe once itself and says why it failed: its own `tried` is not set here, which made every call after it refuse without a word)
    if (!make_pipe(k.vol_fill, RT_VOLUME_FILL_COMP_SPV, sizeof RT_VOLUME_FILL_COMP_SPV, {kSampler, kSampler, kStorage, kStorage, kBuffer, kUniform, kBuffer}, 0, "fog volume store")) return fail("the fill pipeline was not made (its set layout, layout, module or pipeline: the line `vk: rt path: the fog volume store ...` above says which)");
    if (!make_pipe(k.vol_check, RT_VOLUME_CHECK_COMP_SPV, sizeof RT_VOLUME_CHECK_COMP_SPV, {kSampler, kSampler, kSampler, kSampler, kBuffer, kUniform, kBuffer}, 0, "fog volume check")) return fail("the calibration check's pipeline was not made (the line `vk: rt path: the fog volume check ...` above says which)");
    if (!make_pipe(k.vol_cal_pipe, RT_VOLUME_CAL_COMP_SPV, sizeof RT_VOLUME_CAL_COMP_SPV, {kBuffer}, 4, "fog volume calibration")) return fail("the calibration's resolve pipeline was not made (see the line before)");
    logf("vk: rt path: the fog volume: the store (64 x 64 x 192 rgba16f), its stamps, the fill pipeline, the calibration check's pipeline, its resolve pipeline and the block are made");
    return true;
}

/// The composite's constant block and its two 3D textures, read at its draw (note_volume, the recording thread; once a frame): c4[380 .. 386] and the textures bound at c2+0x28 (the optical depth) and c2+0x20 (the in-scatter)
void note_volume(const NvnState& s, const Program& p) {
    State& k = st();
    const uint64_t now = texture_frame_no();
    {
        std::lock_guard lk(k.mu);
        if (k.vol.frame == now) return;
    }
    float c4[6]{};
    bool block = false;
    Texture* tex[2]{};
    nvn_tex nt[2]{};
    nvn_view nv[2]{};
    bool has_view[2]{};
    std::string why;
    for (const Stage& st : p.stages) {
        if (st.vk_stage != VK_SHADER_STAGE_FRAGMENT_BIT) continue;
        static const uint32_t words[6] = {380, 381, 382, 384, 385, 386};
        for (int i = 0; i < 6; i++) {
            const uint32_t w = stage_cbuf_word(s, st, 4, words[i] * 4);
            std::memcpy(&c4[i], &w, 4);
        }
        block = std::isfinite(c4[0]) && std::isfinite(c4[1]) && c4[0] > 0.0f && c4[1] > c4[0] && c4[1] < 100000.0f && std::isfinite(c4[2]) && c4[2] > 0.0f && std::isfinite(c4[3]) && std::isfinite(c4[4]) && std::isfinite(c4[5]);
        if (!block) why = "the composite's constant block does not read as c4[380] < c4[381], a positive exponent, finite scales";
        for (const auto& td : st.info.texture_descriptors) {
            if (td.type != Shader::TextureType::Color3D || td.cbuf_index != 2 || (td.cbuf_offset != 0x28 && td.cbuf_offset != 0x20)) continue;
            const int which = td.cbuf_offset == 0x28 ? 0 : 1;
            const uint32_t handle = stage_cbuf_word(s, st, td.cbuf_index, td.cbuf_offset);
            if (!(handle & 0xFFFFF) || !texture_of(static_cast<int>(handle & 0xFFFFF), &nt[which], &nv[which], &has_view[which])) {
                why = "a volume's handle is not a registered texture";
                continue;
            }
            tex[which] = texture_get(&nt[which], false);
            if (tex[which] && !tex[which]->image) tex[which] = nullptr, why = "a volume's texture has no image";
        }
    }
    // what the composite's draw has bound, once at first, then every 600 frames (and for the first three): every texture of the fragment stage and the first 64 words of the constant blocks, as hex and as floats,
    // so that a run names the volumes and the block's layout for certain
    bool dump = false;
    {
        std::lock_guard lk(k.mu);
        dump = k.vol.dumps < 3 || now >= k.vol.dump_frame + 600;
        if (dump) k.vol.dump_frame = now, k.vol.dumps++;
    }
    if (dump) {
        for (const Stage& st : p.stages) {
            if (st.vk_stage != VK_SHADER_STAGE_FRAGMENT_BIT) continue;
            int i = 0;
            for (const auto& td : st.info.texture_descriptors) {
                const uint32_t handle = stage_cbuf_word(s, st, td.cbuf_index, td.cbuf_offset);
                nvn_tex dn{};
                nvn_view dv{};
                bool dh = false;
                const bool reg = (handle & 0xFFFFF) && texture_of(static_cast<int>(handle & 0xFFFFF), &dn, &dv, &dh);
                Texture* t = reg ? texture_get(&dn, false) : nullptr;
                if (t)
                    logf("vk: rt path: fog composite texture %d: shader type %d, c%u+0x%x, handle %#x, texture #%u %s %ux%ux%u, %u layers, %u levels, format %d", i, static_cast<int>(td.type), td.cbuf_index, td.cbuf_offset, handle, t->id,
                         t->type == VK_IMAGE_TYPE_3D ? "3D" : t->type == VK_IMAGE_TYPE_1D ? "1D" : "2D", t->width, t->height, t->depth, t->layers, t->levels, static_cast<int>(t->format));
                else
                    logf("vk: rt path: fog composite texture %d: shader type %d, c%u+0x%x, handle %#x: %s", i, static_cast<int>(td.type), td.cbuf_index, td.cbuf_offset, handle, reg ? "no image" : "not a registered texture");
                i++;
            }
            for (uint32_t idx = 0; idx < 6; idx++) {   // (the shader's constant buffer numbers: c3 holds the camera, c4 the fog's block)
                for (uint32_t half = 0; half < 2; half++) {
                    char hex[400], fl[400];
                    int a = 0, b = 0;
                    hex[0] = fl[0] = 0;
                    for (uint32_t w = half * 32; w < half * 32 + 32; w++) {
                        const uint32_t v = stage_cbuf_word(s, st, idx, w * 4);
                        float f;
                        std::memcpy(&f, &v, 4);
                        a += std::snprintf(hex + a, sizeof hex - static_cast<size_t>(a), "%x ", v);
                        b += std::snprintf(fl + b, sizeof fl - static_cast<size_t>(b), "%.3g ", std::isfinite(f) ? static_cast<double>(f) : 0.0);
                    }
                    logf("vk: rt path: fog composite c%u words %u..%u as hex: %s", idx, half * 32, half * 32 + 31, hex);
                    logf("vk: rt path: fog composite c%u words %u..%u as floats: %s", idx, half * 32, half * 32 + 31, fl);
                }
            }
            for (uint32_t w0 = 376; w0 < 392; w0 += 16) {   // (the words the composite's constants are read from: c4[376 .. 391])
                char fl[400];
                int b = 0;
                fl[0] = 0;
                for (uint32_t w = w0; w < w0 + 16; w++) {
                    const uint32_t v = stage_cbuf_word(s, st, 4, w * 4);
                    float f;
                    std::memcpy(&f, &v, 4);
                    b += std::snprintf(fl + b, sizeof fl - static_cast<size_t>(b), "[%u]=%.4g(%x) ", w, std::isfinite(f) ? static_cast<double>(f) : 0.0, v);
                }
                logf("vk: rt path: fog composite c4 around the volume's words: %s", fl);
            }
            for (int bind = 0; bind < 16; bind++)
                if (s.ubo[1][bind].addr) logf("vk: rt path: fog composite fragment block %d: address %#llx, %u bytes", bind, static_cast<unsigned long long>(s.ubo[1][bind].addr), static_cast<unsigned>(s.ubo[1][bind].size));
        }
    }
    std::lock_guard lk(k.mu);
    k.vol.frame = now;
    k.vol.known = block && tex[0] && tex[1];
    if (k.vol.known) {
        const uint64_t id0 = tex[0]->id, id1 = tex[1]->id;
        // (the two pairs of volumes alternate frame by frame (ids 499/498 and 502/501 in the Deku Tree: the game's temporal history): a change of ids between the two pairs is no change of place; a pair that is neither is
        // new volumes (another area, a new size): the store starts empty)
        const bool pair0 = id0 == k.vol.pair_ids[0][0] && id1 == k.vol.pair_ids[0][1], pair1 = id0 == k.vol.pair_ids[1][0] && id1 == k.vol.pair_ids[1][1];
        if (!pair0 && !pair1) {
            if (k.vol.pair_ids[0][0] != 0 || k.vol.pair_ids[1][0] != 0) k.vol.clear_next = true, k.vol.cleared_ids++;
            k.vol.pair_ids[1][0] = k.vol.pair_ids[0][0], k.vol.pair_ids[1][1] = k.vol.pair_ids[0][1];
            k.vol.pair_ids[0][0] = id0, k.vol.pair_ids[0][1] = id1;
        }
        k.vol.texture_ids[0] = id0, k.vol.texture_ids[1] = id1;
        k.vol.tau = tex[0], k.vol.ins = tex[1];
        for (int i = 0; i < 2; i++) k.vol.nt[i] = nt[i], k.vol.nv[i] = nv[i], k.vol.has_view[i] = has_view[i];
        std::memcpy(k.vol.c4, c4, sizeof c4);
        k.vol.why = "read";
    } else {
        k.vol.why = why.empty() ? "the composite's volumes are not both bound" : why;
    }
}

/// The fill pass (k.mu held; outside a render pass; the counters' slot cleared): the volumes' densities into the store's cells that the frustum holds
void volume_fill(VkCommandBuffer cmd, State& k, const View& v, uint64_t now, uint32_t slot, VkImageView depth) {
    k.vol.ran = false;
    if (k.live.volume <= 0) return;
    // (a refusal is said once each time its reason changes: a fill that does not run says why, never in silence)
    const auto refuse = [&](const std::string& why) {
        if (k.vol.refused != why) k.vol.refused = why, logf("vk: rt path: the fog volume's store was not filled: %s", why.c_str());
    };
    if (!k.vol.known) return refuse("the composite's block or its two volumes were not read: " + k.vol.why);
    if (k.vol.frame != now) return refuse("the composite did not draw in this frame before the pass (its draw was noted in frame " + std::to_string(k.vol.frame) + ", this is " + std::to_string(now) + ")");
    std::string made;
    if (!volume_make(cmd, k, made)) return refuse("the store's pieces could not be made: " + made);
    if (k.vol.eye_frame + 1 == now) {
        const float dx = v.eye[0] - k.vol.eye_last[0], dy = v.eye[1] - k.vol.eye_last[1], dz = v.eye[2] - k.vol.eye_last[2];
        if (dx * dx + dy * dy + dz * dz > 50.0f * 50.0f) k.vol.clear_next = true, k.vol.cleared_jump++;   // (a teleport: the loading screen's other place)
    } else if (k.vol.eye_frame != 0) {
        // (frames with no fog composite (a pause, a menu, a door's cut) are no change of place: the camera's jump and a new pair of volumes say that; only a very long gap clears, the 13 clears of the temple's look were these gaps)
        const float dx = v.eye[0] - k.vol.eye_last[0], dy = v.eye[1] - k.vol.eye_last[1], dz = v.eye[2] - k.vol.eye_last[2];
        if (now > k.vol.eye_frame + 1800 || dx * dx + dy * dy + dz * dz > 50.0f * 50.0f) k.vol.clear_next = true, (dx * dx + dy * dy + dz * dz > 50.0f * 50.0f ? k.vol.cleared_jump : k.vol.cleared_gap)++;
    }
    k.vol.eye_last[0] = v.eye[0], k.vol.eye_last[1] = v.eye[1], k.vol.eye_last[2] = v.eye[2], k.vol.eye_frame = now;
    VkFormat f0 = VK_FORMAT_UNDEFINED, f1 = VK_FORMAT_UNDEFINED;
    const VkImageView tau = texture_view(k.vol.tau, &k.vol.nt[0], k.vol.has_view[0] ? &k.vol.nv[0] : nullptr, VK_IMAGE_VIEW_TYPE_3D, ViewUse::Sample, &f0);
    const VkImageView ins = texture_view(k.vol.ins, &k.vol.nt[1], k.vol.has_view[1] ? &k.vol.nv[1] : nullptr, VK_IMAGE_VIEW_TYPE_3D, ViewUse::Sample, &f1);
    if (!tau || !ins) {
        k.vol.why = "a volume's 3D view was not made";
        return refuse(std::string("a volume's 3D view was not made (optical depth ") + (tau ? "ok" : "none") + ", in-scatter " + (ins ? "ok" : "none") + "; texture types " + (k.vol.tau->type == VK_IMAGE_TYPE_3D ? "3D" : "not 3D") + ", " + (k.vol.ins->type == VK_IMAGE_TYPE_3D ? "3D" : "not 3D") + ")");
    }
    if (k.vol.tau->type != VK_IMAGE_TYPE_3D || k.vol.ins->type != VK_IMAGE_TYPE_3D) return refuse("the textures c2+0x28 and c2+0x20 are not 3D images (see the `fog composite texture` lines): " + std::string(k.vol.tau->type == VK_IMAGE_TYPE_3D ? "3D" : "2D") + " and " + (k.vol.ins->type == VK_IMAGE_TYPE_3D ? "3D" : "2D"));
    struct Fill {
        float view_proj[16], view[16], eye[4], slice[4], uvs[4], mix[4];
    } fill{};
    std::memcpy(fill.view_proj, v.view_proj, sizeof fill.view_proj), std::memcpy(fill.view, v.view_mat, sizeof fill.view);
    for (int i = 0; i < 3; i++) fill.eye[i] = v.eye[i];
    fill.slice[0] = k.vol.c4[0], fill.slice[1] = k.vol.c4[1], fill.slice[2] = k.vol.c4[2], fill.slice[3] = k.vol.c4[5];
    fill.uvs[0] = k.vol.c4[3], fill.uvs[1] = k.vol.c4[4], fill.uvs[2] = k.live.vol_cell, fill.uvs[3] = k.vol.clear_next ? 1.0f : 0.0f;
    fill.mix[0] = 0.3f, fill.mix[1] = 1.0f, fill.mix[2] = k.live.vol_store ? 1.0f : 0.0f, fill.mix[3] = k.live.vol_cal ? 1.0f : 0.0f;
    if (!k.live.vol_store) fill.uvs[3] = 1.0f;   // (volstore=0: nothing is kept: every cell starts empty each frame, the frustum's cells alone)
    const uint64_t at = (now % kFrameSlots) * 512;
    std::memcpy(k.vol_ubo_at + at, &fill, sizeof fill);
    if (k.vol.clear_next) k.vol.cleared++;
    k.vol.clear_next = false;
    full_barrier(cmd, "barrier (rt path: the fog volumes, before the store's fill)");
    Writes w;
    w.sampled(k.linear, tau);
    w.sampled(k.linear, ins);
    w.stored(k.vol_store.view);
    w.stored(k.vol_owner.view);
    w.storage_buffer(k.counters, static_cast<VkDeviceSize>(slot) * kCountersBytes, kCountersBytes);
    w.uniform_buffer(k.vol_ubo, at, 256);
    w.storage_buffer(k.vol_cal, 0, 256);
    if (w.overflow) return refuse("the fill pass's writes overflow");
    k.vol.refused.clear();
    {
        GprofSpan timed(cmd, "rt path: the fog volume's store");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.vol_fill.pipeline);
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.vol_fill.layout, 0, w.n, w.w);
        vkCmdDispatch(cmd, 16, 16, 48);
    }
    full_barrier(cmd, "barrier (rt path: the fog volume's store, before the check)");
    if (depth) vkCmdFillBuffer(cmd, k.vol_cal, 0, 128, 0), full_barrier(cmd, "barrier (rt path: the calibration's sums cleared, before the check)");   // (words 0 .. 31 are the frame's sums; the state from word 32 stays)
    if (depth) {   // (the calibration check against the composite, on 4096 pixels: what the eye's own segment gathers through the store against what the composite adds there; counters, the status line says the ratio)
        struct Check {
            float inv_view_proj[16], view[16], eye[4], slice[4], uvs[4], info[4];
        } check{};
        std::memcpy(check.inv_view_proj, v.inv_view_proj, sizeof check.inv_view_proj), std::memcpy(check.view, v.view_mat, sizeof check.view);
        for (int i = 0; i < 3; i++) check.eye[i] = v.eye[i];
        check.slice[0] = k.vol.c4[0], check.slice[1] = k.vol.c4[1], check.slice[2] = k.vol.c4[2], check.slice[3] = k.vol.c4[5];
        check.uvs[0] = k.vol.c4[3], check.uvs[1] = k.vol.c4[4], check.uvs[2] = k.live.vol_cell, check.uvs[3] = static_cast<float>(now % 100000);
        check.info[0] = static_cast<float>(k.live.vol_steps), check.info[1] = 32.0f;
        std::memcpy(k.vol_ubo_at + at + 256, &check, sizeof check);
        Writes cw;
        cw.sampled(k.linear, tau);
        cw.sampled(k.linear, ins);
        cw.sampled(k.point, k.vol_store.view);
        cw.sampled(k.point, depth);
        cw.storage_buffer(k.counters, static_cast<VkDeviceSize>(slot) * kCountersBytes, kCountersBytes);
        cw.uniform_buffer(k.vol_ubo, at + 256, 256);
        cw.storage_buffer(k.vol_cal, 0, 256);
        if (!cw.overflow) {
            GprofSpan timed(cmd, "rt path: the fog volume's check");
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.vol_check.pipeline);
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.vol_check.layout, 0, cw.n, cw.w);
            vkCmdDispatch(cmd, 64, 1, 1);
            full_barrier(cmd, "barrier (rt path: the calibration's sums, before its resolve)");
            Writes rw;
            rw.storage_buffer(k.vol_cal, 0, 256);
            if (!rw.overflow) {   // (the sums into the state: the factor the next fill applies, whether it is trusted; the same arithmetic as rt_volume_math.h cal_update)
                const uint32_t on = k.live.vol_cal ? 1u : 0u;
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.vol_cal_pipe.pipeline);
                vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.vol_cal_pipe.layout, 0, rw.n, rw.w);
                vkCmdPushConstants(cmd, k.vol_cal_pipe.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof on, &on);
                vkCmdDispatch(cmd, 1, 1, 1);
            }
        }
    }
    full_barrier(cmd, "barrier (rt path: the fog volume's store, before the pass)");
    k.vol.ran = true;
    k.vol.fills++;
}

/// What a factor looks like, for the status line: a power of two, a constant of the arithmetic (pi, ln 2), or nothing in particular
std::string unit_looks_like(double f) {
    if (!(f > 0.0)) return "nothing";
    const double pi = 3.14159265358979, l2 = std::log2(f);
    const struct { double v; const char* name; } named[] = {{pi, "pi"}, {1.0 / pi, "1/pi"}, {2.0 * pi, "2 pi"}, {4.0 * pi, "4 pi"}, {0.69314718, "ln 2"}, {1.44269504, "1/ln 2"}, {0.5 * pi, "pi/2"}};
    for (const auto& n : named)
        if (std::fabs(f / n.v - 1.0) < 0.06) return std::string("close to ") + n.name;
    if (std::fabs(l2 - std::round(l2)) < 0.09) return "a power of two (2^" + std::to_string(static_cast<int>(std::lround(l2))) + ")";
    return "no constant of the arithmetic (not a power of two, pi or ln 2)";
}

/// The volume's status lines (the counters of the sampled frame): what the composite's block and textures are, the store, and where the gathered light came from
std::vector<std::string> volume_lines(State& k, const pol::Counts& c) {
    std::vector<std::string> out;
    char buf[1100];
    const State::Volume& vo = k.vol;
    if (vo.known) {
        std::snprintf(buf, sizeof buf,
                      "vk: rt path: the fog volume (volume=%d, steps %d, gain %.2f, store %s, finest cell %.2f m): the composite's block reads near %.4g far %.4g exponent %.4g, u scale %.4g v scale %.4g slice scale %.4g; the optical depth is texture #%u %ux%ux%u (%u layers, %s, format %d), the in-scatter #%u %ux%ux%u (%u layers, %s, format %d); store fills %llu, cleared %llu times (%llu camera jumps over 50 m, %llu gaps of over 1800 frames, %llu new pairs of volumes)",
                      k.live.volume, k.live.vol_steps, static_cast<double>(k.live.vol_gain), k.live.vol_store ? "on" : "off", static_cast<double>(k.live.vol_cell), static_cast<double>(vo.c4[0]), static_cast<double>(vo.c4[1]),
                      static_cast<double>(vo.c4[2]), static_cast<double>(vo.c4[3]), static_cast<double>(vo.c4[4]), static_cast<double>(vo.c4[5]), vo.tau->id, vo.tau->width, vo.tau->height, vo.tau->depth, vo.tau->layers, vo.tau->type == VK_IMAGE_TYPE_3D ? "3D" : "2D", static_cast<int>(vo.tau->format),
                      vo.ins->id, vo.ins->width, vo.ins->height, vo.ins->depth, vo.ins->layers, vo.ins->type == VK_IMAGE_TYPE_3D ? "3D" : "2D", static_cast<int>(vo.ins->format), static_cast<unsigned long long>(vo.fills), static_cast<unsigned long long>(vo.cleared), static_cast<unsigned long long>(vo.cleared_jump), static_cast<unsigned long long>(vo.cleared_gap), static_cast<unsigned long long>(vo.cleared_ids));
        if (!vo.refused.empty()) std::strncat(buf, (std::string("; NOT FILLED: ") + vo.refused).c_str(), sizeof buf - std::strlen(buf) - 1);
    } else {
        std::snprintf(buf, sizeof buf, "vk: rt path: the fog volume (volume=%d): not read: %s", k.live.volume, vo.why.c_str());
    }
    out.push_back(buf);
    if (k.live.volume > 0) {
        const uint64_t steps = static_cast<uint64_t>(c.w[pol::kCntVolume + 1]) + c.w[pol::kCntVolume + 2] + c.w[pol::kCntVolume + 3];
        const double lf = c.w[pol::kCntVolume + 4] / 1024.0, ls = c.w[pol::kCntVolume + 5] / 1024.0, lt = std::max(lf + ls, 1e-9);
        std::snprintf(buf, sizeof buf,
                      "vk: rt path: the fog volume's store on the sampled frame: %u cells from this frame's frustum, %u kept from earlier frames, %u cells changed hands, %u of those empty; %u rays marched (%llu steps: %.1f %% in cells of this frame's froxels, %.1f %% in cells kept from before, %.1f %% outside the store); the light gathered: %.1f %% from the froxels, %.1f %% from the store, %.1f %% from outside it (it holds none); %u shadow rays attenuated (volume=2), their mean transmittance %.3f",
                      c.w[pol::kCntVolFill], c.w[pol::kCntVolFill + 1], c.w[pol::kCntVolFill + 2], c.w[pol::kCntVolFill + 3], c.w[pol::kCntVolume], static_cast<unsigned long long>(steps),
                      steps ? 100.0 * c.w[pol::kCntVolume + 1] / static_cast<double>(steps) : 0.0, steps ? 100.0 * c.w[pol::kCntVolume + 2] / static_cast<double>(steps) : 0.0, steps ? 100.0 * c.w[pol::kCntVolume + 3] / static_cast<double>(steps) : 0.0,
                      100.0 * lf / lt, 100.0 * ls / lt, 0.0, c.w[pol::kCntVolume + 6], c.w[pol::kCntVolume + 6] ? c.w[pol::kCntVolume + 7] / 1024.0 / c.w[pol::kCntVolume + 6] : 0.0);
        out.push_back(buf);
        // (the calibration check: the eye's own segment through the store against what the composite adds, on the pixels where it adds something)
        const double n = c.w[pol::kCntVolCheck];
        if (n > 0) {
            const double sum_i = c.w[pol::kCntVolCheck + 1] / 4096.0, sum_live = c.w[pol::kCntVolCheck + 2] / 4096.0, sum_dense = c.w[pol::kCntVolCheck + 3] / 4096.0;
            const double mean_r = c.w[pol::kCntVolCheck + 4] / 1024.0 / n, mean_r2 = c.w[pol::kCntVolCheck + 5] / 256.0 / n, spread = std::sqrt(std::max(mean_r2 - mean_r * mean_r, 0.0));
            std::snprintf(buf, sizeof buf,
                          "vk: rt path: the fog volume's calibration against the composite, %u pixels where it adds light (mean %.4f): the eye's own segment marched through the store gathers %.3f of what the composite adds (%d steps: %.3f), per pixel %.3f +- %.3f; its transmittance is %.3f of the composite's (reads 1 where the conversion is right: a factor is a unit)",
                          c.w[pol::kCntVolCheck], sum_i / n, sum_i > 0 ? sum_dense / sum_i : 0.0, k.live.vol_steps, sum_i > 0 ? sum_live / sum_i : 0.0, mean_r, spread,
                          c.w[pol::kCntVolCheck + 6] > 0 ? static_cast<double>(c.w[pol::kCntVolCheck + 7]) / c.w[pol::kCntVolCheck + 6] : 0.0);
            out.push_back(buf);
        } else {
            out.push_back("vk: rt path: the fog volume's calibration: no pixel of the sampled frame where the composite adds light and the store holds the segment (the check is told when there is one)");
        }
        // (the unit: the calibration's state, read from its buffer: what the store reads against the composite with no factor, by depth and in spread, and what it does about it)
        if (k.vol_cal_at && k.vol_cal_at[34] != 0u) {
            const auto fl = [&](uint32_t i) { const uint32_t u = k.vol_cal_at[i]; float x; std::memcpy(&x, &u, sizeof x); return static_cast<double>(x); };
            const double f = fl(32), raw = fl(36), spread = fl(37), trend = fl(41);
            const bool trusted = k.vol_cal_at[33] != 0u, bounded = k.vol_cal_at[35] != 0u;
            char why[420];
            if (trusted) std::snprintf(why, sizeof why, "the ratio is tight and the same at every depth, so it is a UNIT: the factor %.3f looks like %s", f, unit_looks_like(f).c_str());
            else std::snprintf(why, sizeof why, "NOT TRUSTED, volcal applies nothing: %s%s%s: the conversion is wrong in its form, not in its unit; read the ratios, do not scale by them",
                               spread > mkwvk::rt_volume::kCalMaxSpread ? "the ratio differs from pixel to pixel (spread over 0.5)" : "", spread > mkwvk::rt_volume::kCalMaxSpread && trend > mkwvk::rt_volume::kCalMaxTrend ? " and " : "", trend > mkwvk::rt_volume::kCalMaxTrend ? "the ratio changes with depth (bands differ by over 1.3)" : "");
            std::snprintf(buf, sizeof buf,
                          "vk: rt path: the fog volume's unit (volcal=%d, %u pixels, the eye at %.1f %.1f %.1f): the store reads %.4f of the composite's in-scatter with no factor (depth bands under 6 m %.3f, 6 to 20 m %.3f, over 20 m %.3f; trend %.2f, per-pixel spread %.2f); the factor to scale by is %.3f%s, %s; %s",
                          k.live.vol_cal ? 1 : 0, k.vol_cal_at[42], static_cast<double>(k.vol.eye_last[0]), static_cast<double>(k.vol.eye_last[1]), static_cast<double>(k.vol.eye_last[2]), raw, fl(38), fl(39), fl(40), trend, spread, f,
                          bounded ? " (HELD AT ITS BOUND of 1/256 .. 256: the store is further off than a unit)" : "", k.live.vol_cal ? (trusted ? "applied to the in-scatter by the fill" : "not applied") : "volcal is off: not applied", why);
            out.push_back(buf);
        } else {
            out.push_back("vk: rt path: the fog volume's unit: not measured yet (fewer than 64 pixels where the composite adds light so far)");
        }
    }
    return out;
}

bool make_once(VkCommandBuffer cmd, State& k) {
    if (k.tried) return k.ready;
    k.tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return logf("vk: rt path: no push descriptors: off"), false;
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev.device, &si, nullptr, &k.point) != VK_SUCCESS) return false;
    si.magFilter = si.minFilter = VK_FILTER_LINEAR, si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR, si.maxLod = VK_LOD_CLAMP_NONE;
    if (vkCreateSampler(dev.device, &si, nullptr, &k.linear) != VK_SUCCESS) return false;
    void* at = nullptr;
    if (!create_buffer(static_cast<uint64_t>(pol::kSlots) * kCountersBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, k.counters, k.counters_memory, &at) || !at) return false;
    k.counters_at = static_cast<uint8_t*>(at);
    std::memset(k.counters_at, 0, static_cast<size_t>(pol::kSlots) * kCountersBytes);
    at = nullptr;
    // (the calibration's 16 floats, then the measured emission's sums and means for the 4096 material slots: 8192 slots' worth of four words, rt_pt_slots.comp)
    if (!create_buffer(kCalibBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, k.calib, k.calib_memory, &at) || !at) return false;
    k.calib_at = static_cast<float*>(at);
    std::memset(k.calib_at, 0, kCalibBytes);
    at = nullptr;
    if (!create_buffer(static_cast<uint64_t>(kFrameSlots) * 2 * kFrameBytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, k.frames, k.frames_memory, &at) || !at) return false;
    k.frames_at = static_cast<uint8_t*>(at);
    std::memset(k.frames_at, 0, static_cast<size_t>(kFrameSlots) * 2 * kFrameBytes);
    at = nullptr;
    if (create_buffer(kDummyBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, k.dummy, k.dummy_memory, &at) && at) std::memset(at, 0, kDummyBytes);
    else return logf("vk: rt path: the stand-in buffer was not made"), false;
    if (!make_pipes(k)) return false;
    if (!make_image(cmd, k.dummy_cube, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 6, true)) return logf("vk: rt path: the stand-in cube was not made"), false;
    k.dummy_cube_view = k.dummy_cube.view;
    if (!make_image3d(cmd, k.vol_dummy, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 1, 8)) return logf("vk: rt path: the fog volume's stand-in was not made"), false;   // (ours: the store's stand-in, bound whatever the volume says)
    logf("vk: rt path: on (RX_VK_RT bit 64), mode %s: the guides' coverage by pixel, the calibration of the game's light values, the fog's place and the environment cube are measured (every frame for the first %d frames the pass runs, "
         "then every %u: `vk: rt path:`); %s",
         pol::mode_name(k.live.mode), k.live.log_frames, 600u,
         k.live.mode == pol::Mode::kSun ? "the picture: the sun and the sky on the covered pixels, accumulated while the camera stands" : "no picture (probe)");
    return k.ready = true;
}

bool make_sized(VkCommandBuffer cmd, State& k, uint32_t width, uint32_t height) {
    if (k.width == width && k.height == height && k.accum.image) return true;
    let_go(k, k.accum);
    k.width = k.height = 0;
    if (!make_image(cmd, k.accum, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<uint32_t>(pol::kPlanes) * width, height, 1, false)) {
        let_go(k, k.accum);
        return logf("vk: rt path: the accumulation image was not made (%ux%u)", width, height), false;
    }
    let_go(k, k.sunh);
    if (!make_image(cmd, k.sunh, VK_FORMAT_R16G16B16A16_SFLOAT, width, height, static_cast<uint32_t>(pol::kHistLayers), false)) return let_go(k, k.accum), let_go(k, k.sunh), logf("vk: rt path: the sun's history image was not made (%ux%u)", width, height), false;
    let_go(k, k.hist), let_go(k, k.mom), let_go(k, k.filt);   // (a size of their own: made again when the denoiser is next wanted)
    let_go(k, k.before), let_go(k, k.after), let_go(k, k.before_guide);   // (the late layers' images: made again at the first late draw)
    k.dn_failed = false;
    k.width = width, k.height = height, k.need_clear = true;
    logf("vk: rt path: the accumulation image for a scene of %ux%u (RGBA32F, five planes wide: the running mean and the frames it holds, the surface it holds, the restart flags, this frame's diffuse and specular signals)", width, height);
    return true;
}

/// The denoiser's images (D1), for the scene's size, made when it is first wanted at a size and not before: 183 MB at 1707 x 960 that a run with denoise=0 never takes (k.mu held). A failure is said and not tried again
/// at that size
bool make_denoiser_images(VkCommandBuffer cmd, State& k) {
    if (k.hist.image && k.mom.image && k.filt.image) return true;
    if (k.dn_failed) return false;
    let_go(k, k.hist), let_go(k, k.mom), let_go(k, k.filt);
    if (!make_image(cmd, k.hist, VK_FORMAT_R32G32B32A32_SFLOAT, k.width, k.height, 4, false) || !make_image(cmd, k.mom, VK_FORMAT_R16G16B16A16_SFLOAT, k.width, k.height, 2, false) ||
        !make_image(cmd, k.filt, VK_FORMAT_R16G16B16A16_SFLOAT, k.width, k.height, 4, false)) {
        let_go(k, k.hist), let_go(k, k.mom), let_go(k, k.filt);
        k.dn_failed = true;
        logf("vk: rt path: the denoiser's images were not made (%ux%u): the mode shows its picture only while the camera stands", k.width, k.height);
        return false;
    }
    logf("vk: rt path: the denoiser's images for a scene of %ux%u: the history (RGBA32F, 4 layers), the moments (RGBA16F, 2), the filter's signals (RGBA16F, 4): %.0f MB", k.width, k.height,
         static_cast<double>(k.hist.bytes + k.mom.bytes + k.filt.bytes) / 1048576.0);
    return true;
}

/// RX_VK_RT_PT_CTL's words (rt_pt_policy.h Live), once a frame: the file is read only when its text changed
void read_ctl(State& k) {
    static const char* const path = getenv("RX_VK_RT_PT_CTL");
    if (!path || !*path) return;
    char text[256]{};
    FILE* f = fopen(path, "rb");
    if (!f) return;
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    if (k.ctl_last == std::string(text, n)) return;
    k.ctl_last.assign(text, n);
    static const char* const gaps = " \r\n\t";
    bool any = false;
    const pol::AlphaMode was_bounce = k.live.bounce_alpha, was_spec = k.live.spec_alpha;
    const int was_flat = k.live.flat_from;
    const float was_cut = k.live.light_cut, was_floor = k.live.light_floor;
    const bool was_late = k.live.late_keep;
    const bool was_emission = k.live.emission, was_lights = k.live.lights, was_esample = k.live.emit_sample, was_tint = k.live.emis_tint;
    const int was_ecands = k.live.emit_cands;
    const bool was_ptwin = k.live.pane_twin, was_eguide = k.live.emit_guide;
    const float was_ecut = k.live.emit_cut, was_egain2 = k.live.emit_gain;
    const bool was_efull = k.live.emit_full;
    const int was_eacc = k.live.emit_acc, was_ehl = k.live.emit_hl, was_ereuse = k.live.emit_reuse;
    const bool was_matocc = k.live.mat_occ;
    const bool was_hbil = k.live.hist_bilinear, was_eanim = k.live.emit_anim;
    const float was_eclamp = k.live.emis_clamp, was_egain = k.live.emis_gain, was_epattern = k.live.emis_pattern;
    const int was_lsurf = k.live.late_surface;
    const bool was_lguide = k.live.late_guide;
    const int was_sun_alpha = k.live.sun_alpha, was_sun_cards = k.live.sun_cards;
    for (char* w = strtok(text, gaps); w; w = strtok(nullptr, gaps)) any |= pol::live_word(k.live, w) || pd::word(k.dn, w) || nrd::word(w);
    if (k.live.late_probe > 0) k.late_left = k.live.late_probe, k.live.late_probe = 0;   // (lateprobe=<frames>: the probe logs the next frames)
    if (k.live.bounce_alpha != was_bounce || k.live.spec_alpha != was_spec || k.live.flat_from != was_flat || k.live.light_cut != was_cut || k.live.light_floor != was_floor || k.live.late_keep != was_late || k.live.late_surface != was_lsurf || k.live.late_guide != was_lguide || k.live.sun_alpha != was_sun_alpha || k.live.sun_cards != was_sun_cards || k.live.emission != was_emission || k.live.lights != was_lights || k.live.emis_clamp != was_eclamp ||
        k.live.emis_gain != was_egain || k.live.emis_pattern != was_epattern || k.live.emit_sample != was_esample || k.live.pane_twin != was_ptwin || k.live.emit_guide != was_eguide || k.live.emit_cands != was_ecands || k.live.emit_cut != was_ecut || k.live.emit_gain != was_egain2 || k.live.emit_full != was_efull || k.live.emit_acc != was_eacc || k.live.emit_hl != was_ehl || k.live.emit_reuse != was_ereuse || k.live.hist_bilinear != was_hbil || k.live.mat_occ != was_matocc || k.live.emit_anim != was_eanim || k.live.emis_tint != was_tint)
        k.live.reset = true;   // (the cost levers change the picture: the accumulation starts again)
    if (any)
        logf("vk: rt path: switches now: %s, view %d, sun gain %.3f, sky gain %.3f, factor %.4g (0: measured; the factor's quantile %.2f), sky level %.1f, cone %.3f degrees, cap %d, settle %d, log %d",
             pol::mode_name(k.live.mode), static_cast<int>(k.live.view), static_cast<double>(k.live.sun), static_cast<double>(k.live.sky), static_cast<double>(k.live.factor), static_cast<double>(k.live.calpct),
             static_cast<double>(k.live.sky_level), static_cast<double>(k.live.cone_deg), k.live.cap, k.live.settle, k.live.log_frames);
}

/// The frame's camera as the mode keeps it
pol::Camera camera_of(const View& v, const Light& l) {
    pol::Camera c;
    std::memcpy(c.view, v.view_mat, sizeof c.view);
    for (int i = 0; i < 3; i++) c.eye[i] = v.eye[i], c.sun[i] = v.sun[i], c.sun_colour[i] = l.sun[i];
    c.scale[0] = v.proj[0], c.scale[1] = v.proj[5];
    c.width = v.width, c.height = v.height;
    return c;
}

/// This frame's slot of the counters is cleared (k.mu held; outside a pass)
void clear_slot(VkCommandBuffer cmd, State& k, uint32_t slot) {
    vkCmdFillBuffer(cmd, k.counters, static_cast<VkDeviceSize>(slot) * kCountersBytes, kCountersBytes, 0);
}

/// The scene's colour's luminance over the opaque world into words `at` and `at + 1` of the slot (k.mu held)
void luma_pass(VkCommandBuffer cmd, State& k, VkImageView scene, VkImageView depth, uint32_t slot, uint32_t at, const char* label) {
    Writes w;
    w.stored(scene);
    w.sampled(k.point, depth);
    w.storage_buffer(k.counters, static_cast<VkDeviceSize>(slot) * kCountersBytes, kCountersBytes);
    const struct {
        int32_t size[2];
        uint32_t at, pad;
    } pc{{static_cast<int32_t>(k.width), static_cast<int32_t>(k.height)}, at, 0};
    GprofSpan timed(cmd, label);
    run(cmd, k.luma, w, k.width, k.height, &pc, sizeof pc);
}

/// Whether this frame's counters are made and logged: every frame for the first log_frames frames the pass runs, then every 600
bool sampled_frame(const State& k, uint64_t now) { return k.frames_run < static_cast<uint64_t>(k.live.log_frames) || now % 600 == 0; }

/// A slot written kReadBehind frames ago is read and logged (k.mu held)
void read_log(State& k, uint64_t now) {
    if (!k.counters_at) return;
    const uint32_t slot = static_cast<uint32_t>((now + pol::kSlots - pol::kReadBehind) % pol::kSlots);
    if (!k.written[slot] || now - k.written[slot] != pol::kReadBehind) return;
    invalidate_mapped(k.counters_memory, static_cast<uint64_t>(pol::kSlots) * kCountersBytes);
    pol::Counts c;
    std::memcpy(c.w, k.counters_at + static_cast<size_t>(slot) * kCountersBytes, sizeof c.w);
    {   // (ours: the picture's level and the daylight a window passes: the emissive cell lists' cut and a window's weight follow them)
        const auto luma = [](const float* v) { return 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2]; };
        emitters::note_picture(static_cast<float>(pol::mean_luma(c, pol::kCntGameLuma, pol::kCntGameN)), luma(k.light.sun) * k.live.sun, luma(k.light.sky));
    }
    emitters::note_stand_in_pixels(c.w[pol::kCntLightGave]);   // (ours: pixels a light that is no emissive-list entry gave light to: the census's total, which must read 0)
    pol::Snapshot s;
    s.frame = k.written[slot], s.frames_run = k.frames_run, s.mode = k.live.mode, s.width = k.width, s.height = k.height;
    s.sun_known = k.light.known && k.sun_dir_known;
    for (int i = 0; i < 3; i++) s.sun_colour[i] = k.light.sun[i], s.ambient[i] = k.light.sky[i], s.ground[i] = k.light.ground[i];
    s.ambient_scale = k.light.ambient_scale, s.lights = k.live.lights, s.cands = k.live.cands, s.game_lamps = k.game_lamps, s.grid_lights = k.grid_lights, s.di_aside = k.di_aside, s.grid = k.lights_grid, s.list = k.lights_list;
    s.imgs_made = k.imgs_made, s.imgs_freed = k.imgs_freed, s.imgs_pending = static_cast<uint32_t>(k.dead.size()), s.bytes_live = k.bytes_live, s.bytes_pending = k.bytes_pending;
    {   // (the plug-in's images are the mode's too: counted in the same line)
        const nrd::Stats n = nrd::stats();
        s.imgs_made += n.made, s.imgs_freed += n.freed, s.imgs_pending += n.pending, s.bytes_live += n.bytes_live, s.bytes_pending += n.bytes_pending;
        s.nrd = nrd::status_text();
    }
    {
        const bindless::Stats b = bindless::stats();
        s.bl_capacity = bindless::capacity(), s.bl_used = b.used, s.bl_given = b.given, s.bl_expired = b.expired, s.bl_full = b.full, s.bl_refused = b.refused, s.bl_stale = b.stale;
    }
    s.drift_angle = k.drift.angle, s.drift_colour = k.drift.colour, s.memory_cap = k.memory_cap, s.capped_frames = k.capped_frames, s.light_cuts = k.light_cuts, s.sun_drifts = k.sun_drifts, s.camera_moved = k.camera_moved, s.denoise = k.dn_in_use, s.dn_passes = k.dn.passes, s.movers = k.live.movers, s.spec = k.live.spec && k.bounce_used, s.depth = k.bounce_used ? pol::depth_of(k.live.depth, opts.rt_pt_depth) : 1, s.sun_split = k.split_last, s.scale_wanted = pol::scale_of(k.live.ptscale, opts.rt_pt_scale), s.scale = k.scale_in_use, s.scaled_w = pol::scaled_extent(k.width, k.scale_in_use), s.scaled_h = pol::scaled_extent(k.height, k.scale_in_use), s.sample_off[0] = k.sample_at[0], s.sample_off[1] = k.sample_at[1], s.ptjitter = k.live.ptjitter, s.sunacc = k.live.sunacc, s.emis_measure = k.live.emis_measure, s.emission = k.live.emission, s.emis_clamp = k.live.emis_clamp, s.late_surface = k.live.late_surface, s.late_surface_pixels = c.w[pol::kCntLateSurface], s.late_writing_pixels = c.w[pol::kCntLateWriting], s.surface_programs = guides::surface_programs(), s.emit_full = k.live.emit_full && k.live.emit_sample && k.live.emission, s.emit_acc = k.live.emit_acc, s.emit_reuse = k.live.emit_reuse, s.hist_bilinear = k.live.hist_bilinear, s.mat_occ = k.live.mat_occ, s.emit_anim = k.live.emit_anim, s.emit_hl = k.live.emit_hl, s.glow_strength = k.live.emit_gain > 0.0f ? k.live.emit_gain : pol::glow_strength(opts.rt_pt_glow), s.emis_tint = k.live.emis_tint, s.emit_sample = k.live.emit_sample && k.live.emission, s.emit_cands = k.live.emit_cands, s.emit_guide = k.live.emit_guide, s.sun_pass = emitters::sun_pass_on(), s.sun_alpha = k.live.sun_alpha, s.sun_cards = k.live.sun_cards, s.sun_exact = k.sun_exact, s.late_copy = k.live.late_copy, s.water_report = rt::water_report(), s.guide_sets = rt::guides_sets_made(), s.layer_real = rt::guides_layer_real(), s.unguided_report = unguided_report(), s.late_recopies = k.late_recopy_total, s.late_guide = k.live.late_guide, s.late_copies = k.late_copies, s.late_dirty = k.late_dirty_frames, s.late_keep = k.live.late_keep, s.probe_x = k.probe_at[slot][0], s.probe_y = k.probe_at[slot][1], s.lights_cut_share = k.live.light_cut, s.lights_floor_share = k.live.light_floor, s.panes_point = emitters::panes_point(), s.bounce_alpha = k.live.bounce_alpha, s.spec_alpha = k.live.spec_alpha, s.flat_from = k.live.flat_from, s.bounce = k.bounce_used, s.hit_pipe = k.hit_in_use, s.hit_why = k.hit_why;
    s.decode[0] = k.light.decode[0], s.decode[1] = k.light.decode[1];
    s.cube = k.light.cube_frame != 0 && k.light.cube_frame + 2 >= now;
    s.cube_why = k.cube_why;
    if (k.calib_at) invalidate_mapped(k.calib_memory, 64);
    s.factor_knob = k.live.factor > 0.0f;
    s.factor_used = s.factor_knob ? k.live.factor : (k.calib_at && k.calib_at[0] > 0.0f ? k.calib_at[0] : 1.0f);
    s.accumulated = k.acc_frames, s.cap = static_cast<uint32_t>(k.live.cap), s.held = k.held;
    std::memcpy(s.resets, k.resets, sizeof s.resets);
    if (s.probe_x >= 0.0f && (c.w[pol::kCntProbeEye] & 2u) != 0u) {   // (what the eye's ray met at the probe's pixel: the instance's number in the top level, what the scene made it from)
        s.eye_hit = true, s.eye_instance = c.w[pol::kCntProbeEye + 1], s.eye_slot = c.w[pol::kCntProbeEye] >> 8;
        std::memcpy(&s.eye_distance, &c.w[pol::kCntProbeEye + 2], sizeof s.eye_distance);
        rt::SceneInstance si;
        if (rt::describe_scene_instance(s.eye_instance, &si)) s.eye_known = true, s.eye_program = si.program, s.eye_geometry = si.geometry, s.eye_mask = si.mask, s.eye_triangles = si.triangles, s.eye_kind = si.kind;
    }
    if (s.probe_x >= 0.0f && s.eye_hit) s.eye_sources = rt::describe_scene_instance_sources(s.eye_instance);   // (the casters' census's account: the source, the remembered age, the object block, the camera instances sharing the block or the matrix)
    if (s.probe_x >= 0.0f && (c.w[pol::kCntProbeSun] & 256u) != 0u) {   // (the sun's ray from the probe's surface point: the instances it meets in order, with the shadow rays' mask and without the casters' bit 0x80)
        const uint32_t mask = k.live.sun_cards == 1 ? 0x8fu : k.live.sun_cards == 2 ? 0x97u : rt::temple::ray_mask(0x9f);   // (ours, not #727's: the mask the probe's first list really used, inside a building with shell=1: 0x17)
        for (uint32_t list = 0; list < 2; list++) {
            const uint32_t* w = &c.w[pol::kCntProbeSun + list * pol::kCntProbeSunWords];
            const uint32_t n = std::min<uint32_t>(w[0] & 255u, 5u);
            char head[160];
            std::snprintf(head, sizeof head, "\nvk: rt path: probe pixel's sun ray, %s (mask %#x): %u different instances met in order of their first hit, five at most (cut-outs as whole triangles here; each once with how often the ray met it, 24 hits looked at)%s", list == 0 ? "with the shadow rays' mask" : "without the casters' bit 0x80", list == 0 ? mask : mask & ~0x80u, n, n ? ":" : ": none, the ray reaches the sky");
            s.sun_lines += head;
            for (uint32_t i = 0; i < n; i++) {
                float t = 0.0f;
                std::memcpy(&t, &w[2 + i * 2], sizeof t);
                rt::SceneInstance si;
                const uint32_t id = w[1 + i * 2] & 0xffffffu, met = w[1 + i * 2] >> 24;   // (the instance's number, and how often the ray met it: each is listed once)
                char one[320];
                if (rt::describe_scene_instance(id, &si))
                    std::snprintf(one, sizeof one, " [#%u x%u, first at %.2f m, mask %#x, program %016llx, geometry %016llx, %u triangles, %s]", id, met, static_cast<double>(t), si.mask, static_cast<unsigned long long>(si.program), static_cast<unsigned long long>(si.geometry), si.triangles, rt::describe_scene_instance_sources(id, true).c_str());
                else
                    std::snprintf(one, sizeof one, " [#%u x%u, first at %.2f m, not known to the scene yet]", id, met, static_cast<double>(t));
                s.sun_lines += one;
            }
            {   // (the sun's own ray with this list's classes, as the pass tests it (the cut-outs' baked bits, holes passed): the one instance that stops it, named for certain)
                char stop[260];
                const uint32_t who = w[11];
                float st = 0.0f;
                std::memcpy(&st, &w[12], sizeof st);
                if (who) {
                    rt::SceneInstance si;
                    if (rt::describe_scene_instance(who - 1, &si))
                        std::snprintf(stop, sizeof stop, "; THE SUN'S OWN RAY (cut-outs resolved by their bits, holes passed) IS STOPPED by #%u at %.2f m: mask %#x, program %016llx, geometry %016llx, %u triangles", who - 1, static_cast<double>(st), si.mask, static_cast<unsigned long long>(si.program), static_cast<unsigned long long>(si.geometry), si.triangles);
                    else
                        std::snprintf(stop, sizeof stop, "; THE SUN'S OWN RAY (cut-outs resolved by their bits, holes passed) IS STOPPED by #%u at %.2f m, not known to the scene yet", who - 1, static_cast<double>(st));
                } else {
                    std::snprintf(stop, sizeof stop, "; THE SUN'S OWN RAY (cut-outs resolved by their bits, holes passed) reaches the sky");
                }
                s.sun_lines += stop;
            }
        }
    }
    if (k.probe_at[slot][2] > 0.5f) glass::pick_resolve((c.w[pol::kCntProbeEye] & 2u) != 0u ? c.w[pol::kCntProbeEye + 1] : 0xffffffffu);   // (glasspick: the instance under its pixel)
    if (k.live.emission && k.live.emis_measure && k.calib_at) {   // (the records beside the game's picture: the slots on the screen, the most pixels first, six)
        invalidate_mapped(k.calib_memory, kCalibBytes);
        const uint32_t* rep = reinterpret_cast<const uint32_t*>(k.calib_at + 16) + 49152;
        std::vector<std::pair<uint32_t, uint32_t>> on_screen;   // (pixels, slot)
        for (uint32_t i = 0; i < 4096; i++) {
            float a;
            std::memcpy(&a, &rep[i * 8 + 3], sizeof a);
            if (rep[i * 8 + 7] > 0u && a > 0.5f) on_screen.emplace_back(rep[i * 8 + 7], i);
        }
        std::sort(on_screen.begin(), on_screen.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
        for (size_t j = 0; j < std::min<size_t>(on_screen.size(), 6); j++) {
            float v[7];
            std::memcpy(v, &rep[on_screen[j].second * 8], sizeof v);
            const double rl = 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2], gl = 0.2126 * v[4] + 0.7152 * v[5] + 0.0722 * v[6];
            char b[200];
            std::snprintf(b, sizeof b, "%sslot %u (%u px): record %.4f %.4f %.4f a%.0f, game %.4f %.4f %.4f, game/record %.2f", j ? "; " : "", on_screen[j].second, on_screen[j].first, static_cast<double>(v[0]), static_cast<double>(v[1]), static_cast<double>(v[2]), static_cast<double>(v[3]),
                          static_cast<double>(v[4]), static_cast<double>(v[5]), static_cast<double>(v[6]), rl > 0.0 ? gl / rl : 0.0);
            s.slot_report += b;
        }
    }
    if (k.live.bright_log && k.live.emission && k.calib_at) {   // (the bright covered pixels with no record, by instance: the top five programs the scene knows them by)
        invalidate_mapped(k.calib_memory, kCalibBytes);
        const uint32_t* bright = reinterpret_cast<const uint32_t*>(k.calib_at + 16) + 32768;
        std::vector<std::pair<uint64_t, uint64_t>> by_program;   // (program, count)
        uint64_t unknown = 0;
        for (uint32_t i = 0; i < 16384; i++) {
            if (!bright[i]) continue;
            rt::SceneInstance si;
            if (!rt::describe_scene_instance(i, &si)) {
                unknown += bright[i];
                continue;
            }
            auto at = std::find_if(by_program.begin(), by_program.end(), [&](const std::pair<uint64_t, uint64_t>& x) { return x.first == si.program; });
            if (at == by_program.end()) by_program.emplace_back(si.program, bright[i]);
            else at->second += bright[i];
        }
        std::sort(by_program.begin(), by_program.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        for (size_t i = 0; i < std::min<size_t>(by_program.size(), 5); i++) {
            char b[64];
            std::snprintf(b, sizeof b, "%s%016llx %llu", i ? ", " : "", static_cast<unsigned long long>(by_program[i].first), static_cast<unsigned long long>(by_program[i].second / 16));
            s.bright_top += b;
        }
        if (unknown) s.bright_top += (s.bright_top.empty() ? "" : ", ") + std::string("instances the scene does not know ") + std::to_string(unknown / 16);
        if (!s.bright_top.empty()) s.bright_top += " pixels a frame";
    }
    if ((c.w[pol::kCntProbeEye2] & 2u) != 0u) s.eye2_hit = true, s.eye2_slot = c.w[pol::kCntProbeEye2] >> 8, s.eye2_instance = c.w[pol::kCntProbeEye2 + 1], std::memcpy(&s.eye2_distance, &c.w[pol::kCntProbeEye2 + 2], sizeof s.eye2_distance);
    glass::cards_counts(&s.cards_left, &s.cards_placed, &s.cards_left_max, &s.cards_placed_max);
    s.refl_skip = k.live.refl_skip, s.refl_skipped = k.refl_skipped, s.refl_rows = rt::refl_rows_text();
    for (const std::string& line : pol::status_lines(s, c)) logf("%s", line.c_str());
    for (const std::string& line : volume_lines(k, c)) logf("%s", line.c_str());   // (ours: the fog volume's)   // (the log cuts a line at about 1,030 characters: one logf for each of the status's lines)
    k.written[slot] = 0;
}

}  // namespace

int late_surface() { return st().live.late_surface; }
int layer_guides() { return st().live.layer_guides; }
bool sky_for_views(VkImageView* cube, float decode[4], float sky_colour[4], bool* has_cube) {
    State& k = st();
    if (!wanted() || !k.sky_view || k.sky_frame + 3 < texture_frame_no()) return false;
    *cube = k.sky_view, *has_cube = k.sky_cube;
    std::memcpy(decode, k.sky_decode, sizeof k.sky_decode), std::memcpy(sky_colour, k.sky_colour, sizeof k.sky_colour);
    return true;
}
int reflection_view() {
    if (!wanted()) return 0;
    const pol::View v = st().live.view;
    return v == pol::View::kReflection ? 1 : v == pol::View::kReflHit ? 2 : 0;
}
bool hit_estimator(float out[6]) {
    if (!wanted()) return false;
    State& k = st();
    if (!(k.live.emission && k.live.emit_sample)) return false;
    out[0] = static_cast<float>(k.live.emit_cands), out[1] = k.live.emit_cut, out[2] = k.live.emit_gain > 0.0f ? k.live.emit_gain : pol::glow_strength(opts.rt_pt_glow);
    out[3] = k.live.emis_gain, out[4] = k.live.emis_clamp, out[5] = k.live.emis_tint ? 1.0f : 0.0f;
    return true;
}

/// ours: whether the water draws with its patched variant now: the mode shown (not hidden by F8 or the show row), `waterlight=1` and the row on the mode's lighting
bool water_mode_now() { return wanted() && !hidden(mode(), opts.rt_shown) && st().live.water_light && opts.rt_pt_water == 0; }   // (ours: read by the guides' bind of a blended lit draw, once a draw: a bool the path mode writes once a frame)

bool wanted() {
    static const bool w = [] { return (mode() & pol::kBit) != 0 && pol::mode_from(getenv("RX_VK_RT_PT")) != pol::Mode::kOff; }();
    return w;
}

/// A lit draw whose pixels the mode lights itself (it stores guides, not blended) does not trace its reflection: the mode is on, its picture was shown the frame before or this one (the pass runs at the fog's composite, after the lit
/// draws), the Ray tracing: show row and F8 show it now, and `reflskip` is 1. The draw's lookup is then the game's before any ray (the frame's block slot 0). Counted
bool reflection_skipped(const NvnState& s, const Program& p, const DrawTargets& at) {
    if (!wanted() || !p.rt_refl) return false;
    State& k = st();
    if (!k.live.refl_skip || k.live.mode != pol::Mode::kSun || hidden(mode(), opts.rt_shown)) return false;
    const uint64_t now = texture_frame_no();
    if (!k.shown_frame || now > k.shown_frame + 1 || !guides_store(s, p, at)) return false;
    k.refl_skipped++;
    return true;
}

/// RX_VK_RT's bits as words, for the status line that says once which were asked for and which run
std::string bits_text(int bits) {
    static const struct { int bit; const char* name; } names[] = {{1, "ambient occlusion"}, {2, "sun shadows"}, {4, "global illumination"}, {8, "reflections"}, {16, "lamp shadows"}, {32, "lantern lights"}, {64, "path-traced"}};
    std::string out;
    for (const auto& n : names)
        if (bits & n.bit) out += (out.empty() ? "" : ", ") + std::string(n.name);
    return out.empty() ? "none" : out;
}

/// A probe group of the late draws (k.mu held): by program and state, with how many guided draws came before its first
void late_group(State& k, const State::CurDraw& d) {
    char text[256];
    std::snprintf(text, sizeof text, "key %016llx %s, %s (src %u dst %u), depth test %u write %u func %u, polygon offset %u, alpha to coverage %u, colour mask %x, scissor %dx%d", static_cast<unsigned long long>(d.key),
                  d.patched ? "patched (a lit program)" : "not patched", d.blended ? "blended" : "not blended", d.src, d.dst, d.depth_test, d.depth_write, d.depth_func, d.offset, d.a2c, d.mask, d.scissor[0], d.scissor[1]);
    auto& g = k.late[text];
    if (g.first++ == 0) g.second = k.late_guided;
}
/// The probe's lines for the frame, at the fog's composite (k.mu held)
void late_log(State& k, uint64_t now) {
    if (k.late_left.load() <= 0 || k.late_frame != now) return;
    k.late_left--;
    logf("vk: rt path: late probe, frame %llu (%d more): %u draws into the scene's size before the fog's composite store the guides (patched, not blended); %zu groups write colour and do not (listed below: a blended lit program "
         "binds the guides' scratch set, a program that is not a lit one has none), so a pixel they write after the face keeps the face's guide while its colour is theirs",
         static_cast<unsigned long long>(now), k.late_left.load(), k.late_guided, k.late.size());
    std::string line;
    int n = 0;
    for (const auto& [text, info] : k.late) {
        char one[360];
        std::snprintf(one, sizeof one, "%s: %u draws, the first after %u guided draws; ", text.c_str(), info.first, info.second);
        if (line.size() + std::strlen(one) > 700) logf("vk: rt path: late probe: %s", line.c_str()), line.clear();
        line += one;
        if (++n >= 80) break;
    }
    if (!line.empty()) logf("vk: rt path: late probe: %s", line.c_str());
    k.late.clear();
}

/// The late layers' two images, the scene's size and format (k.mu held, outside a render pass); false: not made
bool late_images(VkCommandBuffer cmd, State& k, uint32_t width, uint32_t height) {
    if (k.before.image && k.after.image && k.before_guide.image && k.before.width == width && k.before.height == height) return true;
    let_go(k, k.before), let_go(k, k.after), let_go(k, k.before_guide);
    if (!make_image(cmd, k.before, VK_FORMAT_B10G11R11_UFLOAT_PACK32, width, height, 1, false) || !make_image(cmd, k.after, VK_FORMAT_B10G11R11_UFLOAT_PACK32, width, height, 1, false) || !make_image(cmd, k.before_guide, VK_FORMAT_R8G8B8A8_UNORM, width, height, 1, false)) {
        let_go(k, k.before), let_go(k, k.after), let_go(k, k.before_guide);
        logf("vk: rt path: the late layers' images were not made (%ux%u): latecopy does nothing", width, height);
        return false;
    }
    logf("vk: rt path: the late layers' images for a scene of %ux%u: the colour before the late draws and at the fog's composite (R11G11B10F, %.1f MB)", width, height, static_cast<double>(k.before.bytes + k.after.bytes) / 1048576.0);
    return true;
}
/// The scene's colour copied into one of them by a compute pass (k.mu held, outside a render pass)
void copy_scene(VkCommandBuffer cmd, State& k, VkImageView src, VkImageView dst, uint32_t width, uint32_t height, const char* label) {
    Writes w;
    w.stored(src);
    w.stored(dst);
    const int32_t size[2] = {static_cast<int32_t>(width), static_cast<int32_t>(height)};
    GprofSpan timed(cmd, label);
    run(cmd, k.copy, w, width, height, size, sizeof size);
}

// ---- the pixel history probe: pixhist=x,y[,frames] (docs/ray-tracing.md, The pixel history probe) ----
constexpr uint32_t kPixMax = 2048, kPixFrames = 8;
/// A sample of the pixel into the next slot of the frame's part of the buffer (k.mu held; outside a pass: ended here), for the draw `d` about to be recorded (closing: the end of a run of scene draws)
void pixhist_sample(VkCommandBuffer cmd, State& k, uint64_t now, const State::CurDraw& d, uint64_t key, uint64_t target, VkImageView view, bool closing) {
    if (k.pix_n >= kPixMax || !view) return;
    if (!k.pixel.pipeline && !make_pipe(k.pixel, RT_PT_PIXEL_COMP_SPV, sizeof RT_PT_PIXEL_COMP_SPV, {kStorage, kBuffer}, 12, "pixel history's copy pass")) return void(k.pix_failed = true);
    if (!k.pix_buf) {
        void* at = nullptr;
        if (!create_buffer(static_cast<uint64_t>(kPixFrames) * kPixMax * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, k.pix_buf, k.pix_mem, &at) || !at) return void(k.pix_failed = true);
        k.pix_at = static_cast<float*>(at);
        std::memset(k.pix_at, 0, static_cast<size_t>(kPixFrames) * kPixMax * 16);
    }
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    full_barrier(cmd, "barrier (rt path: the pixel history's copy)");
    const uint32_t slot = static_cast<uint32_t>(now % kPixFrames) * kPixMax + k.pix_n++;
    Writes w;
    w.stored(view);
    w.storage_buffer(k.pix_buf, 0, static_cast<VkDeviceSize>(kPixFrames) * kPixMax * 16);
    const int32_t pc[3] = {k.pix_px, k.pix_py, static_cast<int32_t>(slot)};
    run(cmd, k.pixel, w, 1, 1, pc, sizeof pc);
    full_barrier(cmd, "barrier (rt path: the pixel history's copy, done)");
    State::PixEntry e;
    e.frame = now, e.key = key, e.target = target, e.slot = slot, e.closing = closing, e.after_fog = k.fog_frame == now;
    if (key) e.facts = scene_last_draw(key), e.geometry = e.facts.geometry;
    e.src = d.src, e.dst = d.dst, e.blended = d.blended, e.depth_test = d.depth_test, e.depth_write = d.depth_write, e.depth_func = d.depth_func, e.patched = d.patched, e.mask = d.mask;
    k.pix_entries.push_back(e);
    k.pix_dirty = !closing;
}

/// The frames that are old enough are read and told: each draw that changed the pixel (k.mu held)
void pixhist_report(State& k, uint64_t now) {
    while (!k.pix_entries.empty() && k.pix_entries.front().frame + pol::kReadBehind <= now) {
        const uint64_t frame = k.pix_entries.front().frame;
        size_t end = 0;
        while (end < k.pix_entries.size() && k.pix_entries[end].frame == frame) end++;
        invalidate_mapped(k.pix_mem, static_cast<uint64_t>(kPixFrames) * kPixMax * 16);
        const auto rgb = [&](const State::PixEntry& e) { return k.pix_at + static_cast<size_t>(e.slot) * 4; };
        uint32_t changed = 0;
        uint64_t pick_geo = 0, pick_prog = 0;
        for (size_t i = 0; i + 1 < end; i++) {
            const State::PixEntry& e = k.pix_entries[i];
            if (e.closing) continue;
            const float* a = rgb(e);
            const float* b = rgb(k.pix_entries[i + 1]);
            if (std::fabs(a[0] - b[0]) + std::fabs(a[1] - b[1]) + std::fabs(a[2] - b[2]) < 1e-6f) continue;
            changed++;
            // (one log line for each draw: the log cuts a line at about 1,030 characters, and the list of a busy pixel is longer)
            char t[460];
            std::snprintf(t, sizeof t, "vk: rt pixhist: frame %llu #%zu %s the fog: program %016llx, %s%s, depth test %u write %u func %u, %s, colour mask %x, target %llu: %.4f %.4f %.4f -> %.4f %.4f %.4f",
                          static_cast<unsigned long long>(frame), i, e.after_fog ? "after" : "before", static_cast<unsigned long long>(e.key), e.blended ? "blended" : "not blended",
                          e.blended ? (std::string(" (src ") + std::to_string(e.src) + " dst " + std::to_string(e.dst) + ")").c_str() : "", e.depth_test, e.depth_write, e.depth_func,
                          e.patched ? "patched, stores guides" : (e.key == kFog ? "the fog's composite (volumetric fog, drawn with the mode off too: the scene colour times the 3D extinction volume plus the 3D in-scatter volume, light shafts included; the mode's own pass runs at this draw's hook, before it)" : "not patched (stores no guides)"), e.mask, static_cast<unsigned long long>(e.target), static_cast<double>(a[0]), static_cast<double>(a[1]), static_cast<double>(a[2]),
                          static_cast<double>(b[0]), static_cast<double>(b[1]), static_cast<double>(b[2]));
            logf("%s", t);
            if (e.facts.known) {   // (ours: what the scene's intake did with this draw and what it holds of its geometry: why a drawn surface is or is not an instance)
                static const char* const reasons[] = {"taken", "a mesh draw", "indirect", "not indexed", "not a list of triangles", "instanced", "8-bit indices", "position format", "layout", "skinned", "no object block", "capture"};
                char f[600];
                std::snprintf(f, sizeof f, "vk: rt pixhist: frame %llu #%zu scene intake: geometry %016llx, %s%s, depth write %d, blended %d, %ssolid (an instance is made from a solid draw: depth write, not blended%s), left out for: %s; the scene holds of this geometry: %s",
                              static_cast<unsigned long long>(frame), i, static_cast<unsigned long long>(e.facts.geometry), e.facts.scene ? "into the scene's colour" : e.facts.cascade ? "a cascade's" : "another target", e.facts.lit ? ", lit" : "", e.facts.dw ? 1 : 0, e.facts.blended ? 1 : 0,
                              e.facts.solid ? "" : "NOT ", e.facts.late ? "; late: after the top level was built, class 0x20" : "", e.facts.reason < 12 ? reasons[e.facts.reason] : "nothing said",
                              e.facts.instance == 1 ? "an ordinary instance" : e.facts.instance == 2 ? "a LATE instance (class 0x20, which the rays' mask 0x9f leaves out)" : "NO instance this frame");
                logf("%s", f);
                if (k.pix_glass && !e.after_fog && !e.blended && e.facts.lit && e.facts.geometry) pick_geo = e.facts.geometry, pick_prog = e.key;
            }
        }
        if (k.pix_glass && pick_geo) glass::pick_draw(pick_geo, pick_prog), k.pix_glass = false;
        logf("vk: rt pixhist: frame %llu, pixel (%d, %d) of %dx%d: %zu samples (one before each scene draw and one at the end of the run), %u of them changed the pixel, each told above%s", static_cast<unsigned long long>(frame), k.pix_px, k.pix_py,
             k.pix_w, k.pix_h, end, changed, end >= kPixMax ? "; the buffer's slots ran out: later draws are not told" : "");
        k.pix_entries.erase(k.pix_entries.begin(), k.pix_entries.begin() + static_cast<std::ptrdiff_t>(end));
    }
}

/// The probe's frames are over: everything it set is put back (k.mu held), so that nothing of it is left to the draws that follow
void pixhist_off(State& k) {
    k.pix_left = 0, k.pix_n = 0, k.pix_frame = ~0ull, k.pix_dirty = false, k.pix_view = VK_NULL_HANDLE, k.pix_x = k.pix_y = -1.0f;
    k.live.pixhist_frames = 0;
}

/// The hook before every draw: the probe's sample (k.mu held)
void pixhist_hook(VkCommandBuffer cmd, State& k, const Program& p, const DrawTargets& at, uint64_t now) {
    if (k.live.pixhist_frames > 0 && k.pix_left <= 0) {
        k.pix_x = k.live.pixhist_x, k.pix_y = k.live.pixhist_y, k.pix_left = k.live.pixhist_frames, k.live.pixhist_frames = 0, k.pix_frame = ~0ull;
        k.pix_glass = k.live.pix_glass, k.live.pix_glass = false;
        logf("vk: rt pixhist: on for %d frames at (%.3f, %.3f) of the picture", k.pix_left, static_cast<double>(k.pix_x), static_cast<double>(k.pix_y));
    }
    if (!k.pix_entries.empty() || k.pix_left > 0) pixhist_report(k, now);
    if (k.pix_failed) k.pix_failed = false, pixhist_off(k);   // (a copy that could not be made ends the probe, with nothing left set)
    if (k.pix_left <= 0) return;
    if (k.pix_frame != now) {
        if (k.pix_frame != ~0ull && --k.pix_left <= 0) return pixhist_off(k);
        k.pix_frame = now, k.pix_n = 0, k.pix_dirty = false;
    }
    const State::CurDraw& d = k.cur;
    const bool mine = d.key == p.key && d.frame == now;
    if (scene_sized(at) && at.color[0] && (at.color[0]->usage & VK_IMAGE_USAGE_STORAGE_BIT)) {
        const View& v = view();
        k.pix_w = static_cast<int>(v.width), k.pix_h = static_cast<int>(v.height);
        k.pix_px = std::min(std::max(static_cast<int>(k.pix_x * static_cast<float>(v.width)), 0), k.pix_w - 1);
        k.pix_py = std::min(std::max(static_cast<int>(k.pix_y * static_cast<float>(v.height)), 0), k.pix_h - 1);
        k.pix_view = game_view(k, at.color[0], VK_IMAGE_ASPECT_COLOR_BIT, at.color_level[0], at.color_layer[0]);
        pixhist_sample(cmd, k, now, mine ? d : State::CurDraw{}, p.key, at.color[0]->id, k.pix_view, false);
    } else if (k.pix_dirty) {
        pixhist_sample(cmd, k, now, State::CurDraw{}, 0, 0, k.pix_view, true);   // (the first draw outside the scene after a run of scene draws: the scene as that run left it)
    }
}

// ---- the measured draws' colour from the picture (rt_flame_mesh.h, shaders/rt_flame_measure.comp, docs/ray-tracing.md The general rule for emitters) ----
constexpr uint32_t kFmDraws = rt_flame_mesh::kJobsMax, kFmWords = 8;   // (measured draws a frame, words of a draw's result)
constexpr VkDeviceSize kFmSumsBytes = 512, kFmGroupsBytes = 16 * 16 + 4 * 16, kFmJobsBytes = 16 * 16 * 2;
bool fm_make(State& k, bool half) {
    if (k.fm_failed) return false;
    Pipe& pipe = half ? k.fm_pipe16 : k.fm_pipe;
    const std::vector<VkDescriptorType> bindings = {kStorage, kStorage, kBuffer, kBuffer, kBuffer, kBuffer, kBuffer};
    if (!pipe.pipeline && !(half ? make_pipe(pipe, RT_FLAME_MEASURE16_COMP_SPV, sizeof RT_FLAME_MEASURE16_COMP_SPV, bindings, 20, "flame measurement pass (half floats)")
                                 : make_pipe(pipe, RT_FLAME_MEASURE_COMP_SPV, sizeof RT_FLAME_MEASURE_COMP_SPV, bindings, 20, "flame measurement pass"))) return k.fm_failed = true, false;
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!k.fm_sums && !create_device_buffer(kFmSumsBytes, usage, k.fm_sums, k.fm_sums_mem)) return k.fm_failed = true, false;
    if (!k.fm_groups && !create_device_buffer(kFmGroupsBytes, usage, k.fm_groups, k.fm_groups_mem)) return k.fm_failed = true, false;
    if (!k.fm_jobs && !create_device_buffer(kFmJobsBytes, usage, k.fm_jobs, k.fm_jobs_mem)) return k.fm_failed = true, false;
    if (!k.fm_res) {
        void* at = nullptr;
        const uint64_t bytes = static_cast<uint64_t>(pol::kSlots) * kFmDraws * kFmWords * 4;
        if (!create_buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, k.fm_res, k.fm_res_mem, &at) || !at) return k.fm_failed = true, false;
        k.fm_res_at = static_cast<uint32_t*>(at);
        std::memset(k.fm_res_at, 0, static_cast<size_t>(bytes));
    }
    return true;
}
/// One dispatch of the measurement: mode 0 copy, 1 reduce, 2 finish (3: the old rule), outside a pass (k.mu held)
void fm_dispatch(VkCommandBuffer cmd, State& k, const State::FmBatch& b, int mode, uint32_t ngroups) {
    const VkBuffer materials = scene_materials();
    if (!materials) return;
    Writes w;
    w.stored(b.view);
    w.stored(k.fm_copy.view);
    w.storage_buffer(materials, 0, VK_WHOLE_SIZE);
    w.storage_buffer(k.fm_sums, 0, kFmSumsBytes);
    w.storage_buffer(k.fm_res, 0, static_cast<VkDeviceSize>(pol::kSlots) * kFmDraws * kFmWords * 4);
    w.storage_buffer(k.fm_groups, 0, kFmGroupsBytes);
    w.storage_buffer(k.fm_jobs, 0, kFmJobsBytes);
    const int32_t pc[5] = {mode, static_cast<int32_t>(b.width), static_cast<int32_t>(b.height), static_cast<int32_t>(b.n), static_cast<int32_t>(ngroups)};
    run(cmd, b.half ? k.fm_pipe16 : k.fm_pipe, w, mode >= 2 ? kFmDraws : b.width, mode >= 2 ? 8u : b.height, pc, sizeof pc);
}
/// The batch's end: the groups, their rectangles and needs and the draws' shares uploaded, one reduction over the picture, one finish (k.mu held, outside a pass)
void fm_finish(VkCommandBuffer cmd, State& k, uint64_t now) {
    State::FmBatch& b = k.fm_batch;
    rt_flame_mesh::Job jobs[rt_flame_mesh::kJobsMax];
    for (uint32_t i = 0; i < b.n; i++) jobs[i] = b.jobs[i].job;
    const rt_flame_mesh::Groups g = rt_flame_mesh::group_jobs(jobs, b.n);
    float gdata[16 * 4 + 16]{};
    uint32_t* gneed = reinterpret_cast<uint32_t*>(gdata + 64);
    for (uint32_t i = 0; i < g.count; i++) gdata[i * 4] = g.rect[i].x0, gdata[i * 4 + 1] = g.rect[i].y0, gdata[i * 4 + 2] = g.rect[i].x1, gdata[i * 4 + 3] = g.rect[i].y1, gneed[i] = g.need[i];
    float jdata[16 * 4 * 2]{};
    uint32_t* ja = reinterpret_cast<uint32_t*>(jdata);
    for (uint32_t i = 0; i < b.n; i++) {
        ja[i * 4] = b.jobs[i].slot, ja[i * 4 + 1] = g.group_of[i], ja[i * 4 + 2] = b.jobs[i].res_at, ja[i * 4 + 3] = b.behind ? 3u : b.after ? 5u : 1u;
        jdata[64 + i * 4] = g.share[i], jdata[64 + i * 4 + 1] = g.area[g.group_of[i]];
    }
    vkCmdUpdateBuffer(cmd, k.fm_groups, 0, sizeof gdata, gdata);
    vkCmdUpdateBuffer(cmd, k.fm_jobs, 0, sizeof jdata, jdata);
    full_barrier(cmd, "barrier (rt path: the measured draws' rectangles)");
    fm_dispatch(cmd, k, b, 1, g.count | (b.after ? 256u : 0u));   // (bit 8 of the groups' count: the sums are of the colour written)
    full_barrier(cmd, "barrier (rt path: the measured draws, reduced)");
    fm_dispatch(cmd, k, b, emitters::flame_hold() ? 2 : 3, g.count);
    full_barrier(cmd, "barrier (rt path: the measured draws, written)");
    for (uint32_t i = 0; i < b.n; i++) k.fm_entries.push_back({now, b.jobs[i].slot, b.jobs[i].res_at});
    k.fm_batches++, k.fm_draws_total += b.n;
    b.on = false, b.n = 0;
}
/// The measured results that are old enough are read and handed to the emitters (k.mu held)
void fm_report(State& k, uint64_t now) {
    while (!k.fm_entries.empty() && k.fm_entries.front().frame + pol::kReadBehind <= now) {
        const State::FmEntry e = k.fm_entries.front();
        k.fm_entries.erase(k.fm_entries.begin());
        if (!k.fm_res_at) continue;
        invalidate_mapped(k.fm_res_mem, static_cast<uint64_t>(pol::kSlots) * kFmDraws * kFmWords * 4);
        const uint32_t* r = k.fm_res_at + e.res_at;
        float rgb[3], garea;
        std::memcpy(rgb, r, sizeof rgb), std::memcpy(&garea, r + 5, sizeof garea);
        if (r[4] != e.slot) continue;   // (written by another draw since: the slot says)
        emitters::measure_result(e.slot, rgb, r[3], e.frame, garea);
    }
}
/// The hook before every draw while a measured program is drawn (k.mu held): a measured draw is added to the run's batch (the first of a run copies the target's colour); the first draw that is not one more
/// measured draw of the same target ends the batch (what the run added to the colour is reduced, per group of draws, into the lights' records). A run of consecutive measured draws costs two ends of the render pass,
/// a copy of the target and one reduction over it (about 0.2 ms at 1280 x 720), whatever the number of draws in it; only in the frames a measured draw is made
void flame_measure_hook(VkCommandBuffer cmd, State& k, const Program& p, const DrawTargets& at, uint64_t now) {
    fm_report(k, now);
    if (k.fm_failed || (!emitters::measure_wanted() && !k.fm_batch.on)) return;
    if (k.fm_frame != now) k.fm_frame = now, k.fm_n = 0;
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        bool on = false;
        ~Disturbed() { if (on) descriptors_disturbed(); }
    } disturbed;
    // (the draw's own target: the scene's colour for the torch, a particle layer for a flame the game composites after: its format is the scene's or half floats, its size its own)
    const bool half = at.n >= 1 && at.color[0] && at.color_format[0] == VK_FORMAT_R16G16B16A16_SFLOAT;
    const bool plain = at.n >= 1 && at.color[0] && at.color_format[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    uint32_t slot = 0, need = 0;
    bool behind = false, after = false;
    float rect[4] = {0, 0, 0, 0}, area = 0.0f;
    VkImageView src = VK_NULL_HANDLE;
    bool mine = emitters::measure_wanted() && (half || plain) && at.width != 0 && at.height != 0 && (at.color[0]->usage & VK_IMAGE_USAGE_STORAGE_BIT) && dev.push_descriptor && vkCmdPushDescriptorSetKHR &&
                emitters::measure_take(p.key, &slot, &need, rect, &area, &behind);
    if (mine) {
        if (emitters::measure_is_guide()) {   // (ours, the EMISSION GUIDE: the draw is measured on the guide image, which this frame's patched draws store the program's own emission into, not on the scene's colour: the copy before and the rise after are of it)
            const guides::Images gi = guides::frame_images();
            src = gi.valid && gi.emission ? gi.emission : VK_NULL_HANDLE;
        } else src = game_view(k, at.color[0], VK_IMAGE_ASPECT_COLOR_BIT, at.color_level[0], at.color_layer[0]);
        if (!src || k.fm_n >= kFmDraws) mine = false;
    }
    State::FmBatch& b = k.fm_batch;
    after = mine && emitters::measure_is_after();   // (ours: an opaque unlit draw's colour, as it wrote it)
    if (b.on && !(mine && b.frame == now && b.cmd == cmd && b.view == src && b.behind == behind && b.after == after && b.n < rt_flame_mesh::kJobsMax)) {   // (the run of measured draws is over, or this draw is of another target or recording)
        if (b.frame == now && b.cmd == cmd && k.fm_copy.view) {
            disturbed.on = true;
            end_pass(cmd);
            full_barrier(cmd, "barrier (rt path: the measured draws' colour, after the run)");
            fm_finish(cmd, k, now);
        }
        b.on = false, b.n = 0;
    }
    if (!mine) return;
    if (!fm_make(k, half)) return;
    if (!b.on) {   // (the first measured draw of a run: the colour as it stands before it)
        disturbed.on = true;
        end_pass(cmd);
        if (k.fm_copy.width != at.width || k.fm_copy.height != at.height || k.fm_format != at.color_format[0]) {
            let_go(k, k.fm_copy);
            if (!make_image(cmd, k.fm_copy, at.color_format[0], at.width, at.height, 1, false)) return void(k.fm_failed = true);
            k.fm_format = at.color_format[0];
        }
        full_barrier(cmd, "barrier (rt path: the measured draws' colour, before the run)");
        b.on = true, b.behind = behind, b.after = after, b.frame = now, b.cmd = cmd, b.view = src, b.half = half, b.width = at.width, b.height = at.height, b.n = 0;
        fm_dispatch(cmd, k, b, 0, 0);
        full_barrier(cmd, "barrier (rt path: the measured draws' colour, copied)");
        if (k.fm_total++ == 0) logf("vk: rt path: measured draws' colour is read from the picture: the target's colour is copied before the first draw of a run of measured draws and compared after the last (program %016llx, slot %u, %ux%u, %s)", static_cast<unsigned long long>(p.key), slot, at.width, at.height, half ? "half floats: a particle layer" : "the scene's colour format");
    }
    State::FmJob& j = b.jobs[b.n++];
    j.slot = slot, j.res_at = (static_cast<uint32_t>(now % pol::kSlots) * kFmDraws + k.fm_n++) * kFmWords;
    j.job.rect = {rect[0], rect[1], rect[2], rect[3]}, j.job.area = area, j.job.need = need;
}

void before_late_draw(VkCommandBuffer cmd, const Program& p, const DrawTargets& at) {
    if (!wanted()) return;
    State& k = st();
    if (k.late_left.load() <= 0 && !k.live.late_copy && k.live.pixhist_frames <= 0 && k.pix_left <= 0 && k.pix_entries.empty() && !emitters::measure_wanted() && !k.fm_batch.on && k.fm_entries.empty()) return;
    std::lock_guard lk(k.mu);
    const uint64_t now = texture_frame_no();
    pixhist_hook(cmd, k, p, at, now);   // (ours: the pixel history probe, off unless pixhist= was written)
    flame_measure_hook(cmd, k, p, at, now);   // (ours: a measured flame mesh's colour, off unless flameprog= names a program)
    if (k.late_frame != now) k.late_frame = now, k.late.clear(), k.late_guided = 0, k.late_taken = false, k.late_dirty = false, k.late_stale = false, k.late_recopies = 0, k.late_guide_copied = false;
    const State::CurDraw& d = k.cur;
    {   // (ours: the main scene is the largest scene view seen (the mask part's view takes the largest target of the frame, and the fog's composite is drawn into it); a draw into a scene-formatted target a quarter of its area or less, the game's small scene (128 x 128: a preview drawn every frame), has no late layers and no guided draws of the mode's: with the harmonics' guides it now had guided draws, and the mode remade its late images by turns for it and for the real scene, and the picture flickered)
        const View& vv = view();
        if (vv.valid && vv.frame == now) k.main_area = std::max(k.main_area, static_cast<uint64_t>(vv.width) * vv.height);
        if (d.key == p.key && d.frame == now && d.colour && at.n && at.color[0] && at.color_format[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && static_cast<uint64_t>(at.width) * at.height * 4 <= k.main_area && k.main_area > 0) {
            if (d.patched && !k.small_told)
                k.small_told = true, logf("vk: rt path: a second, smaller scene (%ux%u, the main one %ux%u) has guided draws: the late layers and the mode's passes belong to the main scene only, this one is left as the game draws it", at.width, at.height, vv.width, vv.height);
            return;
        }
    }
    if (d.key != p.key || d.frame != now || !d.colour || p.key == kFog || k.fog_frame == now || !scene_sized(at)) return;   // (not this draw's, no colour, the fog's, after it, or not into the scene)
    if (d.patched && !d.blended) {   // (a guided draw)
        k.late_guided++;
        if (k.late_taken) {   // (after the copy: with lateguide the copy is taken again at the next late draw (up to kRecopyMax) and the pixels this draw painted are told by their guide; else the frame's rule is off, the pixels it drew are their own)
            k.late_stale = true;
            if (!k.late_dirty) k.late_dirty = true, k.late_dirty_frames++;
        }
        return;
    }
    if (!d.blended && d.colour) k.unguided[p.key]++;   // (an opaque draw of a program with no guide stores: the terrain's c47fca91e9571382 family has no environment cube, so no stores)
    if (k.late_left.load() > 0) late_group(k, d);
    // the first late draw after the guided ones: the scene's colour as it is now is the colour before the late draws
    if (!k.live.late_copy || k.late_guided == 0 || !k.ready) return;
    constexpr uint32_t kRecopyMax = 6;   // (the copies a frame may take again: each ends the render pass)
    const bool recopy = k.late_taken && k.late_stale && k.live.late_guide;
    if ((k.late_taken && !recopy) || (!k.live.late_guide && k.late_dirty) || (recopy && k.late_recopies >= kRecopyMax)) return;
    const View& v = view();
    Texture* color = at.color[0];
    if (!color || !color->image || !(color->usage & VK_IMAGE_USAGE_STORAGE_BIT) || !dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return;
    if (!make_pipe(k.copy, RT_PT_COPY_COMP_SPV, sizeof RT_PT_COPY_COMP_SPV, {kStorage, kStorage}, 8, "late layers' copy pass")) return;
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    if (!late_images(cmd, k, v.width, v.height)) return;
    const VkImageView src = game_view(k, color, VK_IMAGE_ASPECT_COLOR_BIT, at.color_level[0], at.color_layer[0]);
    if (!src) return;
    full_barrier(cmd, "barrier (rt path: the colour before the late draws)");
    copy_scene(cmd, k, src, k.before.view, v.width, v.height, "rt path: the colour before the late draws, copied");
    k.late_guide_copied = false;
    if (const guides::Images gi = guides::frame_images(); gi.valid && gi.albedo && make_pipe(k.copy_guide, RT_PT_COPY_GUIDE_COMP_SPV, sizeof RT_PT_COPY_GUIDE_COMP_SPV, {kStorage, kStorage}, 8, "late layers' guide copy pass")) {   // (the albedo guide with it: the pixels a guided draw paints after this copy are told by it)
        Writes wg;
        wg.stored(gi.albedo);
        wg.stored(k.before_guide.view);
        const int32_t gsize[2] = {static_cast<int32_t>(v.width), static_cast<int32_t>(v.height)};
        run(cmd, k.copy_guide, wg, v.width, v.height, gsize, sizeof gsize);
        k.late_guide_copied = true;
    }
    full_barrier(cmd, "barrier (rt path: the colour before the late draws, copied)");
    k.late_stale = false, k.late_taken = true;
    if (recopy) k.late_recopies++, k.late_recopy_total++;
    else k.late_copies++;
}

void note_draw(const NvnState& s, const Program& p) {
    if (!wanted()) return;
    if (p.key == 0x1a7482c0ec9991eaull) note_volume(s, p);   // (ours: the fog's composite: its constant block and its two 3D textures, for the fog volume's store, before at_fog)
    State& k = st();
    const uint64_t now = texture_frame_no();
    if (k.late_left.load() > 0 || k.live.late_copy) {
        // the draw as recorded now: before_late_draw (the hook before it, with the draw's target) reads it
        std::lock_guard lk(k.mu);
        State::CurDraw& d = k.cur;
        d.key = p.key, d.frame = now, d.colour = (s.chmask.mask & 0xfu) != 0, d.blended = (s.color.blend_en & 1u) != 0, d.patched = p.rt_guide != 0;
        d.depth_test = s.ds.dt, d.depth_write = s.ds.dw, d.depth_func = s.ds.df, d.offset = s.poly.offset_en, d.a2c = s.ms.a2c, d.mask = s.chmask.mask & 0xfu, d.src = s.blend[0].src_rgb, d.dst = s.blend[0].dst_rgb;
        d.scissor[0] = s.scissor[2], d.scissor[1] = s.scissor[3];
    }
    {
        std::lock_guard lk(k.mu);
        if (k.light.frame == now && k.light.cube_frame == now) return;
    }
    // the light block and the scene's block of a lit draw (vk_rt_refl.cpp read_light's reads)
    const nvn_p_bind_buf& scene = s.ubo[1][0];
    float decode[2]{};
    if (!scene.addr || scene.size != kSceneBlock || !memory_read_as_submitted(scene.addr + 0x400, decode, sizeof decode)) return;
    if (!std::isfinite(decode[0]) || !std::isfinite(decode[1]) || decode[0] <= 0.0f || decode[0] > 1e6f) return;
    for (int i = 0; i < 16; i++) {
        const nvn_p_bind_buf& b = s.ubo[1][i];
        if (!b.addr || b.size != kLightBlock) continue;
        float f[300]{};
        if (!memory_read_as_submitted(b.addr, f, sizeof f)) return;
        std::lock_guard lk(k.mu);
        if (k.light.frame != now) {
            k.light.known = true, k.light.frame = now, k.light.decode[0] = decode[0], k.light.decode[1] = decode[1];
            for (int c = 0; c < 3; c++) {
                const auto ok = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1e6f) : 0.0f; };
                k.light.sun[c] = ok(f[20 + c]), k.light.sky[c] = ok(f[292 + c]), k.light.ground[c] = ok(f[296 + c]);
            }
            k.light.ambient_scale = std::isfinite(f[272]) ? f[272] : 0.0f;
        }
        // the environment cube: the fragment stage's cube descriptor of this draw
        if (k.light.cube_frame != now) {
            for (const Stage& st : p.stages) {
                if (st.vk_stage != VK_SHADER_STAGE_FRAGMENT_BIT) continue;
                for (const auto& td : st.info.texture_descriptors) {
                    if (td.type != Shader::TextureType::ColorCube) continue;
                    const uint32_t handle = stage_cbuf_word(s, st, td.cbuf_index, td.cbuf_offset);
                    nvn_tex nt{};
                    nvn_view nv{};
                    bool has_view = false;
                    if (!(handle & 0xFFFFF) || !texture_of(static_cast<int>(handle & 0xFFFFF), &nt, &nv, &has_view)) {
                        k.cube_why = "the cube's handle is not a registered texture";
                        continue;
                    }
                    Texture* t = texture_get(&nt, false);
                    if (!t || !t->image) {
                        k.cube_why = "the cube's texture has no image";
                        continue;
                    }
                    k.light.cube = t, k.light.cube_nt = nt, k.light.cube_nv = nv, k.light.cube_has_view = has_view, k.light.cube_frame = now, k.light.cube_id = t->id;
                    if (!k.told_cube) {
                        k.told_cube = true;
                        logf("vk: rt path: the environment cube: texture #%u, %ux%u, %u faces/layers, %u levels, format %d (nvn %d), %s by the GPU, %s; the light block's decode s %.4g k %.4g, the sun's colour %.4g %.4g %.4g, "
                             "the hemisphere's sky %.3g %.3g %.3g and ground %.3g %.3g %.3g",
                             t->id, t->width, t->height, t->layers, t->levels, static_cast<int>(t->format), t->nvn_format, t->gpu_written ? "rendered" : "uploaded", t->cube ? "a cube" : "NOT a cube texture",
                             static_cast<double>(decode[0]), static_cast<double>(decode[1]), static_cast<double>(k.light.sun[0]), static_cast<double>(k.light.sun[1]), static_cast<double>(k.light.sun[2]),
                             static_cast<double>(k.light.sky[0]), static_cast<double>(k.light.sky[1]), static_cast<double>(k.light.sky[2]), static_cast<double>(k.light.ground[0]),
                             static_cast<double>(k.light.ground[1]), static_cast<double>(k.light.ground[2]));
                    }
                    break;
                }
                if (k.light.cube_frame == now) break;
            }
        }
        return;
    }
}

void at_fog(VkCommandBuffer cmd, const DrawTargets& at, const guides::Images& guides) {
    if (!wanted()) return;
    State& k = st();
    std::lock_guard lk(k.mu);
    const uint64_t now = texture_frame_no();
    if (k.frame != now) {
        k.frame = now;
        free_dead(k);
        read_ctl(k);
        read_log(k, now);
        late_log(k, now);
        // images nothing uses are let go after 300 frames: the denoiser's while the mode is not `sun` or denoise is 0 (made again, cleared, when it is next wanted), all of them while the mode is `off` (the
        // accumulation starts again when it is back). The Ray tracing: show row (F8) frees nothing: showing again goes on from where it was
        k.dn_idle = (k.live.mode != pol::Mode::kSun || !k.dn.on || k.nrd_in_use) ? k.dn_idle + 1 : 0;   // (the plug-in's frames leave the mode's own images idle)
        if (nrd::retries() != k.nrd_retries) k.nrd_retries = nrd::retries(), k.nrd_told = false;   // (nrdretry: a refusal is said again)
        nrd::tick(now, k.live.mode == pol::Mode::kSun && k.dn.on && k.dn.plugin);
        k.off_idle = k.live.mode == pol::Mode::kOff ? k.off_idle + 1 : 0;
        if (k.dn_idle == 300 && k.hist.image) {
            let_go(k, k.hist), let_go(k, k.mom), let_go(k, k.filt);
            k.dn_last_ran = false;
            logf("vk: rt path: the denoiser's images let go (no use for 300 frames)");
        }
        if (k.off_idle == 300 && k.accum.image) {
            let_go(k, k.accum), let_go(k, k.sunh), let_go(k, k.hist), let_go(k, k.mom), let_go(k, k.filt), let_go(k, k.before), let_go(k, k.after), let_go(k, k.before_guide);
            nrd::release();
            k.width = k.height = 0, k.have_cam = false, k.dn_last_ran = false;
            logf("vk: rt path: the accumulation's and the denoiser's images let go (the mode off for 300 frames)");
        }
    }
    if (!k.told_bits) {
        k.told_bits = true;
        logf("vk: rt path: %s; reflskip %s (a lit draw whose pixels the mode lights does not trace its reflection while the picture is shown)", rt::refl_rows_text().c_str(), k.live.refl_skip ? "on" : "off");
        const int asked = rt_di::path_asked_bits(), run = mode();
        logf("vk: rt path: RX_VK_RT bits asked for %d (%s), running %d (%s)%s", asked, bits_text(asked).c_str(), run, bits_text(run).c_str(),
             asked == run ? "" : ": the path-traced picture has the others' light itself, so they stand aside, but the reflections (bit 8), which keep running beside it for the water (a blended surface the mode does not light yet) (RX_VK_RT_PT_ALSO=1 keeps all of them for a comparison; the Ray tracing: show row and F8 then show the game's own picture)");
    }
    if (k.live.mode == pol::Mode::kOff || !scene_supported() || !guides.valid) return;
    Texture* color = at.n > 0 ? at.color[0] : nullptr;
    const View& v = view();
    if (!color || !color->image || !(color->usage & VK_IMAGE_USAGE_STORAGE_BIT) || !v.valid || v.frame != now || !v.depth || !v.depth->image || guides.width != v.width || guides.height != v.height ||
        at.width != v.width || at.height != v.height)
        return;
    // the camera's place in the frame before (whether the pass runs this frame or not), for the previous matrix's partner in the motion
    float eye_before[3];
    for (int i = 0; i < 3; i++) eye_before[i] = k.eye_frame + 1 == now ? k.eye_last[i] : v.eye[i], k.eye_last[i] = v.eye[i];
    k.eye_frame = now;
    // the Ray tracing: show row, or F8: the game's own picture. Nothing is written; the accumulation and the histories stay as they are, so that showing again goes on from where they were; the lantern lights' pass
    // does not stand aside (no picture of ours has the lights); the top level is the scene's, built whatever this does
    if (hidden(mode(), opts.rt_shown)) {
        k.was_hidden = true;
        return;
    }
    if (!k.light.known || k.light.frame + 2 < now) {
        if (!k.told_no_light) k.told_no_light = true, logf("vk: rt path: the light block of a lit draw has not been read yet (no lit draw showed its blocks): the pass waits");
        return;
    }
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    if (!make_once(cmd, k) || !make_sized(cmd, k, v.width, v.height)) return;
    const VkImageView scene = game_view(k, color, VK_IMAGE_ASPECT_COLOR_BIT, at.color_level[0], at.color_layer[0]);
    const VkImageView depth = game_view(k, v.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0);
    if (!scene || !depth) return;
    VkImageView mask_view = VK_NULL_HANDLE;   // (the game's light mask of this frame, scene size: matocc reads its red, the game's own ambient occlusion)
    if (Texture* mt = nullptr; k.live.mat_occ && rt::mask_target(&mt, &k.mask_level_tmp, &k.mask_layer_tmp) && mt && mt->image && mt->width == v.width && mt->height == v.height) mask_view = game_view(k, mt, VK_IMAGE_ASPECT_COLOR_BIT, k.mask_level_tmp, k.mask_layer_tmp);
    const VkAccelerationStructureKHR tlas = scene_tlas(cmd);   // (its builds are recorded here; it ends with a barrier)
    if (!tlas) return;
    const bool bits = scene_alpha();
    if (bits && (!hit::table() || !hit::bits())) return;
    // the lights: the game's lamps and the grid's (uploaded into cmd when they changed; it ends with a barrier). A buffer a frame has none of is the zeroed stand-in, never a null one (a null buffer in a push
    // descriptor write took AMD's driver down in the reflection buffer's pass)
    const Lights list = k.live.lights || (k.live.emission && k.live.emit_sample) ? lights(cmd) : Lights{};   // (emitsample reads the grid's emissive region too)
    const bool have_list = list.buffer && list.count > 0, have_grid = list.grid != VK_NULL_HANDLE;
    k.game_lamps = list.count, k.grid_lights = have_grid ? emitters::in_grid() : 0, k.lights_grid = have_grid, k.lights_list = have_list;
    const VkBuffer materials = scene_materials();
    // P3: the bounce, and the hit's colour from the game's textures where the records exist (RX_VK_RT_HIT=1). Every object the pass pushes must exist before the hit path is taken (a null one took AMD's driver
    // down once): anything missing and the bounce uses the instances' mean albedo; the bounce's own pipeline missing and the pass is P2's. Said once, again when the reason changes
    bool use_bounce = false, use_hit = false;
    VkBuffer records = VK_NULL_HANDLE, resids = VK_NULL_HANDLE;
    if (k.live.mode == pol::Mode::kSun && k.live.bounce && materials) {
        const char* why = nullptr;
        if (k.live.hit == 0) why = "hit=0";
        else if (!hrec::wanted()) why = "the instances' records are off (RX_VK_RT_HIT=0)";
        else if (!bindless::ready()) why = bindless::missing();
        else if (!bindless::usable()) why = "the bindless table is not ready yet";
        else if (!bindless::set() || !bindless::layout()) why = "the bindless table's set";
        else if (!(records = hrec::table()) || !(resids = hrec::resids())) why = "no records yet (no frame has made them)";
        else if (!make_bounce_pipe(k, true)) why = "the pipeline with the hit's colour was not made";
        else use_hit = true;
        use_bounce = use_hit || make_bounce_pipe(k, false);
        if (use_hit && (!records || !resids)) use_hit = false;
        if (!use_bounce) why = "the bounce's pipeline was not made: the pass is P2's";
        if (!use_hit && (!k.hit_told || std::strcmp(k.hit_why, why ? why : "") != 0)) {
            k.hit_told = true, k.hit_why = why ? why : "";
            logf("vk: rt path: the bounce %s: its hits are lit from the instances' mean albedo, not the game's textures (%s)", use_bounce ? "runs" : "does not run", why ? why : "");
        }
        if (use_hit && !k.hit_in_use) k.hit_in_use = true, logf("vk: rt path: the bounce takes a hit's colour from the game's textures (mode %d, at most %d ops, level bias %.1f)", k.live.hit, k.live.hit_steps, static_cast<double>(k.live.hit_lod));
    }
    k.hit_in_use = use_hit;
    k.bounce_used = use_bounce;
    // sunalpha=exact (the default): the sun's ray, the lights' primary ray and a pane's take the game's texture for a cut-out's candidate where the exact rows are there (a build of the hit's pass with them, once; the bindless table
    // is its set 1); the bounce's rays and the specular ray's take the baked bits (bouncealpha, specalpha). Without the rows, or sunalpha=bits, the hit's own build, the bits alone
    const bool use_exact = use_hit && bits && k.live.sun_alpha == 0 && alphax::variants() && alphax::table() != VK_NULL_HANDLE && make_exact_pipe(k);
    k.sun_exact = use_exact;

    // the accumulation: why it restarts, and whether the picture shows
    pol::Camera cam = camera_of(v, k.light);
    cam.lights = (k.live.lights ? 1u : 0u) | (k.game_lamps << 1) | (k.grid_lights << 12) | (k.bounce_used ? 1u << 31 : 0u);
    // D1: the denoiser carries the history through the camera's motion, so a camera that moved is no reason to restart; it needs its images and pipelines (said once when it cannot run)
    const bool dn_wanted = k.live.mode == pol::Mode::kSun && k.dn.on;
    // denoise=2: the plug-in, when it is there and made its objects for this size; else the mode's own denoiser, said once
    // the indirect light at a lower resolution (ptscale, the Graphics tab's row): only while the plug-in denoises; the plug-in's objects are made for the scaled size
    const int scale_wanted = pol::scale_of(k.live.ptscale, opts.rt_pt_scale);
    const bool use_nrd = dn_wanted && k.dn.plugin && !nrd::failed() && nrd::prepare(cmd, pol::scaled_extent(v.width, scale_wanted), pol::scaled_extent(v.height, scale_wanted));
    const int scale = use_nrd ? scale_wanted : 1;
    const uint32_t scaled_w = pol::scaled_extent(v.width, scale), scaled_h = pol::scaled_extent(v.height, scale);
    int sample_at[2];
    pol::sample_offset(scale, k.runs, k.live.ptjitter, sample_at);
    k.scale_in_use = scale, k.sample_at[0] = sample_at[0], k.sample_at[1] = sample_at[1];
    // denoise=2 splits the light: the sun's direct light at full size outside the denoiser, the rest at the scaled size (1 included) through it; the other engines have it all in one pass. A change of either restarts
    const bool split = use_nrd;
    {   // (the Path tracing: bounces and bounce light strength rows (or their words) change the picture: it starts again, as the indirect resolution row's change does)
        const int depth_now = pol::depth_of(k.live.depth, opts.rt_pt_depth);
        const float bounce_now = k.live.bounce_gain >= 0.0f ? k.live.bounce_gain : pol::bounce_strength(opts.rt_pt_bounce);
        if (depth_now != k.depth_last || bounce_now != k.bounce_last) k.live.reset = true, k.depth_last = depth_now, k.bounce_last = bounce_now;
    }
    if (scale != k.scale_last || split != k.split_last) k.live.reset = true, k.scale_last = scale, k.split_last = split;   // (the picture changes: the accumulation and the plug-in's history start again)
    if (dn_wanted && k.dn.plugin && !use_nrd && !k.nrd_told) k.nrd_told = true, logf("vk: rt path: denoise=2 (the plug-in) cannot run: denoise=1 (the mode's own denoiser) takes its place");
    const bool dn_on = dn_wanted && (use_nrd || (make_denoiser_images(cmd, k) && make_denoise_pipes(k)));
    if (dn_wanted && !dn_on && !k.dn_told) k.dn_told = true, logf("vk: rt path: the denoiser cannot run (%s): the picture shows only while the camera stands", k.dn_failed ? "its images were not made" : "its pipelines were not made");
    k.dn_in_use = dn_on;
    const pol::Reset why = !k.have_cam ? pol::Reset::kFirst : pol::reset_between(k.cam, cam, k.live.reset, !dn_on);
    k.live.reset = false;
    if (why != pol::Reset::kNone) k.since_reset = 0, k.acc_frames = 0, k.need_clear = true, k.resets[static_cast<int>(why)]++, k.drift = pol::Drift{};
    else k.since_reset++;
    // the light moves all the time: a slow change of the sun shortens the memory (what the picture can take of it, pol::drift_cap), a small change of the lights cuts the history once; only a jump restarted above
    uint32_t memory = static_cast<uint32_t>(k.live.cap);
    if (why == pol::Reset::kNone && k.have_cam) {
        pol::drift_update(k.drift, k.cam, cam);
        if (pol::sun_angle(k.cam.sun, cam.sun) > 0.0f || pol::colour_change(k.cam.sun_colour, cam.sun_colour) > 0.0f) k.sun_drifts++;
        memory = pol::drift_cap(k.drift, memory);
        if (memory < static_cast<uint32_t>(k.live.cap)) k.capped_frames++;
        if (pol::lights_change(k.cam.lights, cam.lights) == pol::LightsChange::kSmall) memory = std::min(memory, pol::kLightsKeep), k.light_cuts++;
    }
    k.memory_cap = memory;
    k.camera_moved = k.have_cam && pol::camera_moved(k.cam, cam);
    k.still_frames = k.camera_moved ? 0 : k.still_frames + 1;
    for (int i = 0; i < 3; i++) k.prev_eye[i] = eye_before[i];
    const bool shown_again = k.was_hidden;   // (a camera that moved while the game's picture was shown: the history is of another view)
    k.was_hidden = false;
    k.cam = cam, k.have_cam = true;
    const bool show = k.live.mode == pol::Mode::kSun && (dn_on || pol::shows(k.since_reset, k.live.settle));
    if (k.live.mode == pol::Mode::kSun && !show) k.held++;
    if (show) k.shown_frame = now;
    const bool first_picture = show && k.need_clear;
    if (show) k.need_clear = false;
    if (k.frames_run == 0) k.first_run = now;

    // the environment cube, viewed as a cube for this frame
    VkImageView cube_view = VK_NULL_HANDLE;
    if (k.light.cube_frame == now && k.light.cube && k.light.cube->image && k.light.cube->cube) {
        VkFormat vf = VK_FORMAT_UNDEFINED;
        cube_view = texture_view(k.light.cube, &k.light.cube_nt, k.light.cube_has_view ? &k.light.cube_nv : nullptr, VK_IMAGE_VIEW_TYPE_CUBE, ViewUse::Sample, &vf);
        if (!cube_view) k.cube_why = "the cube could not be viewed as a cube";
    } else if (k.light.cube_frame != now) {
        k.cube_why = "no lit draw this frame bound a cube";
    } else {
        k.cube_why = "the texture is not a cube";
    }

    const bool sampled = sampled_frame(k, now);
    const uint32_t slot = static_cast<uint32_t>(now % pol::kSlots);
    clear_slot(cmd, k, slot);
    full_barrier(cmd, "barrier (rt path: the lit colour and the guides, the counters cleared)");   // (the lit draws' colour and stores)
    volume_fill(cmd, k, v, now, slot, depth);   // (ours: the game's fog volume into the world-space store the rays gather from)
    // latecopy: the scene's colour as it is now (the game's final colour of the frame, before the pass writes over it) is copied; with the copy taken before the first late draw, the last pass takes the late draws' change
    // over into the mode's colour (rt_pt_late.comp). Not when a guided draw came after the first copy (the frame's rule is off), nor when the picture is not shown
    const bool late_use = k.live.late_copy && show && k.late_frame == now && k.late_taken && (!k.late_stale || (k.live.late_guide && k.late_guide_copied)) && k.before.image && k.after.image && k.before_guide.image && k.before.width == v.width && k.before.height == v.height &&
                          make_pipe(k.late_pass, RT_PT_LATE_COMP_SPV, sizeof RT_PT_LATE_COMP_SPV, {kStorage, kStorage, kStorage, kStorage, kBuffer, kStorage, kStorage, kStorage, kStorage}, 24, "late layers' pass");
    if (late_use) {
        copy_scene(cmd, k, scene, k.after.view, v.width, v.height, "rt path: the colour at the fog's composite, copied");
        full_barrier(cmd, "barrier (rt path: the colour at the fog's composite, copied)");
    }
    // latekeep=1: a pixel a blended draw of a lit program touched (the marker the guides keep) has its guide taken out, so that it is not covered and the game's colour stays: a decal or a second layer over a face
    if (k.live.late_keep && guides.mark && guides.specular && make_pipe(k.mark, RT_PT_MARK_COMP_SPV, sizeof RT_PT_MARK_COMP_SPV, {kSampler, kStorage}, 8, "late layers' marker pass")) {
        Writes w;
        w.sampled(k.point, guides.mark);
        w.stored(guides.specular);
        const int32_t size[2] = {static_cast<int32_t>(v.width), static_cast<int32_t>(v.height)};
        GprofSpan timed(cmd, "rt path: the late layers' guides taken out");
        run(cmd, k.mark, w, v.width, v.height, size, sizeof size);
        full_barrier(cmd, "barrier (rt path: the late layers' guides)");
    }
    // terrainalb: the harmonics' ground programs' albedo guide taken again before the pass and the denoiser read it (rt_pt_albedo.comp)
    if (k.live.terrain_alb != 0 && show && guides.albedo && guides.specular && make_pipe(k.albedo_fix, RT_PT_ALBEDO_COMP_SPV, sizeof RT_PT_ALBEDO_COMP_SPV, {kStorage, kStorage, kStorage}, 12, "ground albedo pass")) {
        Writes w;
        w.stored(guides.albedo), w.stored(guides.specular), w.stored(scene);
        const int32_t pc[3] = {static_cast<int32_t>(v.width), static_cast<int32_t>(v.height), k.live.terrain_alb};
        GprofSpan timed(cmd, "rt path: the ground programs' albedo");
        run(cmd, k.albedo_fix, w, v.width, v.height, pc, sizeof pc);
        full_barrier(cmd, "barrier (rt path: the ground programs' albedo)");
    }
    {
        Frame fr{};
        std::memcpy(fr.inv_view_proj, v.inv_view_proj, sizeof fr.inv_view_proj);
        k.sun_dir_known = v.sun_known;
        for (int i = 0; i < 3; i++) fr.eye[i] = v.eye[i], fr.sun[i] = v.sun[i], fr.sun_col[i] = v.sun_known ? k.light.sun[i] : 0.0f;   // (no sun direction known this frame: no sun)
        fr.sun[3] = k.live.cone_deg * 0.017453292519943295f, fr.sun_col[3] = k.live.sun;
        const bool have_sky_colour = k.live.sky_color[0] > 0.0f || k.live.sky_color[1] > 0.0f || k.live.sky_color[2] > 0.0f;
        for (int i = 0; i < 3; i++) fr.sky_col[i] = have_sky_colour ? k.live.sky_color[i] : k.light.sky[i];   // (no cube: the colour the knob says, else the game's ambient colour)
        fr.sky_col[3] = k.live.sky;
        fr.decode[0] = k.light.decode[0], fr.decode[1] = k.light.decode[1], fr.decode[2] = k.live.sky_level, fr.decode[3] = k.live.factor;
        k.sky_view = cube_view ? cube_view : k.dummy_cube_view, k.sky_cube = cube_view != VK_NULL_HANDLE, k.sky_frame = now;   // (ours: the reflection views draw the same sky)
        std::memcpy(k.sky_decode, fr.decode, sizeof k.sky_decode), std::memcpy(k.sky_colour, fr.sky_col, sizeof k.sky_colour);
        fr.size[0] = static_cast<int32_t>(v.width), fr.size[1] = static_cast<int32_t>(v.height), fr.size[2] = k.live.mode == pol::Mode::kSun ? 1 : 0, fr.size[3] = static_cast<int32_t>(k.live.view);
        const LampRules rules = lamp_rules();
        std::memcpy(fr.bias, rules.bias, sizeof fr.bias), std::memcpy(fr.stop, rules.stop, sizeof rules.stop);
        fr.lunit[0] = rt_di::kInjectScale, fr.lunit[1] = k.live.bounce_ambient, fr.lunit[2] = k.live.bounce_gain >= 0.0f ? k.live.bounce_gain : pol::bounce_strength(opts.rt_pt_bounce), fr.lunit[3] = k.live.light_gain;
        fr.lights[0] = k.live.lights && (have_list || have_grid) ? k.live.cands : 0, fr.lights[1] = (have_grid ? 1 : 0) | (have_list ? 2 : 0), fr.lights[2] = static_cast<int32_t>(rules.mask), fr.lights[3] = static_cast<int32_t>(list.count);
        fr.hit[0] = use_hit ? static_cast<float>(k.live.hit) : 0.0f, fr.hit[1] = static_cast<float>(k.live.hit_steps), fr.hit[2] = k.live.hit_lod, fr.hit[3] = static_cast<float>(bindless::capacity());
        fr.bounce[0] = use_bounce ? 1.0f : 0.0f, fr.bounce[1] = 2.0f / (std::max(std::fabs(v.proj[5]), 1e-3f) * static_cast<float>(v.height)), fr.bounce[2] = 300.0f, fr.bounce[3] = 1.0f;
        fr.more[0] = use_bounce ? static_cast<float>(pol::depth_of(k.live.depth, opts.rt_pt_depth)) : 1.0f, fr.more[1] = k.live.rr_min, fr.more[2] = k.live.spec ? 1.0f : 0.0f, fr.more[3] = pol::spec_rough_of(k.live.spec_rough, opts.rt_refl_rough);
        std::memcpy(fr.prev_view_proj, v.prev_view_proj, sizeof fr.prev_view_proj);
        fr.cuts[0] = static_cast<int32_t>(k.live.bounce_alpha), fr.cuts[1] = static_cast<int32_t>(k.live.spec_alpha), fr.cuts[2] = k.live.flat_from, fr.cuts[3] = k.live.sunacc > 1 ? std::min(k.live.sunacc, static_cast<int>(memory)) : 0;
        fr.emit[0] = k.live.emission && k.live.emit_sample ? 1.0f : 0.0f, fr.emit[1] = static_cast<float>(k.live.emit_cands), fr.emit[2] = k.live.emit_cut, fr.emit[3] = k.live.emit_gain > 0.0f ? k.live.emit_gain : pol::glow_strength(opts.rt_pt_glow);
        fr.emit2[0] = k.live.emission && k.live.emit_sample && k.live.emit_full ? 1.0f : 0.0f, fr.emit2[1] = static_cast<float>(k.live.emit_acc), fr.emit2[2] = static_cast<float>(k.live.emit_hl), fr.emit2[3] = static_cast<float>(k.live.emit_reuse);
        fr.jit[0] = (v.prev_jitter[0] - v.jitter[0]) * 0.5f * static_cast<float>(v.width), fr.jit[1] = -(v.prev_jitter[1] - v.jitter[1]) * 0.5f * static_cast<float>(v.height), fr.jit[2] = k.live.hist_bilinear ? 1.0f : 0.0f, fr.jit[3] = k.live.emit_anim ? 1.0f : 0.0f;
        fr.emis[0] = k.live.emission ? 1.0f : 0.0f, fr.emis[1] = k.live.emis_clamp, fr.emis[2] = k.live.emis_pattern, fr.emis[3] = k.live.emis_gain;
        fr.lightx[0] = emitters::panes_point() ? 1.0f : 0.0f, fr.lightx[1] = k.live.light_cut, fr.lightx[2] = k.live.light_floor, fr.lightx[3] = k.live.sun_alpha != 0 ? 1.0f : 0.0f;
        float probe_fx = k.live.probe_x, probe_fy = k.live.probe_y, pick_fx = 0.0f, pick_fy = 0.0f;
        const bool picking = glass::pick_pending(&pick_fx, &pick_fy);   // (glasspick=x,y: its pixel is the probe's until the instance under it is known)
        if (picking) probe_fx = pick_fx, probe_fy = pick_fy;
        glass::set_ray_mask(k.live.sun_cards == 1 ? 0x8f : k.live.sun_cards >= 2 ? 0x17 : 0x9f);   // (the scene counts what the choice leaves out)
        glass::set_probing(probe_fx >= 0.0f || (k.live.bright_log && k.live.emission));   // (the scene keeps what each instance is made from while the probe is on)
        k.probe_now[0] = probe_fx, k.probe_now[1] = probe_fy, k.probe_now[2] = picking ? 1.0f : 0.0f;
        fr.probe[0] = probe_fx >= 0.0f ? std::min(static_cast<int32_t>(probe_fx * static_cast<float>(v.width)), static_cast<int32_t>(v.width) - 1) : -1,
        fr.probe[1] = probe_fy >= 0.0f ? std::min(static_cast<int32_t>(probe_fy * static_cast<float>(v.height)), static_cast<int32_t>(v.height) - 1) : -1, fr.probe[2] = (k.live.emission && k.live.emis_measure ? 1 : 0) | (k.live.emis_tint ? 2 : 0), fr.probe[3] = k.live.sun_cards == 1 ? 0x8f : k.live.sun_cards == 2 ? 0x17 : k.live.sun_cards == 3 ? 0x117 : static_cast<int>(rt::temple::ray_mask(0x9f));   // (ours, not #727's: inside a building the shadow-only bits go, vk_rt_temple.h) (the mode's rays' instance mask: suncards; offscreen: bit 8 asks for the second ray)
        fr.scaled[0] = scale, fr.scaled[1] = sample_at[0], fr.scaled[2] = sample_at[1], fr.scaled[3] = split ? 2 : 0;
        for (int i = 0; i < 3; i++) fr.prev_eye[i] = k.prev_eye[i];
        fr.prev_eye[3] = k.live.motion_dist;
        fr.vol0[0] = k.vol.ran ? static_cast<float>(k.live.volume) : 0.0f, fr.vol0[1] = static_cast<float>(k.live.vol_steps), fr.vol0[2] = k.live.vol_cell, fr.vol0[3] = k.live.vol_gain, fr.vol1[0] = k.vol.known ? k.vol.c4[1] : 0.0f, fr.vol1[1] = k.live.vol_hit ? 1.0f : 0.0f;
        fr.mover[0] = k.live.movers ? 1.0f : 0.0f, fr.mover[1] = static_cast<float>(k.live.move_keep), fr.mover[2] = k.live.move_luma, fr.mover[3] = k.live.move_dist;
        fr.frame[0] = first_picture ? 0 : static_cast<int32_t>(k.acc_frames), fr.frame[1] = static_cast<int32_t>(memory), fr.frame[2] = (cube_view ? 1 : 0) | (show ? 2 : 0) | (dn_on ? 4 : 0) | ((k.runs & 1) != 0 ? 8 : 0) | (mask_view ? 16 : 0) | (guides.emission && k.live.emit_guide ? 32 : 0) | (k.live.pane_twin ? 64 : 0) | (emitters::sun_pass_on() ? 128 : 0), fr.frame[3] = static_cast<int32_t>(now & 0xffff);
        // the frame's two blocks: the full-size pass's, and the scaled indirect pass's (the same but for its kind)
        std::memcpy(k.frames_at + frame_offset(now, 0), &fr, sizeof fr);
        Frame fr_scaled = fr;
        fr_scaled.scaled[3] = 1;
        std::memcpy(k.frames_at + frame_offset(now, 1), &fr_scaled, sizeof fr_scaled);
        const auto bind = [&](Writes& w, uint32_t kind) {
            w.structure(tlas);
            w.sampled(k.point, depth);
            w.sampled(k.point, guides.normal);
            w.sampled(k.point, guides.albedo);
            w.sampled(k.point, guides.specular);
            w.stored(scene);
            w.stored(k.accum.view);
            w.storage_buffer(k.counters, static_cast<VkDeviceSize>(slot) * kCountersBytes, kCountersBytes);
            w.storage_buffer(k.calib, 0, VK_WHOLE_SIZE);
            w.sampled(k.linear, cube_view ? cube_view : k.dummy_cube_view);
            w.uniform_buffer(k.frames, frame_offset(now, kind), kFrameBytes);
            w.storage_buffer(have_list ? list.buffer : k.dummy, 0, have_list ? VK_WHOLE_SIZE : kDummyBytes);
            w.storage_buffer(have_grid ? list.grid : k.dummy, 0, have_grid ? VK_WHOLE_SIZE : kDummyBytes);
            w.storage_buffer(materials ? materials : k.dummy, 0, materials ? VK_WHOLE_SIZE : kDummyBytes);
            if (bits) w.storage_buffer(hit::table(), 0, VK_WHOLE_SIZE), w.storage_buffer(hit::bits(), 0, VK_WHOLE_SIZE);
            if (use_exact) w.storage_buffer(alphax::table(), 0, VK_WHOLE_SIZE);
            if (use_hit) w.storage_buffer(records, 0, VK_WHOLE_SIZE), w.storage_buffer(resids, 0, VK_WHOLE_SIZE);
            w.stored(k.sunh.view);   // (the sun's history)
            w.sampled(k.point, mask_view ? mask_view : guides.albedo);   // (the game's light mask, scene size: its red the game's occlusion; the albedo guide stands in where there is none, and the frame's bit says not to read it)
            w.sampled(k.point, k.vol.ran && k.vol_store.view ? k.vol_store.view : (k.vol_dummy.view ? k.vol_dummy.view : guides.albedo));   // (ours: the fog volume's store, or its stand-in)
            w.sampled(k.point, guides.emission ? guides.emission : guides.albedo);   // (ours, the EMISSION GUIDE: its image, or the albedo's as a stand-in; frame bit 32 says whether it is read)
        };
        const VkDescriptorSet second = use_hit ? bindless::set() : VK_NULL_HANDLE;
        const Pipe& pipe = use_exact ? k.hit_exact : use_hit ? k.hit : use_bounce ? k.bounce : k.main;
        {
            Writes w;
            bind(w, 0);
            GprofSpan timed(cmd, use_hit ? "rt path: the sun, the lights, the sky and a bounce (the game's textures)" : use_bounce ? "rt path: the sun, the lights, the sky and a bounce" : show ? "rt path: the sun, the lights and the sky on the guides" : "rt path: the guides' coverage and the calibration");
            run(cmd, pipe, w, v.width, v.height, nullptr, 0, second);
        }
        if (split) {
            // the indirect light at a scaled size (the full size at scale 1): one sample for each block, its pixels the guides of the block's sample pixel (rt_pt.comp scaled_pass); the full-size pass has stamped the covered pixels
            full_barrier(cmd, "barrier (rt path: the full-size pass, before the scaled one)");
            Writes w;
            bind(w, 1);
            GprofSpan timed(cmd, "rt path: the indirect light at a scaled size");
            run(cmd, pipe, w, scaled_w, scaled_h, nullptr, 0, second);
        }
    }
    full_barrier(cmd, "barrier (rt path: the pass, before the calibration)");
    if (k.live.emission && k.live.emis_measure && materials && make_pipe(k.slots, RT_PT_SLOTS_COMP_SPV, sizeof RT_PT_SLOTS_COMP_SPV, {kBuffer, kBuffer, kBuffer}, 0, "measured emission pass")) {
        // the measured emission: the frame's sums per material slot folded into the running means (rt_pt_slots.comp), 4096 threads
        Writes w;
        w.storage_buffer(k.calib, 0, VK_WHOLE_SIZE);
        w.storage_buffer(materials, 0, VK_WHOLE_SIZE);
        w.storage_buffer(k.counters, static_cast<VkDeviceSize>(slot) * kCountersBytes, kCountersBytes);
        GprofSpan timed(cmd, "rt path: the measured emission's means");
        run(cmd, k.slots, w, 64, 64, nullptr, 0);
        full_barrier(cmd, "barrier (rt path: the measured emission)");
    }
    bool nrd_ran = false;
    if (dn_on && use_nrd) {
        // denoise=2: the same two signals through the plug-in (vk_rt_nrd.cpp): its inputs, its dispatches, the albedos back
        nrd::Inputs ni;
        ni.cmd = cmd, ni.frame = now, ni.width = scaled_w, ni.height = scaled_h, ni.full_width = v.width, ni.full_height = v.height;
        ni.scale = scale, ni.offset[0] = sample_at[0], ni.offset[1] = sample_at[1], ni.sun_plane = split;
        pol::offset_jitter(scale, sample_at, ni.sample_jitter);
        ni.depth = depth, ni.guide_normal = guides.normal, ni.guide_albedo = guides.albedo, ni.guide_specular = guides.specular, ni.accum = k.accum.view, ni.scene = scene;
        ni.stamp_plane = (k.runs & 1) != 0 ? 5 : 1, ni.restart = why != pol::Reset::kNone || !(k.dn_last_ran && k.dn_engine == 2 && !(shown_again && k.camera_moved)), ni.view = static_cast<int>(k.live.view);
        ni.view_mat = v.view_mat, ni.proj = v.proj, ni.inv_view_proj = v.inv_view_proj, ni.eye = v.eye, ni.jitter = v.jitter;
        nrd_ran = nrd::run(ni);
        if (!nrd_ran) logf("vk: rt path: the plug-in's frame was not recorded: denoise=1 from the next frame");
    }
    if (dn_on && !use_nrd) {
        // D1: the two signals of this frame, to a picture: temporal pass, the filter's steps, composition (rt_pd.comp)
        const bool history_ok = k.dn_last_ran && k.dn_engine == 1 && !(shown_again && k.camera_moved);   // (the last run's histories are the frame before's, and the view is the one they are of)
        const struct Push {
            int32_t iter, step_width, par, cap, keep, reset, view, flags;
            float clamp_k, fade, sigma_l, sigma_z, sigma_n, virtual_rough, no_hit, dist_tol;
        } base{0, 1, static_cast<int32_t>(k.runs & 1), pd::cap_for(k.camera_moved, static_cast<int>(memory), k.dn), pd::keep_for(k.camera_moved, k.still_frames, k.dn), (why != pol::Reset::kNone || !history_ok) ? 1 : 0,
               static_cast<int32_t>(k.live.view), k.dn.virtual_motion ? 1 : 0, k.dn.clamp_k, static_cast<float>(k.dn.fade), k.dn.sigma_l, k.dn.sigma_z, k.dn.sigma_n, k.dn.virtual_rough, pol::kNoHit, k.live.motion_dist};
        static_assert(sizeof(Push) == 64, "rt_pd.comp's push constants");
        Writes w;
        w.sampled(k.point, guides.normal);
        w.sampled(k.point, guides.albedo);
        w.sampled(k.point, guides.specular);
        w.stored(k.accum.view);
        w.stored(k.hist.view);
        w.stored(k.mom.view);
        w.stored(k.filt.view);
        w.stored(scene);
        w.uniform_buffer(k.frames, frame_offset(now, 0), kFrameBytes);
        w.storage_buffer(k.counters, static_cast<VkDeviceSize>(slot) * kCountersBytes, kCountersBytes);
        {
            GprofSpan timed(cmd, "rt path denoiser: the temporal pass");
            run(cmd, k.pd_temporal, w, v.width, v.height, &base, sizeof base);
        }
        full_barrier(cmd, "barrier (rt path denoiser: the history)");
        for (int i = 0; i < k.dn.passes; i++) {
            Push step = base;
            step.iter = i, step.step_width = pd::atrous_step(i);
            GprofSpan timed(cmd, "rt path denoiser: the filter");
            run(cmd, k.pd_atrous, w, v.width, v.height, &step, sizeof step);
            full_barrier(cmd, "barrier (rt path denoiser: a filter step)");
        }
        Push done = base;
        done.iter = k.dn.passes;
        {
            GprofSpan timed(cmd, "rt path denoiser: the composition");
            run(cmd, k.pd_compose, w, v.width, v.height, &done, sizeof done);
        }
        full_barrier(cmd, "barrier (rt path denoiser: the picture)");
        k.dn_last_ran = true;
    } else {
        k.dn_last_ran = nrd_ran;
    }
    k.dn_engine = nrd_ran ? 2 : k.dn_last_ran ? 1 : 0, k.nrd_in_use = nrd_ran;
    if (late_use) {
        // the late layers: the last pass of the picture (rt_pt_late.comp)
        Writes w;
        w.stored(k.before.view), w.stored(k.after.view), w.stored(scene), w.stored(k.accum.view);
        w.storage_buffer(k.counters, static_cast<VkDeviceSize>(slot) * kCountersBytes, kCountersBytes);
        w.stored(guides.mark_surface ? guides.mark_surface : scene);   // (the surface layers' marker; the scene's own view stands in where there is none, and the rule is then off)
        w.stored(k.before_guide.view), w.stored(guides.albedo);   // (the albedo guide at the last copy and now: the pixels a guided draw painted after the copy)
        w.stored(guides.mark_writing ? guides.mark_writing : scene);   // (the depth-writing alpha layers' marker)
        const int32_t pc[6] = {static_cast<int32_t>(v.width), static_cast<int32_t>(v.height), (k.runs & 1) != 0 ? 5 : 1, static_cast<int32_t>(k.live.view), guides.mark_surface ? k.live.late_surface : 0, k.live.late_guide && k.late_guide_copied ? 1 : 0};
        GprofSpan timed(cmd, "rt path: the late layers' change taken over");
        run(cmd, k.late_pass, w, v.width, v.height, pc, sizeof pc);
        full_barrier(cmd, "barrier (rt path: the late layers)");
    }
    k.runs++;
    {
        Writes w;
        w.storage_buffer(k.counters, static_cast<VkDeviceSize>(slot) * kCountersBytes, kCountersBytes);
        w.storage_buffer(k.calib, 0, 64);
        const struct {
            float pct, knob;
            uint32_t min_pixels, pad;
        } pc{k.live.calpct, k.live.factor, pol::kMinPixels, 0};
        GprofSpan timed(cmd, "rt path: the calibration");
        Pipe& med = k.median;
        if (!w.overflow) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, med.pipeline);
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, med.layout, 0, w.n, w.w);
            vkCmdPushConstants(cmd, med.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
            vkCmdDispatch(cmd, 1, 1, 1);
        }
    }
    // the colour's luminance just before the fog's composite: after our pass, so that the composite's effect is measured on the same image (before and after)
    if (sampled) luma_pass(cmd, k, scene, depth, slot, pol::kCntFogBefore, "rt path: the colour's luminance before the fog");
    texture_written(color);   // (no reason: the lit draw that drew it noted its page map, under the ParLock or in the dry pass; this hook holds no ParLock)
    full_barrier(cmd, "barrier (rt path: the colour and the calibration)");   // (the lantern lights' pass and the fog's composite read the colour, the next frame's pass the calibration)
    if (show) k.acc_frames = std::min(k.acc_frames + 1, static_cast<uint32_t>(k.live.cap));
    if (show && k.live.lights && (have_list || have_grid)) k.lights_picture = now, k.di_aside++;   // (this frame's picture has the lights: the lantern lights' pass stands aside)
    if (!k.told_lights) {
        k.told_lights = true;
        logf("vk: rt path: the lights: %s; %u game lamps in the list%s, %u lights in the grid%s; the reservoir has %d candidates; a light of ours is in the picture's units (x %.4f), a game's lamp in the light block's like the sun (times the factor); "
             "the lantern lights' pass stands aside on the frames the picture shows (it would add the same light on top)",
             k.live.lights ? "on" : "off", k.game_lamps, have_list ? "" : " (no list)", k.grid_lights, have_grid ? "" : " (no grid)", k.live.cands, static_cast<double>(rt_di::kInjectScale));
    }
    std::memcpy(k.probe_at[slot], k.probe_now, sizeof k.probe_now);
    k.written[slot] = sampled ? now : 0;   // (only a sampled frame is logged: its luminance sums are made)
    k.frames_run++;
    // the fog's effect is measured at the first draw into the scene after the composite
    k.after_pending = sampled, k.luma_color = color, k.luma_level = at.color_level[0], k.luma_layer = at.color_layer[0], k.fog_frame = now;
}

bool replaces_lanterns() {
    if (!wanted()) return false;
    State& k = st();
    return k.lights_picture == texture_frame_no();
}

void after_draw(VkCommandBuffer cmd, const Program& p, const DrawTargets& at) {
    if (!wanted()) return;
    State& k = st();
    const uint64_t now = texture_frame_no();
    if (!k.after_pending || k.fog_frame != now || p.key == kFog) return;
    std::lock_guard lk(k.mu);
    if (!k.after_pending || !k.ready || !scene_sized(at) || at.color[0] != k.luma_color) return;
    k.after_pending = false;
    const View& v = view();
    const VkImageView scene = game_view(k, k.luma_color, VK_IMAGE_ASPECT_COLOR_BIT, k.luma_level, k.luma_layer);
    const VkImageView depth = v.depth ? game_view(k, v.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0) : VK_NULL_HANDLE;
    if (!scene || !depth) return;
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    full_barrier(cmd, "barrier (rt path: after the fog's composite)");
    luma_pass(cmd, k, scene, depth, static_cast<uint32_t>(now % pol::kSlots), pol::kCntFogAfter, "rt path: the colour's luminance after the fog");
    full_barrier(cmd, "barrier (rt path: the luminance after the fog)");
}

}  // namespace mkwvk::rt::path

namespace mkwvk::rt {
void pt_note_draw(const NvnState& s, const Program& p) { path::note_draw(s, p); }
bool refl_draw_skipped(const NvnState& s, const Program& p, const DrawTargets& at) { return pt_on() && !reflbuf::wanted() && path::reflection_skipped(s, p, at); }   // (vk_rt.h: the hook vk_draw.cpp calls)   // (vk_rt.h: the hook vk_draw.cpp calls)
}  // namespace mkwvk::rt

// ---- the water's game lighting taken out: a water program's variant (rt_water_spirv.h), chosen at the draw (vk_draw.cpp) ----
namespace mkwvk::rt {
namespace {
struct WaterCount {
    uint64_t patched = 0, game = 0;
    std::string why;   // (why the game's lighting was drawn, the last reason)
};
std::mutex water_mu;
std::map<uint64_t, WaterCount> water_counts;   // (by program, since the last status)
std::map<uint64_t, std::string> water_made;
struct WaterVar {   // (the variant of a water program, by its key: beside the Program, not in it (its size is in the translator's stamp, nor in NvnState, whose file is))
    VkShaderModule module = VK_NULL_HANDLE;
    bool failed = false;   // (its pipeline was refused: the program's own module is drawn from then on)
};
std::map<uint64_t, WaterVar> water_vars;
std::unordered_set<uint64_t> water_seen;   // (the fragment programs the water rule has been asked of)
    // (by program: what the patch found, or why none)
uint64_t water_frame0 = 0;
}  // namespace

bool water_module(Program& p, Stage& st, const std::vector<uint32_t>& spirv) {
    // (RX_VK_RT_WATER_RULE=0|1|2: 0 no water variant at all, 1 the three programs named first only, 2 (default) every program of the water's kind by the rule; the same in the preparation and in play)
    static const int water_rule = getenv("RX_VK_RT_WATER_RULE") ? std::clamp(std::atoi(getenv("RX_VK_RT_WATER_RULE")), 0, 2) : 2;
    if (water_rule == 0 || !path::wanted() || st.vk_stage != VK_SHADER_STAGE_FRAGMENT_BIT) return false;
    {
        std::lock_guard lk(water_mu);
        if (!water_seen.insert(p.key).second) {   // (looked at already: by another Program of the key, or the cache's read and the translation both)
            const auto v = water_vars.find(p.key);
            return v != water_vars.end() && v->second.module != VK_NULL_HANDLE;
        }
    }
    rt_water_spirv::Report r;
    std::vector<uint32_t> out;
    char text[260];
    static const bool zero_ambient = getenv("RX_VK_RT_WATER_AMBIENT") && std::atoi(getenv("RX_VK_RT_WATER_AMBIENT")) != 0;   // (the baked ambient's loads zero too: off, it carries the reflection's weight)
    const bool patched_ok = rt_water_spirv::patch(spirv, out, &r, zero_ambient);
    if (water_rule == 1 ? !rt_water_spirv::is_water_key(p.key) : !rt_water_spirv::is_water_program(p.key, r, guides_no_diffuse(p.key))) return false;   // (not a water program: its draws are not told)
    if (!patched_ok) {
        std::snprintf(text, sizeof text, "left on the game's lighting: %s", r.why.c_str());
    } else if (const VkShaderModule m = make_module(out, p.key, nullptr)) {
        {
            std::lock_guard lk(water_mu);
            water_vars[p.key].module = m;
        }
        const bool whole = r.diffuse && r.lights && r.sun;
        std::snprintf(text, sizeof text, "%s: its game lighting made zero in a variant: %u loads of the diffuse scale, %u of the light count, %u of the sun's colour, %u of the baked ambient (kept unless RX_VK_RT_WATER_AMBIENT=1: the game weighs its reflection by it)%s", whole ? "patched" : "patched in part", r.diffuse, r.lights, r.sun, r.ambient,
                      whole ? "" : " (a term not found stays the game's)");
    } else {
        std::snprintf(text, sizeof text, "left on the game's lighting: the patched module was not made");
    }
    {
        std::lock_guard lk(water_mu);
        water_made[p.key] = text;
    }
    logf("vk: rt water: program %016llx %s (the patch has not been through spirv-val)", static_cast<unsigned long long>(p.key), text);
    return water_variant(p) != VK_NULL_HANDLE;
}

/// (the mark on a state copy: the field of a compute push's length, which a draw does not read, in a value no push has; a pipeline built on a worker takes it with its copy of the state)
constexpr uint32_t kWaterMark = 0x77617465u;
void water_mark(NvnState& s) { s.cs_push_n = kWaterMark; }
bool water_marked(const NvnState& s) { return s.cs_push_n == kWaterMark; }
VkShaderModule water_variant(const Program& p) {
    std::lock_guard lk(water_mu);
    const auto v = water_vars.find(p.key);
    return v == water_vars.end() ? VK_NULL_HANDLE : v->second.module;
}

bool water_choice(const Program& p) {
    std::lock_guard lk(water_mu);
    if (!water_made.count(p.key)) return false;   // (not a water program: the rule found none of the water's lighting in it, or it was not asked yet)
    WaterCount& c = water_counts[p.key];
    const WaterVar& var = water_vars[p.key];
    if (!var.module) return c.game++, c.why = "no variant: the patch found nothing or was not made", false;
    if (var.failed) return c.game++, c.why = "the driver refused the variant's pipeline", false;
    if (!path::water_mode_now()) return c.game++, c.why = !path::wanted() ? "the path-traced mode is off" : opts.rt_pt_water != 0 ? "the Path tracing: water row says the game's lighting" : hidden(mode(), opts.rt_shown) ? "the picture is hidden (F8)" : "waterlight=0", false;
    return c.patched++, true;
}

void water_failed(const Program& p, int r) {
    {
        std::lock_guard lk(water_mu);
        WaterVar& v = water_vars[p.key];
        if (v.failed) return;
        v.failed = true;
    }
    logf("vk: rt water: the patched variant of program %016llx was refused by the driver (%d): the game's own program is drawn from now on", static_cast<unsigned long long>(p.key), r);
}

bool program_patched(const Program& p) { return p.rt_gi || p.rt_refl || p.rt_lamp || p.rt_guide || water_variant(p) != VK_NULL_HANDLE; }

void precompile_report(size_t notes, size_t patched) {
    logf("vk: precompile: the mode's pipelines: %zu of the %zu graphics notes are of programs the path-traced mode patched (guides, reflection, lamp or GI lookup, a water variant); %s", patched, notes,
         patched ? "the preparation had the mode in its environment (RX_VK_RT with bit 64): their pipelines are built here, other ones in the pipeline cache than the game's own (keyed by the module's code)"
                 : "none: this preparation had no mode in its environment, so the mode's pipelines (every lit program's, the water's) are made at first sight in play; prepare with RX_VK_RT=72 in the environment to have them");
}

void precompile_variants_report(size_t built) {
    logf("vk: precompile: %zu water variants built (the mode's lighting, under their own keys)", built);
}

/// The status's water lines (each its own line, with its prefix): the programs DRAWN since the last status, one line each with their draws a frame with the variant and with the game's lighting and why; and, once and again when it grows,
/// the list of every program the rule patched
std::string water_report() {
    std::lock_guard lk(water_mu);
    const uint64_t now = texture_frame_no();
    const uint64_t frames = now > water_frame0 ? now - water_frame0 : 1;
    water_frame0 = now;
    std::string out;
    static size_t listed = 0;
    for (const auto& kv : water_counts) water_made.try_emplace(kv.first, "no variant made yet (the program's module has not been through the patch)");   // (a water draw of a program the patch never saw is told too)
    if (water_made.size() != listed) {
        listed = water_made.size();
        std::string keys;
        char b[40];
        for (const auto& kv : water_made) {
            std::snprintf(b, sizeof b, "%s%016llx", keys.empty() ? "" : " ", static_cast<unsigned long long>(kv.first));
            keys += b;
            if (keys.size() > 800) out += "vk: rt path: the water programs the rule took (" + std::to_string(listed) + " in all, each with its variant or why not in the log's rt water lines): " + keys + "\n", keys.clear();
        }
        if (!keys.empty()) out += "vk: rt path: the water programs the rule took (" + std::to_string(listed) + " in all, each with its variant or why not in the log's rt water lines): " + keys + "\n";
    }
    for (const auto& [key, c] : water_counts) {
        char b[420];
        std::snprintf(b, sizeof b, "vk: rt path: the water, program %016llx: %.1f draws a frame with the patched variant, %.1f with the game's lighting%s%s\n", static_cast<unsigned long long>(key), static_cast<double>(c.patched) / static_cast<double>(frames),
                      static_cast<double>(c.game) / static_cast<double>(frames), c.game ? " (" : "", c.game ? (c.why + ")").c_str() : "");
        out += b;
    }
    water_counts.clear();
    if (!out.empty()) out.pop_back();   // (the last newline: the status adds its own)
    return out;
}
}  // namespace mkwvk::rt
