// Ray-traced lamp shadows (vk_rt.h, RX_VK_RT bit 16): the game's lamps, lanterns, torches and spots light the world with no shadow of
// their own (docs/ray-tracing.md, Lamp shadows: the lit programs' light loop applies every lamp the cluster list names, and there is
// no shadow map or visibility term in it). A ray is traced inside those programs, once for each lamp a pixel is lit by, from the
// pixel's place to the lamp's, and what it finds multiplies that lamp's colour: the whole of its diffuse, specular and translucency,
// and nothing of the sun's.
//
// THE WAY IN. rt_lamp_spirv.h finds, in a lit fragment module, the lamp path of the loop (lamp_find), links
// shaders/rt_lamp_visibility.frag's function into the module and calls it at the path's end (lamp_patch), with the lamp's position
// (read from the game's own list, the record's words 8..10), the surface's and whether the record is a light; the three colour
// phis' lamp operands are scaled by what it returns. lamps_patch_fragment does that where the module is made from the program
// cache (vk_progcache.cpp, after gi's and the reflections'): a module can carry all three. Nothing of the shader translator is
// touched, so its stamp and every kept program stay as they are. A module of no lamp loop (about half of them), of another light
// kind or of a shape the recogniser does not know is left as it is, and counted by the reason.
// On a device with no opacity micromaps and RX_VK_RT_ALPHA=1 the function is its ALPHA build (rt_alpha.glsl): its set has two storage
// buffers more, rt::hit's table and bits (bindings 2 and 3, as the reflections' 6 and 7), the rays take the cut classes and the loop
// confirms a candidate only where the baked bits say solid. A frame in which the buffers are not made yet traces nothing.
// What the function reads is a descriptor set of those programs (lamps_set_layout, lamps_bind_set: the set after gi's and the
// reflections', at most the device's maxBoundDescriptorSets; a program that would need more is left alone): the frame's block
// (the camera, the ray's offsets, the mask) and the scene's top level. For a draw into anything but the scene's colour, and while
// the Ray tracing: show row says the game's own picture, the block says "off" and the answer is 1: the game's light.
//
// THE FRAME. Before the first lit draw into the scene's colour that has the patch: the top level (rt::scene_tlas) and the frame's block.
//
// SWITCHES (read once; all need RX_VK_RT's bit 16):
//   RX_VK_RT_LAMPS_BIAS=<m>        where a ray starts, along the ray, metres (0.04). No geometric normal is known in the lit programs:
//   RX_VK_RT_LAMPS_BIAS_VIEW=<m>   the start also moves this much per metre of the surface's distance from the camera (0.003), and
//   RX_VK_RT_LAMPS_BIAS_RAY=<m>    this much per metre of the ray's length (0.01), up to
//   RX_VK_RT_LAMPS_BIAS_MAX=<m>    this many metres (0.6). Too little: surfaces shadow themselves (speckle, banding); too much: a
//                                  contact's shadow is cut off at the foot of what casts it
//   RX_VK_RT_LAMPS_STOP=<m>        where a ray ends, metres short of the lamp (0.15): a lantern is a sphere of radius 0.1 in the game's
//   RX_VK_RT_LAMPS_STOP_SHARE=<x>  list, inside its own housing, which must not shadow it; and this share of the ray's length more (0)
//   RX_VK_RT_LAMPS_LENGTH=<m>      the longest ray (100): a lamp further from a pixel than this is not shadowed
//   RX_VK_RT_LAMPS_MASK=<n>        the rays' instance mask (151, as the reflections': vk_rt.h's kOpaque | kCutout | kSkinned |
//                                  kFoliage | kCaster; the cut classes (kCutout, kFoliage, kCascade) are taken out where the device has no
//                                  opacity micromaps, as for the sun's and the reflections' rays: a cut card would shadow whole; they stay
//                                  where the rays test the cut-outs' baked bits, RX_VK_RT_ALPHA=1: the foliage, the fences, the lanterns'
//                                  housings and the characters' hair cast then)
//   RX_VK_RT_LAMPS_CUTS=1          a test, for a device with neither: the cut classes stay in the mask. What the scene has as cut-outs
//                                  casts then (the characters' hair and straps, the lanterns' housings, banners, fences: their bodies are
//                                  kSkinned and cast either way), and a cut card shadows whole
//   RX_VK_RT_LAMPS_FAIRY=<0|1|2>   the fairy that follows the player (record type 100) is shadowed too (0): her light stays the game's
//                                  own, unshadowed, as every volume-shaped light's (types above 100); shadowed, she puts the shadows of
//                                  everything around the player over the lanterns' own. 2, a test: her light is off where the patch is
//   RX_VK_RT_LAMPS_FORCE=<0-1>     a test: every lamp's light multiplied by this, no ray (0: all lamps dark where the patch is, 1: as the
//                                  game): the proof that the patch is in the picture
//   RX_VK_RT_LAMPS_CAMERA=1        a test: positions are camera-relative, the camera is added to both before the ray
//   RX_VK_RT_LAMPS_CTL=<file>      the same while the game runs: the file is read once a frame, its words are off | on, bias=, biasview=,
//                                  biasray=, biasmax=, stop=, stopshare=, length=, mask=, cuts=<0|1>, fairy=<0|1|2>, force=<0-1 or -1 none>, camera=<0|1>
//                                  and, ours, not #727's: marks=<0|1> (the Lamps picture marks every light: RX_VK_RT_SHOW_MARKS), list=<n> (the emitter lights'
//                                  full list every n-th frame: RX_VK_RT_EMITTER_LIST)
// Off and free without the bit: no module is changed, no set made, and each hook is one load.
#include "vk_rt.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "rt_lamp_spirv.h"
#include "rt_lamps_policy.h"
#include "rt_toggle.h"   // (the Ray tracing: show row and its key)
#include "vk_menu.h"
#include "vk_rt_hit.h"
#include "vk_rt_emitters.h"   // (ours, not #727's: the control file's `list=`)
#include "vk_rt_show.h"   // (LampRules: the Ray tracing: view row's Lamps picture traces with these rules)
#include "vk_shader.h"
#include "vk_texture.h"

