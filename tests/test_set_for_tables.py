"""Which programs' descriptor sets are pushed, and which get a set from the recording's pool (gpu/vk/vk_draw.cpp ensure_layout).

vk_draw.cpp's pipeline layout code (from kPushSize to the end of ensure_layout) is compiled with made-up programs, a
made-up device and the real gpu/vk/device_policy.h, and the set layout it creates is looked at. On MoltenVK (VK_DRIVER_ID_MOLTENVK,
whose push sets are never argument buffers, where SPIRV-Cross cannot alias the typed views of a storage buffer table) a set
with an array of storage buffers is not pushed; a set without one is, and so is one whose only counts above 1 are a texture
array's or a constant buffer's (the SPIR-V back end declares neither as an aliased array). Every other driver pushes as it
did, and a set over the push limit or a device without push descriptors is never pushed. RX_VK_SET_FOR_TABLES forces the
choice either way on any driver. The layout's bindings are the same pushed or not: only its flags differ, the push bit for a
pushed set and, wherever the fix is on, the update-after-bind pool bit for an ordinary one (so that Vulkan's per-stage limits
for it are MoltenVK's argument buffers', not a Metal function's 16 samplers and 31 buffers); every case checks them whole.

The same fix's second shape: a stage with more than 8 storage images and storage texel buffers, counted by descriptor (an
array's count each), gets a set on MoltenVK, whose push sets meet Metal's limit of 8 read_write textures in a function (the back
end leaves every storage image and texel buffer read_write). 8 are pushed, 9 are not; images and texel buffers count together;
sampled images and uniform texel buffers do not count; the count is per stage, a graphics program's vertex and fragment stages
apart, and the mesh fallback's task and mesh stages (both compute) apart too. Every other driver pushes them, the switch forces
it both ways, and the programs given a set for it are counted for the log at close.

Its third shape: a stage whose descriptors would not fit the Metal function's own argument tables, where MoltenVK numbers a
pushed set's buffers, textures and samplers by Vulkan stage bit (the mesh fallback's task and mesh stages in one sequence): more
than 7 buffers in a vertex stage, 23 in a fragment stage or 27 in a compute stage, the push constants' counted (6, 22 and 26
uniform and storage buffers pushed, one more not); more than 128 textures (combined image samplers, texel buffers and storage
images); more than 16 samplers (combined image samplers, a single descriptor or an array). A graphics program's vertex and
fragment stages each have their own tables; the fallback's task and mesh stages share one. Every other driver pushes them, the
switch forces it both ways, and the programs given a set for it are counted by class for the log at close.

    python -I -B tests/test_set_for_tables.py --headers <Vulkan-Headers/include> [--cxx g++] [--source <tree>]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>
#include "device_policy.h"

namespace Shader {
namespace Backend::SPIRV {
constexpr uint32_t MESH_FALLBACK_PUSH_END = 64;
}
struct Desc { uint32_t count = 1; };
struct Info {
    std::vector<Desc> constant_buffer_descriptors, storage_buffers_descriptors, texture_buffer_descriptors, image_buffer_descriptors,
        texture_descriptors, image_descriptors;
    bool uses_render_area = false, uses_rescaling_uniform = false, uses_global_memory = false;
};
}   // namespace Shader

namespace mkwvk {
struct Stage {
    VkShaderStageFlagBits vk_stage = VK_SHADER_STAGE_COMPUTE_BIT;
    Shader::Info info;
    // (its SPIR-V seen, no OpArrayLength: set_for_lengths, tests/test_set_for_lengths.py, leaves these layouts to set_for_tables)
    mutable int8_t array_length = 0;
};
struct Program {
    std::vector<Stage> stages;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::vector<VkDescriptorType> binding_types;
    bool push = false;
    VkShaderStageFlags push_stages = 0;
    bool uses_render_area = false, uses_push = true, fallback = false;
    uint16_t presence_words = 0;   // (NullShader's presence words: 0 here; SegBind's ensure_layout grows the push range by them)
};
struct Device {
    VkDevice device = VK_NULL_HANDLE;
    bool push_descriptor = true;
    uint32_t max_push_descriptors = 287;
    DevicePolicy policy{};
} dev;
static void VKAPI_CALL push_stub(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkWriteDescriptorSet*) {}
PFN_vkCmdPushDescriptorSetKHR vkCmdPushDescriptorSetKHR = push_stub;
struct Made {
    VkDescriptorSetLayoutCreateFlags flags = 0;
    std::vector<VkDescriptorSetLayoutBinding> bindings;
};
std::vector<Made> made;
VkResult vkCreateDescriptorSetLayout(VkDevice, const VkDescriptorSetLayoutCreateInfo* ci, const VkAllocationCallbacks*,
                                     VkDescriptorSetLayout* out) {
    made.push_back({ci->flags, std::vector<VkDescriptorSetLayoutBinding>(ci->pBindings, ci->pBindings + ci->bindingCount)});
    *out = reinterpret_cast<VkDescriptorSetLayout>(uintptr_t(made.size()));
    return VK_SUCCESS;
}
VkResult vkCreatePipelineLayout(VkDevice, const VkPipelineLayoutCreateInfo*, const VkAllocationCallbacks*, VkPipelineLayout* out) {
    *out = reinterpret_cast<VkPipelineLayout>(uintptr_t(0x1000 + made.size()));
    return VK_SUCCESS;
}

// (SegBind: vk_draw.cpp's seg_layout_count, above kPushSize: a segmented variant's piece arrays. Here a storage buffer's count can be
// given as its pieces make it, by "<stage>.ssbo.<index>"; any other descriptor keeps its own)
std::map<std::string, uint32_t> seg_counts;
uint32_t seg_layout_count(const Program& p, const void* d, uint32_t count) {
    for (size_t s = 0; s < p.stages.size(); s++) {
        const auto& v = p.stages[s].info.storage_buffers_descriptors;
        for (size_t i = 0; i < v.size(); i++)
            if (&v[i] == d) {
                const auto it = seg_counts.find(std::to_string(s) + ".ssbo." + std::to_string(i));
                return it == seg_counts.end() ? count : it->second;
            }
    }
    return count;
}

@@EXCERPT@@

}   // namespace mkwvk

using namespace mkwvk;
static std::map<std::string, std::string> env;
static const char* get(const char* name) {
    auto it = env.find(name);
    return it == env.end() ? nullptr : it->second.c_str();
}
static std::vector<Shader::Desc> counts(std::initializer_list<uint32_t> c) {
    std::vector<Shader::Desc> v;
    for (uint32_t n : c) v.push_back({n});
    return v;
}
static Stage stage(VkShaderStageFlagBits s) {
    Stage st;
    st.vk_stage = s;
    return st;
}
// (a compute program with a storage buffer table of 16, as Info::global_tables makes, beside two plain storage buffers)
static Program table_compute() {
    Program p;
    Stage st = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    st.info.constant_buffer_descriptors = counts({1, 1});
    st.info.storage_buffers_descriptors = counts({16, 1, 1});
    st.info.texture_descriptors = counts({1});
    st.info.uses_global_memory = true;
    p.stages.push_back(st);
    return p;
}
// (the task and mesh programs' c0+0x880 table of 3, in a task stage, and a plain storage buffer in the mesh stage)
static Program task_table() {
    Program p;
    Stage task = stage(VK_SHADER_STAGE_TASK_BIT_EXT), mesh = stage(VK_SHADER_STAGE_MESH_BIT_EXT);
    task.info.storage_buffers_descriptors = counts({3});
    task.info.uses_global_memory = true;
    mesh.info.constant_buffer_descriptors = counts({1});
    mesh.info.storage_buffers_descriptors = counts({1});
    p.stages = {task, mesh};
    return p;
}
// (a graphics program whose fragment stage has a table)
static Program graphics_table() {
    Program p;
    Stage v = stage(VK_SHADER_STAGE_VERTEX_BIT), f = stage(VK_SHADER_STAGE_FRAGMENT_BIT);
    v.info.constant_buffer_descriptors = counts({1});
    f.info.constant_buffer_descriptors = counts({1});
    f.info.storage_buffers_descriptors = counts({16});
    f.info.texture_descriptors = counts({1, 1});
    p.stages = {v, f};
    return p;
}
// (no table: plain storage buffers, a texture array of 4, texel buffers, a storage image)
static Program plain() {
    Program p;
    Stage st = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    st.info.constant_buffer_descriptors = counts({1});
    st.info.storage_buffers_descriptors = counts({1, 1, 1});
    st.info.texture_buffer_descriptors = counts({1});
    st.info.image_buffer_descriptors = counts({1});
    st.info.texture_descriptors = counts({4, 1});
    st.info.image_descriptors = counts({1});
    p.stages.push_back(st);
    return p;
}
// (a constant buffer descriptor of count 2: one variable at its binding in the SPIR-V, not an array)
static Program cbuf_count() {
    Program p;
    Stage st = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    st.info.constant_buffer_descriptors = counts({2});
    st.info.storage_buffers_descriptors = counts({1});
    p.stages.push_back(st);
    return p;
}
// (20 tables: 320 descriptors, over the push limit of 287 everywhere)
static Program over_limit() {
    Program p;
    Stage st = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    for (int i = 0; i < 20; i++) st.info.storage_buffers_descriptors.push_back({16});
    p.stages.push_back(st);
    return p;
}
// (read_write textures in one compute stage: images storage images and texels storage texel buffers of count 1, and an image array
// of count array (0: none), beside a constant buffer and a storage buffer)
static Program rw_compute(int images, int texels, uint32_t array = 0) {
    Program p;
    Stage st = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    st.info.constant_buffer_descriptors = counts({1});
    st.info.storage_buffers_descriptors = counts({1});
    for (int i = 0; i < texels; i++) st.info.image_buffer_descriptors.push_back({1});
    for (int i = 0; i < images; i++) st.info.image_descriptors.push_back({1});
    if (array) st.info.image_descriptors.push_back({array});
    p.stages.push_back(st);
    return p;
}
// (a graphics program's vertex and fragment stages, each its own Metal function, with that many storage images)
static Program rw_graphics(int vertex, int fragment) {
    Program p;
    Stage v = stage(VK_SHADER_STAGE_VERTEX_BIT), f = stage(VK_SHADER_STAGE_FRAGMENT_BIT);
    v.info.constant_buffer_descriptors = counts({1});
    for (int i = 0; i < vertex; i++) v.info.image_descriptors.push_back({1});
    f.info.texture_descriptors = counts({1});
    for (int i = 0; i < fragment; i++) f.info.image_descriptors.push_back({1});
    p.stages = {v, f};
    return p;
}
// (the mesh fallback's task and mesh stages: both compute (vk_shader.cpp), each a function of its own, then its vertex and
// fragment stages)
static Program rw_fallback(int task, int mesh) {
    Program p;
    Stage t = stage(VK_SHADER_STAGE_COMPUTE_BIT), m = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    Stage v = stage(VK_SHADER_STAGE_VERTEX_BIT), f = stage(VK_SHADER_STAGE_FRAGMENT_BIT);
    for (int i = 0; i < task; i++) t.info.image_buffer_descriptors.push_back({1});
    for (int i = 0; i < mesh; i++) m.info.image_descriptors.push_back({1});
    v.info.storage_buffers_descriptors = counts({1});
    f.info.texture_descriptors = counts({1});
    p.fallback = true;
    p.stages = {t, m, v, f};
    return p;
}
// (read-only textures do not count: 20 uniform texel buffers, 8 sampled images and a sampled array of 8, with 8 storage images;
// 16 samplers, the most a pushed stage takes on MoltenVK)
static Program rw_sampled() {
    Program p;
    Stage st = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    for (int i = 0; i < 20; i++) st.info.texture_buffer_descriptors.push_back({1});
    for (int i = 0; i < 8; i++) st.info.texture_descriptors.push_back({1});
    st.info.texture_descriptors.push_back({8});
    for (int i = 0; i < 8; i++) st.info.image_descriptors.push_back({1});
    p.stages.push_back(st);
    return p;
}
// (Metal's argument tables: n uniform and storage buffers of count 1 in a stage, up to 14 uniform ones, the rest storage)
static void fill_buffers(Stage& st, int n) {
    for (int i = 0; i < n; i++) (i < 14 ? st.info.constant_buffer_descriptors : st.info.storage_buffers_descriptors).push_back({1});
}
// (a compute program with that many buffers)
static Program buffers_compute(int n) {
    Program p;
    Stage st = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    fill_buffers(st, n);
    p.stages.push_back(st);
    return p;
}
// (a graphics program's vertex and fragment stages, each with that many buffers and a sampled image)
static Program buffers_graphics(int vertex, int fragment) {
    Program p;
    Stage v = stage(VK_SHADER_STAGE_VERTEX_BIT), f = stage(VK_SHADER_STAGE_FRAGMENT_BIT);
    fill_buffers(v, vertex);
    fill_buffers(f, fragment);
    f.info.texture_descriptors = counts({1});
    p.stages = {v, f};
    return p;
}
// (the mesh fallback: task and mesh stages, both compute, with that many buffers, then a vertex stage with one and a fragment
// stage with a sampled image)
static Program buffers_fallback(int task, int mesh) {
    Program p;
    Stage t = stage(VK_SHADER_STAGE_COMPUTE_BIT), m = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    Stage v = stage(VK_SHADER_STAGE_VERTEX_BIT), f = stage(VK_SHADER_STAGE_FRAGMENT_BIT);
    fill_buffers(t, task);
    fill_buffers(m, mesh);
    v.info.storage_buffers_descriptors = counts({1});
    f.info.texture_descriptors = counts({1});
    p.fallback = true;
    p.stages = {t, m, v, f};
    return p;
}
// (textures in one compute stage: a uniform texel buffer array of texels, 8 storage images and a sampled array of 16, beside a
// constant buffer)
static Program textures_compute(uint32_t texels) {
    Program p;
    Stage st = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    st.info.constant_buffer_descriptors = counts({1});
    st.info.texture_buffer_descriptors = counts({texels});
    for (int i = 0; i < 8; i++) st.info.image_descriptors.push_back({1});
    st.info.texture_descriptors = counts({16});
    p.stages.push_back(st);
    return p;
}
// (samplers in one compute stage: that many sampled images of count 1, or one sampled array of that count)
static Program samplers_compute(int n, bool array) {
    Program p;
    Stage st = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    st.info.constant_buffer_descriptors = counts({1});
    if (array) st.info.texture_descriptors.push_back({(uint32_t)n});
    else
        for (int i = 0; i < n; i++) st.info.texture_descriptors.push_back({1});
    p.stages.push_back(st);
    return p;
}
// (a graphics program's vertex and fragment stages with that many sampled images each)
static Program samplers_graphics(int vertex, int fragment) {
    Program p;
    Stage v = stage(VK_SHADER_STAGE_VERTEX_BIT), f = stage(VK_SHADER_STAGE_FRAGMENT_BIT);
    for (int i = 0; i < vertex; i++) v.info.texture_descriptors.push_back({1});
    for (int i = 0; i < fragment; i++) f.info.texture_descriptors.push_back({1});
    p.stages = {v, f};
    return p;
}
// (the mesh fallback's task and mesh stages with that many sampled images each)
static Program samplers_fallback(int task, int mesh) {
    Program p;
    Stage t = stage(VK_SHADER_STAGE_COMPUTE_BIT), m = stage(VK_SHADER_STAGE_COMPUTE_BIT);
    Stage v = stage(VK_SHADER_STAGE_VERTEX_BIT), f = stage(VK_SHADER_STAGE_FRAGMENT_BIT);
    for (int i = 0; i < task; i++) t.info.texture_descriptors.push_back({1});
    for (int i = 0; i < mesh; i++) m.info.texture_descriptors.push_back({1});
    f.info.texture_descriptors = counts({1});
    p.fallback = true;
    p.stages = {t, m, v, f};
    return p;
}

static int failures = 0, cases = 0;
static Made run(const char* what, VkDriverId driver, uint32_t vendor, Program p, bool want_push, bool push_descriptor = true) {
    DeviceFacts f;
    f.vendor_id = vendor, f.driver_id = driver, f.device_type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, f.driver_info = "";
    dev.policy = device_policy(f);
    device_policy_fixes_env(dev.policy, get);
    dev.push_descriptor = push_descriptor;
    const size_t before = made.size();
    ensure_layout(p);
    const bool one = made.size() == before + 1;
    const bool flag = one && (made.back().flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR) != 0;
    // (the layout's flags whole: a push set's the push bit; with set_for_tables (MoltenVK, or the switch) an ordinary set is an
    // update-after-bind layout, so that Vulkan's per-stage limits for it are MoltenVK's argument buffers'; else none)
    const VkDescriptorSetLayoutCreateFlags want_flags =
        want_push                  ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR
        : dev.policy.set_for_tables ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT
                                   : 0;
    const VkDescriptorSetLayoutCreateFlags flags = one ? made.back().flags : ~0u;
    const bool ok = one && p.layout && p.push == want_push && flag == want_push && flags == want_flags;
    std::string sw;
    for (const auto& [k, v] : env) sw += " " + k + "=" + v;
    std::printf("CASE %s driver=%d%s want=%s got=%s flag=%d flags=%#x/%#x %s\n", what, (int)driver, sw.c_str(),
                want_push ? "push" : "set", p.push ? "push" : "set", (int)flag, (unsigned)flags, (unsigned)want_flags,
                ok ? "ok" : "FAIL");
    cases++;
    failures += !ok;
    return one ? made.back() : Made{};
}
static bool same_bindings(const Made& a, const Made& b) {
    if (a.bindings.size() != b.bindings.size() || a.bindings.empty()) return false;
    for (size_t i = 0; i < a.bindings.size(); i++) {
        const auto &x = a.bindings[i], &y = b.bindings[i];
        if (x.binding != y.binding || x.descriptorType != y.descriptorType || x.descriptorCount != y.descriptorCount ||
            x.stageFlags != y.stageFlags || x.pImmutableSamplers != y.pImmutableSamplers)
            return false;
    }
    return true;
}

int main() {
    const VkDriverId mvk = VK_DRIVER_ID_MOLTENVK;
    // MoltenVK: a set with a storage buffer array is not pushed; one without is
    const Made mvk_table = run("moltenvk.table_compute", mvk, 0x106B, table_compute(), false);
    run("moltenvk.task_table", mvk, 0x106B, task_table(), false);
    run("moltenvk.graphics_table", mvk, 0x106B, graphics_table(), false);
    run("moltenvk.plain", mvk, 0x106B, plain(), true);
    run("moltenvk.cbuf_count", mvk, 0x106B, cbuf_count(), true);
    run("moltenvk.over_limit", mvk, 0x106B, over_limit(), false);
    run("moltenvk.no_push_descriptor", mvk, 0x106B, plain(), false, false);
    // Every other driver: as before (pushed when it fits)
    const struct { const char* name; VkDriverId id; uint32_t vendor; } others[] = {
        {"nvidia", VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE}, {"nvk", VK_DRIVER_ID_MESA_NVK, 0x10DE},
        {"amd", VK_DRIVER_ID_AMD_PROPRIETARY, 0x1002}, {"amdvlk", VK_DRIVER_ID_AMD_OPEN_SOURCE, 0x1002},
        {"radv", VK_DRIVER_ID_MESA_RADV, 0x1002}, {"intel_windows", VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, 0x8086},
        {"anv", VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, 0x8086}, {"llvmpipe", VK_DRIVER_ID_MESA_LLVMPIPE, 0x10005},
        {"qualcomm", VK_DRIVER_ID_QUALCOMM_PROPRIETARY, 0x5143}, {"turnip", VK_DRIVER_ID_MESA_TURNIP, 0x5143}};
    Made nvidia_table;   // (the first of the others: NVIDIA's driver)
    for (const auto& o : others) {
        const std::string n = o.name;
        const Made t = run((n + ".table_compute").c_str(), o.id, o.vendor, table_compute(), true);
        if (nvidia_table.bindings.empty()) nvidia_table = t;
        run((n + ".task_table").c_str(), o.id, o.vendor, task_table(), true);
        run((n + ".graphics_table").c_str(), o.id, o.vendor, graphics_table(), true);
        run((n + ".plain").c_str(), o.id, o.vendor, plain(), true);
        run((n + ".over_limit").c_str(), o.id, o.vendor, over_limit(), false);
        run((n + ".no_push_descriptor").c_str(), o.id, o.vendor, plain(), false, false);
    }
    // The switch, both ways, on MoltenVK and elsewhere ("" is unset: as the driver has it)
    env["RX_VK_SET_FOR_TABLES"] = "0";
    run("moltenvk.switch0.table_compute", mvk, 0x106B, table_compute(), true);
    run("moltenvk.switch0.task_table", mvk, 0x106B, task_table(), true);
    run("moltenvk.switch0.over_limit", mvk, 0x106B, over_limit(), false);
    run("nvidia.switch0.table_compute", VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, table_compute(), true);
    env["RX_VK_SET_FOR_TABLES"] = "1";
    run("moltenvk.switch1.table_compute", mvk, 0x106B, table_compute(), false);
    run("moltenvk.switch1.plain", mvk, 0x106B, plain(), true);
    run("nvidia.switch1.table_compute", VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, table_compute(), false);
    run("nvidia.switch1.graphics_table", VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, graphics_table(), false);
    run("nvidia.switch1.plain", VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, plain(), true);
    run("radv.switch1.cbuf_count", VK_DRIVER_ID_MESA_RADV, 0x1002, cbuf_count(), true);
    env["RX_VK_SET_FOR_TABLES"] = "";
    run("moltenvk.switch_empty.table_compute", mvk, 0x106B, table_compute(), false);
    run("nvidia.switch_empty.table_compute", VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, table_compute(), true);
    env.clear();
    // (SegBind) a segmented variant's single storage buffer in 3 pieces is an array at its binding: a set on MoltenVK, pushed on every
    // other driver (none of which ever has a segmented domain)
    seg_counts["0.ssbo.0"] = 3;
    run("moltenvk.segmented_single", mvk, 0x106B, plain(), false);
    for (const auto& o : others) run((std::string(o.name) + ".segmented_single").c_str(), o.id, o.vendor, plain(), true);
    seg_counts.clear();
    // The same bindings pushed or not: only the flag differs
    const bool same = same_bindings(mvk_table, nvidia_table) && mvk_table.bindings.size() == 6 &&
                      mvk_table.bindings[2].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && mvk_table.bindings[2].descriptorCount == 16;
    std::printf("BINDINGS same_pushed_or_not=%d %s\n", (int)same, same ? "ok" : "FAIL");
    failures += !same;
    // Read_write textures (the same fix): more than 8 storage images and storage texel buffers in one stage on MoltenVK
    run("moltenvk.rw.images8", mvk, 0x106B, rw_compute(8, 0), true);
    run("moltenvk.rw.images9", mvk, 0x106B, rw_compute(9, 0), false);
    run("moltenvk.rw.images5_texels3", mvk, 0x106B, rw_compute(5, 3), true);
    run("moltenvk.rw.images5_texels4", mvk, 0x106B, rw_compute(5, 4), false);
    run("moltenvk.rw.texels9", mvk, 0x106B, rw_compute(0, 9), false);
    run("moltenvk.rw.array8", mvk, 0x106B, rw_compute(0, 0, 8), true);
    run("moltenvk.rw.array9", mvk, 0x106B, rw_compute(0, 0, 9), false);
    run("moltenvk.rw.graphics8_8", mvk, 0x106B, rw_graphics(8, 8), true);
    run("moltenvk.rw.graphics0_9", mvk, 0x106B, rw_graphics(0, 9), false);
    run("moltenvk.rw.fallback5_5", mvk, 0x106B, rw_fallback(5, 5), true);
    run("moltenvk.rw.fallback4_9", mvk, 0x106B, rw_fallback(4, 9), false);
    run("moltenvk.rw.sampled", mvk, 0x106B, rw_sampled(), true);
    for (const auto& o : others) {
        const std::string n = o.name;
        run((n + ".rw.images9").c_str(), o.id, o.vendor, rw_compute(9, 0), true);
        run((n + ".rw.images5_texels4").c_str(), o.id, o.vendor, rw_compute(5, 4), true);
        run((n + ".rw.array9").c_str(), o.id, o.vendor, rw_compute(0, 0, 9), true);
        run((n + ".rw.graphics0_9").c_str(), o.id, o.vendor, rw_graphics(0, 9), true);
    }
    env["RX_VK_SET_FOR_TABLES"] = "0";
    run("moltenvk.switch0.rw.images9", mvk, 0x106B, rw_compute(9, 0), true);
    env["RX_VK_SET_FOR_TABLES"] = "1";
    run("nvidia.switch1.rw.images9", VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, rw_compute(9, 0), false);
    run("nvidia.switch1.rw.images8", VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, rw_compute(8, 0), true);
    env.clear();
    // Metal's argument tables (the same fix): a MoltenVK stage's buffers, textures and samplers, each at its limit and one past it
    run("moltenvk.tables.compute26", mvk, 0x106B, buffers_compute(26), true);
    run("moltenvk.tables.compute27", mvk, 0x106B, buffers_compute(27), false);
    run("moltenvk.tables.fragment22", mvk, 0x106B, buffers_graphics(1, 22), true);
    run("moltenvk.tables.fragment23", mvk, 0x106B, buffers_graphics(1, 23), false);
    run("moltenvk.tables.vertex6", mvk, 0x106B, buffers_graphics(6, 1), true);
    run("moltenvk.tables.vertex7", mvk, 0x106B, buffers_graphics(7, 1), false);
    run("moltenvk.tables.graphics6_22", mvk, 0x106B, buffers_graphics(6, 22), true);
    run("moltenvk.tables.fallback13_13", mvk, 0x106B, buffers_fallback(13, 13), true);
    run("moltenvk.tables.fallback13_14", mvk, 0x106B, buffers_fallback(13, 14), false);
    run("moltenvk.tables.textures128", mvk, 0x106B, textures_compute(104), true);
    run("moltenvk.tables.textures129", mvk, 0x106B, textures_compute(105), false);
    run("moltenvk.tables.samplers16", mvk, 0x106B, samplers_compute(16, false), true);
    run("moltenvk.tables.samplers17", mvk, 0x106B, samplers_compute(17, false), false);
    run("moltenvk.tables.sampler_array16", mvk, 0x106B, samplers_compute(16, true), true);
    run("moltenvk.tables.sampler_array17", mvk, 0x106B, samplers_compute(17, true), false);
    run("moltenvk.tables.samplers_graphics16_16", mvk, 0x106B, samplers_graphics(16, 16), true);
    run("moltenvk.tables.samplers_fallback8_8", mvk, 0x106B, samplers_fallback(8, 8), true);
    run("moltenvk.tables.samplers_fallback8_9", mvk, 0x106B, samplers_fallback(8, 9), false);
    for (const auto& o : others) {
        const std::string n = o.name;
        run((n + ".tables.compute27").c_str(), o.id, o.vendor, buffers_compute(27), true);
        run((n + ".tables.fragment23").c_str(), o.id, o.vendor, buffers_graphics(1, 23), true);
        run((n + ".tables.vertex7").c_str(), o.id, o.vendor, buffers_graphics(7, 1), true);
        run((n + ".tables.fallback13_14").c_str(), o.id, o.vendor, buffers_fallback(13, 14), true);
        run((n + ".tables.textures129").c_str(), o.id, o.vendor, textures_compute(105), true);
        run((n + ".tables.samplers17").c_str(), o.id, o.vendor, samplers_compute(17, false), true);
        run((n + ".tables.sampler_array17").c_str(), o.id, o.vendor, samplers_compute(17, true), true);
        run((n + ".tables.samplers_fallback8_9").c_str(), o.id, o.vendor, samplers_fallback(8, 9), true);
    }
    env["RX_VK_SET_FOR_TABLES"] = "0";
    run("moltenvk.switch0.tables.samplers17", mvk, 0x106B, samplers_compute(17, false), true);
    run("moltenvk.switch0.tables.vertex7", mvk, 0x106B, buffers_graphics(7, 1), true);
    env["RX_VK_SET_FOR_TABLES"] = "1";
    run("nvidia.switch1.tables.samplers17", VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, samplers_compute(17, false), false);
    run("nvidia.switch1.tables.samplers16", VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, samplers_compute(16, false), true);
    run("nvidia.switch1.tables.vertex7", VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, buffers_graphics(7, 1), false);
    env.clear();
@@COUNTED@@
    std::printf("SUMMARY cases=%d failures=%d\n", cases, failures);
    return failures ? 1 : 0;
}
"""