#include "shaders/rt_lamp_visibility_alpha_frag_spv.h"
#include "shaders/rt_lamp_visibility_basic_frag_spv.h"
#include "shaders/rt_lamp_visibility_frag_spv.h"

#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt {
namespace {

float env_float(const char* name, float otherwise, float lo, float hi) {
    const char* e = getenv(name);
    return std::clamp(e && *e ? static_cast<float>(atof(e)) : otherwise, lo, hi);
}
int env_int(const char* name, int otherwise, int lo, int hi) {
    const char* e = getenv(name);
    return std::clamp(e && *e ? atoi(e) : otherwise, lo, hi);
}

struct Tune {
    float bias = env_float("RX_VK_RT_LAMPS_BIAS", 0.04f, 0.0f, 10.0f);
    float bias_view = env_float("RX_VK_RT_LAMPS_BIAS_VIEW", 0.003f, 0.0f, 1.0f);
    float bias_ray = env_float("RX_VK_RT_LAMPS_BIAS_RAY", 0.01f, 0.0f, 1.0f);
    float bias_max = env_float("RX_VK_RT_LAMPS_BIAS_MAX", 0.6f, 0.0f, 100.0f);
    float stop = env_float("RX_VK_RT_LAMPS_STOP", 0.15f, 0.0f, 100.0f);
    float stop_share = env_float("RX_VK_RT_LAMPS_STOP_SHARE", 0.0f, 0.0f, 1.0f);
    float length = env_float("RX_VK_RT_LAMPS_LENGTH", 100.0f, 0.1f, 10000.0f);
    int mask = env_int("RX_VK_RT_LAMPS_MASK", kOpaque | kCutout | kSkinned | kFoliage | kCaster, 1, 255);
    int cuts = env_int("RX_VK_RT_LAMPS_CUTS", 0, 0, 1);
    int fairy = env_int("RX_VK_RT_LAMPS_FAIRY", 0, 0, 2);
    float force = env_float("RX_VK_RT_LAMPS_FORCE", -1.0f, -1.0f, 1.0f);
    int camera = env_int("RX_VK_RT_LAMPS_CAMERA", 0, 0, 1);
    int marks = env_int("RX_VK_RT_SHOW_MARKS", 0, 0, 1);   // (ours, not #727's: the Lamps picture marks the lights, vk_rt_show.cpp)
    bool off = false;
};
Tune& tune_now() {
    static Tune t;
    return t;
}
const Tune& tune() { return tune_now(); }
bool lamps_on() { return (mode() & kLamp) != 0; }
/// The game's own picture: the control file's off, or the Ray tracing: show row (rt_toggle.h)
bool off() { return tune().off || hidden(mode(), opts.rt_shown); }

/// The rays' instance mask: without opacity micromaps the cut classes would hit as whole triangles, so they go (kept by the test
/// switch RX_VK_RT_LAMPS_CUTS, and where the rays test the cut-outs' baked bits themselves: rt::scene_alpha())
uint32_t ray_mask(int mask) {
    return rt_lamps::ray_mask(static_cast<uint32_t>(mask), scene_cuts() || tune().cuts != 0, scene_alpha(), static_cast<uint32_t>(kCutout | kFoliage | kCascade),
                              static_cast<uint32_t>(kOpaque | kSkinned));
}

/// RX_VK_RT_LAMPS_CTL=<file>: the file's words over the switches, once a frame (a test's: nothing is read without it)
void read_ctl() {
    static const char* const path = getenv("RX_VK_RT_LAMPS_CTL");
    if (!path || !*path) return;
    char text[256]{};
    FILE* f = fopen(path, "rb");
    if (!f) return;
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    static std::string last;
    if (last == std::string(text, n)) return;
    last.assign(text, n);
    Tune& t = tune_now();
    static const char* const gaps = " \r\n\t";
    for (char* w = strtok(text, gaps); w; w = strtok(nullptr, gaps)) {
        const auto value = [&](const char* name) -> const char* {
            const size_t l = strlen(name);
            return !strncmp(w, name, l) && w[l] == '=' ? w + l + 1 : nullptr;
        };
        const char* v;
        if (!strcmp(w, "off")) t.off = true;
        else if (!strcmp(w, "on")) t.off = false;
        else if ((v = value("bias"))) t.bias = std::clamp(static_cast<float>(atof(v)), 0.0f, 10.0f);
        else if ((v = value("biasview"))) t.bias_view = std::clamp(static_cast<float>(atof(v)), 0.0f, 1.0f);
        else if ((v = value("biasray"))) t.bias_ray = std::clamp(static_cast<float>(atof(v)), 0.0f, 1.0f);
        else if ((v = value("biasmax"))) t.bias_max = std::clamp(static_cast<float>(atof(v)), 0.0f, 100.0f);
        else if ((v = value("stop"))) t.stop = std::clamp(static_cast<float>(atof(v)), 0.0f, 100.0f);
        else if ((v = value("stopshare"))) t.stop_share = std::clamp(static_cast<float>(atof(v)), 0.0f, 1.0f);
        else if ((v = value("length"))) t.length = std::clamp(static_cast<float>(atof(v)), 0.1f, 10000.0f);
        else if ((v = value("mask"))) t.mask = std::clamp(atoi(v), 1, 255);
        else if ((v = value("cuts"))) t.cuts = std::clamp(atoi(v), 0, 1);
        else if ((v = value("fairy"))) t.fairy = std::clamp(atoi(v), 0, 2);
        else if ((v = value("force"))) t.force = std::clamp(static_cast<float>(atof(v)), -1.0f, 1.0f);
        else if ((v = value("camera"))) t.camera = std::clamp(atoi(v), 0, 1);
        else if ((v = value("marks"))) t.marks = std::clamp(atoi(v), 0, 1);   // (ours, not #727's: the Lamps picture's marks)
        else if ((v = value("list"))) emitters::set_list_every(static_cast<uint32_t>(std::clamp(atoi(v), 0, 10000000)));   // (ours, not #727's: the full list of the emitter lights, vk_rt_emitters.h)
    }
    logf("vk: rt lamps: switches now: %s, bias %.3f + %.4f per m of view + %.3f per m of ray, at most %.2f, stop %.3f + %.3f of the ray, "
         "length %.0f, mask %d (the rays' %d), cuts %d, fairy %d, force %.2f, camera-relative %d, marks %d",
         t.off ? "off" : "on", t.bias, t.bias_view, t.bias_ray, t.bias_max, t.stop, t.stop_share, t.length, t.mask, static_cast<int>(ray_mask(t.mask)),
         t.cuts, t.fairy, t.force, t.camera, t.marks);
}

/// rt_lamp_visibility.frag's frame block (std140)
struct FrameBlock {
    float eye[4];     // (xyz: the camera; w: 1 when this draw traces)
    float bias[4];    // (x, per metre of view, per metre of ray, most)
    float stop[4];    // (x metres, y share, z the longest ray, w the forced answer or -1)
    int32_t flags[4]; // (the mask, camera-relative, the frame, the fairy: 0 the game's own light, 1 shadowed too, 2 off)
};
// (a slot a frame, in turn: a frame's is read after later ones are written. Slot 0 stays zero: "off", for every draw that is not
// into the scene's colour)
constexpr uint32_t kBlockSlots = 17, kBlockStride = 256, kSets = 16;
static_assert(sizeof(FrameBlock) <= kBlockStride);

constexpr int kReasons = static_cast<int>(rt_lamp_spirv::Reason::kCount);

struct State {
    std::mutex mu;
    bool tried = false, ready = false;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;   // (the lit programs' set of ours: rt_lamp_spirv::kBindings bindings)
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set_none = VK_NULL_HANDLE, sets[kSets]{};
    VkBuffer block = VK_NULL_HANDLE;
    VmaAllocation block_memory = nullptr;
    uint8_t* block_at = nullptr;
    uint32_t block_slot = 0;
    uint32_t set_turn = 0;
    VkDescriptorSet set_scene = VK_NULL_HANDLE;
    VkAccelerationStructureKHR named_tlas = VK_NULL_HANDLE;   // (what set_scene holds)
    VkBuffer named_table = VK_NULL_HANDLE, named_bits = VK_NULL_HANDLE;   // (and, in the ALPHA build, its two storage buffers)
    // the frame
    uint64_t frame = ~0ull;
    bool asked = false, prepared = false;
    uint32_t block_offset = 0;   // (this frame's slot of the block, for the set's dynamic offset)
    Texture* scene = nullptr;    // (the scene's colour target: where most of the frame before's lit draws went)
    uint32_t scene_id = 0;
    rt_lamps::SceneVotes votes;
    // the log
    std::atomic<int64_t> modules{0}, patched{0}, refused[kReasons]{};
    int told = 0;
    uint32_t lit_draws = 0, bound = 0;
};
State& st() {
    static State& s = *new State;
    return s;
}

/// The function tests the cut-outs' baked bits in its rays' loop (a device with no micromaps, RX_VK_RT_ALPHA=1): its set has two
/// storage buffers more, rt::hit::table() and rt::hit::bits()
bool alpha_build() { return !scene_cuts() && scene_alpha(); }

/// The function's compiled module: the build with the opacity micromap extension on a device that has it (the scene cuts cards with
/// it), the one with the baked bits where the device has none and they are asked for, the plain one otherwise: a module with that
/// capability is invalid on a device without the extension
const rt_lamp_spirv::Visibility& visibility() {
    static const rt_lamp_spirv::Visibility full(RT_LAMP_VISIBILITY_FRAG_SPV, sizeof RT_LAMP_VISIBILITY_FRAG_SPV / 4);
    static const rt_lamp_spirv::Visibility alpha(RT_LAMP_VISIBILITY_ALPHA_FRAG_SPV, sizeof RT_LAMP_VISIBILITY_ALPHA_FRAG_SPV / 4);
    static const rt_lamp_spirv::Visibility basic(RT_LAMP_VISIBILITY_BASIC_FRAG_SPV, sizeof RT_LAMP_VISIBILITY_BASIC_FRAG_SPV / 4);
    return scene_cuts() ? full : alpha_build() ? alpha : basic;
}

/// The lit programs' set of ours (k.mu held): made on its own, as a program's layout may be made before any draw
bool make_set_layout(State& k) {
    if (k.set_layout) return true;
    const VkShaderStageFlags f = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorSetLayoutBinding b[rt_lamp_spirv::kAlphaBindings] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, f, nullptr},
                                                                          {1, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, f, nullptr},
                                                                          {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, f, nullptr},
                                                                          {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, f, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = alpha_build() ? rt_lamp_spirv::kAlphaBindings : rt_lamp_spirv::kBindings, li.pBindings = b;
    return vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &k.set_layout) == VK_SUCCESS;
}

/// A set's bindings written: the block and the top level, and in the ALPHA build the table and the bits. A null top level (or buffer)
/// is the device's null descriptor (a ray then meets nothing, a record reads zero): make_once refuses a device without it
void write_set(State& k, VkDescriptorSet set, VkAccelerationStructureKHR tlas, VkBuffer table, VkBuffer bits) {
    const VkDescriptorBufferInfo block{k.block, 0, sizeof(FrameBlock)};
    VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    as.accelerationStructureCount = 1, as.pAccelerationStructures = &tlas;
    const VkDescriptorBufferInfo alpha_table{table, 0, VK_WHOLE_SIZE}, alpha_bits{bits, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[rt_lamp_spirv::kAlphaBindings]{};
    for (VkWriteDescriptorSet& x : w) x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, x.dstSet = set, x.descriptorCount = 1;
    w[0].dstBinding = 0, w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, w[0].pBufferInfo = &block;
    w[1].dstBinding = 1, w[1].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, w[1].pNext = &as;
    w[2].dstBinding = 2, w[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[2].pBufferInfo = &alpha_table;
    w[3].dstBinding = 3, w[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[3].pBufferInfo = &alpha_bits;
    vkUpdateDescriptorSets(dev.device, alpha_build() ? rt_lamp_spirv::kAlphaBindings : rt_lamp_spirv::kBindings, w, 0, nullptr);
}

/// The pool, the sets and the block (k.mu held)
bool make_once(State& k) {
    if (k.tried) return k.ready;
    k.tried = true;
    if (!dev.null_descriptor) return logf("vk: rt lamps: no null descriptors on this device: off"), false;
    if (!make_set_layout(k)) return logf("vk: rt lamps: the set layout was not made: off"), false;
    const uint32_t sets = kSets + 1;
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, sets}, {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, sets},
                                          {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * sets}};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets = sets, pc.poolSizeCount = alpha_build() ? 3 : 2, pc.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev.device, &pc, nullptr, &k.pool) != VK_SUCCESS) return logf("vk: rt lamps: no descriptor pool: off"), false;
    VkDescriptorSetLayout layouts[kSets + 1];
    VkDescriptorSet made[kSets + 1]{};
    for (VkDescriptorSetLayout& l : layouts) l = k.set_layout;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = k.pool, ai.descriptorSetCount = sets, ai.pSetLayouts = layouts;
    if (vkAllocateDescriptorSets(dev.device, &ai, made) != VK_SUCCESS) return logf("vk: rt lamps: no descriptor sets: off"), false;
    k.set_none = made[kSets];
    for (uint32_t i = 0; i < kSets; i++) k.sets[i] = made[i];
    void* at = nullptr;
    if (!create_buffer(static_cast<uint64_t>(kBlockSlots) * kBlockStride, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, k.block, k.block_memory, &at) || !at)
        return logf("vk: rt lamps: no frame block: off"), false;
    k.block_at = static_cast<uint8_t*>(at);
    std::memset(k.block_at, 0, static_cast<size_t>(kBlockSlots) * kBlockStride);
    write_set(k, k.set_none, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE);   // (a ray meets nothing: and the block says off)
    const Tune& t = tune();
    logf("vk: rt lamps: on: a ray from a lit pixel to each lamp that lights it, start %.3f m + %.4f per m of view + %.3f per m of ray (at most "
         "%.2f), stopping %.3f m short of the lamp, at most %.0f m, mask %d, fairy %s%s, cut-outs %s; the function is in %lld fragment modules (of %lld read from the "
         "program cache), device limit of %u bound sets",
         t.bias, t.bias_view, t.bias_ray, t.bias_max, t.stop, t.length, static_cast<int>(ray_mask(t.mask)),
         t.fairy == 2 ? "OFF" : t.fairy ? "shadowed" : "unshadowed", t.force >= 0.0f ? ", FORCED" : "",
         scene_cuts() ? "by micromaps" : alpha_build() ? "by baked bits" : "none (the cut classes are out of the rays)",
         static_cast<long long>(k.patched.load()), static_cast<long long>(k.modules.load()), dev.props.limits.maxBoundDescriptorSets);
    return k.ready = true;
}