CASES = 7 + 10 * 6 + 4 + 6 + 2 + 12 + 10 * 4 + 3 + 11 + 18 + 10 * 8 + 5
# (the programs each count of layout_pushes holds after the cases: read_write, MoltenVK's six over 8 in a stage and NVIDIA's with
# the switch on; buffers, MoltenVK's four and NVIDIA's; textures, MoltenVK's one; samplers, MoltenVK's three and NVIDIA's)
MOVED = {"rw_textures": 6 + 1, "buffers": 4 + 1, "textures": 1, "samplers": 3 + 1}


def counted_printf(present):
    """the fixture's line printing the counts the layout code keeps (those of MOVED it has)"""
    return '    std::printf("COUNTED%s\\n"%s);\n' % ("".join(" %s=%%lld" % n for n in present),
                                                   "".join(", (long long)st_sets_for_%s.load()" % n for n in present))


def block_end(text, start):
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return end


def excerpt(vk):
    """vk_draw.cpp from kPushSize to the end of ensure_layout: the layout code with whatever it calls there"""
    source = (vk / "vk_draw.cpp").read_text(encoding="utf-8")
    start = source.index("constexpr uint32_t kPushSize = ")
    at = source.index("void ensure_layout(Program& p) {", start)
    return source[start:block_end(source, at)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--source", type=Path, default=ROOT, help="the tree whose vk_draw.cpp is cut (B2: the segmented case fails)")
    args = parser.parse_args()
    vk = args.source.resolve() / "gpu" / "vk"
    code = excerpt(vk)
    # (an older tree keeps fewer counts: the cases still run, and the check fails)
    present = [n for n in MOVED if "st_sets_for_%s" % n in code]
    with tempfile.TemporaryDirectory(prefix="set-for-tables-") as tmp:
        tmp = Path(tmp)
        cpp, exe = tmp / "fixture.cpp", tmp / "fixture"
        cpp.write_text(FIXTURE.replace("@@EXCERPT@@", code).replace("@@COUNTED@@", counted_printf(present)), encoding="utf-8")
        r = subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Werror", "-I" + str(vk), "-I" + str(args.headers),
                            str(cpp), "-o", str(exe)], capture_output=True, text=True, timeout=300)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture did not build")
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    lines = run.stdout.splitlines()
    bad = [line for line in lines if line.endswith("FAIL")]
    summary = [line for line in lines if line.startswith("SUMMARY ")]
    for n in MOVED:
        if n not in present:
            bad.append("vk_draw.cpp: the layout code keeps no count st_sets_for_%s of the programs it gives a set" % n)
    want = "COUNTED " + " ".join("%s=%d" % (n, MOVED[n]) for n in present)
    if [line for line in lines if line.startswith("COUNTED")] != [want]:
        bad.append("counted %s, expected %s" % ([line for line in lines if line.startswith("COUNTED")], want))
    if run.returncode or bad or summary != ["SUMMARY cases=%d failures=0" % CASES]:
        raise SystemExit("FAIL (exit %d):\n  %s\n  %s" % (run.returncode, "\n  ".join(bad), "\n  ".join(summary) or "no summary"))
    print("ok: %d layouts; on MoltenVK a set with a storage buffer table, a stage with more than 8 storage images and storage "
          "texel buffers, or a stage past a Metal function's buffer, texture or sampler table is not pushed, and only such a set; "
          "every other driver as before; RX_VK_SET_FOR_TABLES forces it both ways; the bindings are the same pushed or not; the "
          "moves are counted by class" % CASES)


if __name__ == "__main__":
    main()