bool scene_sized(const DrawTargets& at) {
    const View& v = view();
    return at.n && at.color[0] && at.color_format[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && v.valid && v.frame == texture_frame_no() &&
           at.width == v.width && at.height == v.height;
}

/// This frame's set and block (k.mu held), before the first lit draw into the scene. 1: made; 0: none this frame (the lit programs then
/// bind the "off" set, and the light is the game's own)
int prepare(VkCommandBuffer cmd, State& k) {
    const View& v = view();
    const uint64_t now = texture_frame_no();
    if (!v.valid || v.frame != now || v.width < 64 || v.height < 64) return 0;
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    if (!make_once(k)) return 0;
    const VkAccelerationStructureKHR tlas = scene_tlas(cmd);   // (its builds are recorded here; it ends with a full barrier)
    if (!tlas) return 0;
    // (the ALPHA build reads the table and the bits, made by the top level's flush just now: before the first, no ray this frame)
    const VkBuffer table = alpha_build() ? hit::table() : VK_NULL_HANDLE, bits = alpha_build() ? hit::bits() : VK_NULL_HANDLE;
    if (alpha_build() && (!table || !bits)) return 0;
    if (tlas != k.named_tlas || table != k.named_table || bits != k.named_bits || !k.set_scene) {
        k.set_turn = (k.set_turn + 1) % kSets;
        k.set_scene = k.sets[k.set_turn], k.named_tlas = tlas, k.named_table = table, k.named_bits = bits;
        write_set(k, k.set_scene, tlas, table, bits);
    }
    const Tune& t = tune();
    FrameBlock fb{};
    for (int i = 0; i < 3; i++) fb.eye[i] = v.eye[i];
    fb.eye[3] = 1.0f;
    fb.bias[0] = t.bias, fb.bias[1] = t.bias_view, fb.bias[2] = t.bias_ray, fb.bias[3] = t.bias_max;
    fb.stop[0] = t.stop, fb.stop[1] = t.stop_share, fb.stop[2] = t.length, fb.stop[3] = t.force;
    fb.flags[0] = static_cast<int32_t>(ray_mask(t.mask)), fb.flags[1] = t.camera, fb.flags[2] = static_cast<int32_t>(now & 0xffff), fb.flags[3] = t.fairy;
    k.block_slot = k.block_slot % (kBlockSlots - 1) + 1;   // (1 .. kBlockSlots - 1: slot 0 is "off")
    k.block_offset = k.block_slot * kBlockStride;
    std::memcpy(k.block_at + k.block_offset, &fb, sizeof fb);
    if (k.told < 3) {
        k.told++;
        logf("vk: rt lamps: frame %llu: %ux%u, camera %.2f %.2f %.2f, mask %d, %u lit draws so far this frame",
             static_cast<unsigned long long>(now), v.width, v.height, v.eye[0], v.eye[1], v.eye[2], fb.flags[0], k.lit_draws);
    }
    return 1;
}

std::string refusals(const State& k) {
    std::string s;
    char t[96];
    for (int i = 1; i < kReasons; i++) {
        const long long n = k.refused[i].load();
        if (!n) continue;
        snprintf(t, sizeof t, "%s%s: %lld", s.empty() ? "" : ", ", rt_lamp_spirv::reason_text(static_cast<rt_lamp_spirv::Reason>(i)), n);
        s += t;
    }
    return s.empty() ? "none" : s;
}

void new_frame(State& k, uint64_t now) {
    k.frame = now;
    if (now % 600 == 0)
        logf("vk: rt lamps: status: prepared %d, %u lit draws with the patch (%u with the frame's set); patched %lld of %lld modules; left alone: %s",
             static_cast<int>(k.prepared), k.lit_draws, k.bound, static_cast<long long>(k.patched.load()), static_cast<long long>(k.modules.load()), refusals(k).c_str());
    k.lit_draws = k.bound = 0;
    k.asked = k.prepared = false;
    // (a few lit draws go into other full-size targets first, in Kakariko three of them: the frame before's count says which one
    // is the scene's, as the reflections do)
    if (const rt_lamps::SceneVotes::Vote* best = k.votes.best()) k.scene = static_cast<Texture*>(best->target), k.scene_id = best->id;
    k.votes = {};
    read_ctl();
}

} // namespace

LampRules lamp_rules() {
    const Tune& t = tune();
    LampRules r{};
    r.bias[0] = t.bias, r.bias[1] = t.bias_view, r.bias[2] = t.bias_ray, r.bias[3] = t.bias_max;
    r.stop[0] = t.stop, r.stop[1] = t.stop_share, r.stop[2] = t.length;
    r.mask = ray_mask(t.mask);
    r.fairy = t.fairy;
    r.marks = t.marks;
    return r;
}

// ---- the way in: the lit programs' fragment modules, their set, and what is bound there ----------------------------------

uint32_t lamps_patch_fragment(std::vector<uint32_t>& spirv, bool after_gi, uint32_t refl_set) {
    if (!lamps_on() || !scene_supported()) return 0;
    State& k = st();
    const uint32_t set = rt_lamps::set_index(after_gi, refl_set);
    // (a program needs sets 0 .. set: the device's limit is at least 4, which is all three parts and the game's own; a device with fewer
    // leaves the program as it is, and says so once)
    if (!rt_lamps::sets_fit(set, dev.props.limits.maxBoundDescriptorSets)) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true))
            logf("vk: rt lamps: a lit program would need %u descriptor sets and this device binds %u: those programs keep the game's lamps", set + 1,
                 dev.props.limits.maxBoundDescriptorSets);
        return 0;
    }
    if (!dev.null_descriptor) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true)) logf("vk: rt lamps: no null descriptors on this device: off");
        return 0;
    }
    k.modules++;
    std::vector<uint32_t> out;
    rt_lamp_spirv::Reason why = rt_lamp_spirv::Reason::kFound;
    if (!rt_lamp_spirv::lamp_patch(spirv, out, visibility(), set, 0, &why)) {
        k.refused[static_cast<int>(why)]++;
        static std::atomic<bool> told{false};
        if (!visibility().ok && !told.exchange(true)) logf("vk: rt lamps: the function's module is not usable (%s): off", visibility().why);
        return 0;
    }
    spirv.swap(out);
    const int64_t n = ++k.patched;
    if (n == 1 || n == 100 || n % 4000 == 0)
        logf("vk: rt lamps: the lamp shadow linked into %lld fragment modules (of %lld read from the program cache), set %u; left alone: %s", static_cast<long long>(n),
             static_cast<long long>(k.modules.load()), set, refusals(k).c_str());
    return set;
}

VkDescriptorSetLayout lamps_set_layout() {
    State& k = st();
    std::lock_guard lk(k.mu);
    return make_set_layout(k) ? k.set_layout : VK_NULL_HANDLE;
}

void lamps_bind_set(VkCommandBuffer cmd, const Program& p, const DrawTargets& at) {
    State& k = st();
    // (no lock: set_none is made before the first draw is recorded (lamps_before_draw), and the frame's flags are the recording
    // thread's own)
    VkDescriptorSet set = k.set_none;
    uint32_t offset = 0;
    if (k.prepared && k.set_scene && scene_sized(at) && at.color[0] == k.scene && at.color[0]->id == k.scene_id) set = k.set_scene, offset = k.block_offset, k.bound++;
    if (!set) return;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, p.rt_lamp, 1, &set, 1, &offset);
}

// ---- the hook ----------------------------------------------------------------------------------------------------------

/// Before a draw is recorded (the pass may be open: ended here when something is recorded). The frame's set is made before the
/// first lit draw into the scene's colour that has the patch
void lamps_before_draw(VkCommandBuffer cmd, const Program& p, const DrawTargets& at) {
    if (!lamps_on()) return;
    State& k = st();
    std::lock_guard lk(k.mu);
    const uint64_t now = texture_frame_no();
    if (k.frame != now) new_frame(k, now);
    if (!p.rt_lamp) return;
    make_once(k);   // (the "off" set, before any lit program draws)
    if (!k.ready) return;
    if (!scene_sized(at)) return;
    k.votes.count(at.color[0], at.color[0]->id);
    if (at.color[0] != k.scene || at.color[0]->id != k.scene_id) return;
    k.lit_draws++;
    if (!k.asked) {
        k.asked = true;
        k.prepared = !off() && prepare(cmd, k) > 0;
    }
}

} // namespace mkwvk::rt
