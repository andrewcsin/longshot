# SPDX-License-Identifier: GPL-3.0-or-later
"""Run build_graphics from vk_draw.cpp with pipeline creation intercepted, without a GPU.

The fallback vertex stage reads records by vertex index, without vertex bindings. It must
not require dynamic binding stride (VUID-vkCmdDrawIndirect-pStrides-04913), but still needs
dynamic topology and primitive restart. Ordinary vertex input keeps all three states;
native mesh pipelines use none. Check whole pipelines and vertex-input library construction
(the fallback library case is called directly here; runtime fallback programs do not use GPL).
Also replay the production pipeline-bind and vertex-cache decisions for ordinary, fallback,
ordinary draws with the same buffers. The Vulkan state lifetime is modeled, not driver-tested.

With RX_VK_DYNAMIC_VERTEX_INPUT (dev.vertex_input_dynamic) the same, the other way: an ordinary
pipeline holds no vertex layout and takes VK_DYNAMIC_STATE_VERTEX_INPUT_EXT in place of the
dynamic stride (VUID-vkCmdDraw-pStrides-04913 then asks nothing of vkCmdBindVertexBuffers2,
VUID-vkCmdDraw-None-04914 asks for vkCmdSetVertexInputEXT); the fallback and native mesh
pipelines are as without it. pipeline_key leaves the layout out (two layouts, one key) and
pipeline_note_key keeps it (two notes), as pipeline_key does without the switch. The draw sets
the layout build_graphics makes without the switch (vertex_input_of), with the strides bound,
once while it stays the same, and again after a pipeline whose vertex input is not dynamic.

python -I -B tests/test_fallback_pipeline_state.py --cxx g++ --headers <Vulkan include>
--source <vk_draw.cpp> also runs the same checks against a mutated source (one that keeps what the command buffer has bound
in CmdBound, as the fixture does: the structs are cut from it).
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]

HEAD = r"""
#define _CRT_SECURE_NO_WARNINGS
#include <vulkan/vulkan.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "compat/longshot_env.h"

// Only the collaborators outside pipeline-state construction are stood in.
namespace Shader {
enum class AttributeType { Float, SignedInt, UnsignedInt, SignedScaled, UnsignedScaled, Disabled };
struct Info {
    struct Loads {
        uint32_t mask = 0;
        bool Generic(uint32_t i) const { return (mask & (1u << i)) != 0; }
    } loads;
};
}
struct Stage {
    VkShaderStageFlagBits vk_stage;
    VkShaderModule module = VK_NULL_HANDLE;
    Shader::Info info{};
};
struct Program {
    uint64_t key = 1, variant = 0;
    bool mesh = false, fallback = false;
    std::vector<Stage> stages;
    VkPipelineLayout layout = VK_NULL_HANDLE;
};
bool program_modules_dropped(const Program&) { return false; }
// Plain fields model the state consumed below; NVN's packed command ABI is not under test. The vertex attributes keep
// their packing (gpu/render/rx_nvn.h): the keys hash them as words.
struct nvn_va_st { uint32_t fmt : 8, offset : 19, stream : 5; };
struct nvn_blend_st { uint32_t src_rgb = 0, dst_rgb = 0, eq_rgb = 0, src_a = 0, dst_a = 0, eq_a = 0; };
struct NvnState {
    uint32_t vattr[16]{};
    int nvattr = 0;
    struct Stream { uint32_t stride = 0, divisor = 0; } vstream[16];
    struct Buffer { uint64_t address = 0, size = 0; } vbuf[16];
    bool depth_clamp = false;
    struct { uint32_t mode = 2; } poly;
    struct { bool a2c = false; } ms;
    struct { uint32_t blend_en = 0; } color;
    nvn_blend_st blend[8]{};
};
struct Texture;
/* TARGETS */
struct {
    bool vertex_divisor = false, eds3_clamp = false, eds3_polygon = false;
    bool provoking_vertex = false, eds3_a2c = false, eds3_blend = false;
    bool task_mesh_fallback = false;
    bool vertex_input_dynamic = false;
    VkPhysicalDeviceProperties props{};
    VkDriverId driver_id = VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
} dev;
void logf(const char*, ...) {}
void pin_subgroup(VkPipelineShaderStageCreateInfo&) {}
VkFormat vertex_format(int fmt) { return fmt == 1 ? VK_FORMAT_R32_SFLOAT : fmt == 3 ? VK_FORMAT_R32G32_SFLOAT : VK_FORMAT_UNDEFINED; }
// (fmt 2: an integer format with no Vulkan one here, read from the zeros as the program's integer input)
Shader::AttributeType attribute_type_of(uint32_t vattr) {
    return (vattr & 0xFF) == 2 ? Shader::AttributeType::UnsignedInt : Shader::AttributeType::Float;
}
VkFormat supported_vertex_format(VkFormat fmt) { return fmt; }
VkBlendFactor blend_factor(int) { return VK_BLEND_FACTOR_ONE; }
VkBlendOp blend_op(int) { return VK_BLEND_OP_ADD; }
uint32_t target_write_mask(const Program&, const NvnState&, int) { return 15; }
bool depth_aspect(VkFormat) { return false; }
bool has_stencil(VkFormat) { return false; }
bool gpl_libs_cached() { return false; }
bool driver_faults_on() { return false; }
namespace driver_faults {
struct Quarantine {
    enum { kReady, kBusy, kFaulted };
    int begin(uint64_t, bool) { return kReady; }
    bool end(uint64_t, bool) { return false; }
};
}
driver_faults::Quarantine& fault_quarantine() { static driver_faults::Quarantine q; return q; }
std::string driver_faults_path() { return {}; }
void driver_fault_note(uint64_t) {}
constexpr VkResult kDriverFault = static_cast<VkResult>(-77);
bool driver_cache_only = false, quick_build = false, gate_busy = false, slow_full_build = false;
int test_slow_ms() { return 0; }
VkPipelineCache pcache = VK_NULL_HANDLE, driver_ask_cache = VK_NULL_HANDLE;
uint64_t pcache_built_since_save = 0, st_pipelines = 0, st_pipeline_us = 0;

// The Windows-only optimizer workaround is not the behavior under test.
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice, VkPhysicalDeviceProperties2*) {}

struct Observed {
    unsigned calls = 0;
    bool vertex_input = false, input_assembly = false;
    uint32_t bindings = 0, attributes = 0;
    VkVertexInputBindingDescription binding{};
    VkVertexInputAttributeDescription attribute{};
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    std::vector<VkDynamicState> dynamic;
    std::vector<VkShaderStageFlagBits> stages;
} observed;
std::vector<std::pair<VkPipeline, bool>> stride_modes;
std::vector<std::pair<VkPipeline, bool>> input_modes;   // (the pipeline's vertex input dynamic: VK_DYNAMIC_STATE_VERTEX_INPUT_EXT)
VkResult graphics_with(VkPipelineCache, const VkGraphicsPipelineCreateInfo* ci, VkPipeline* out) {
    ++observed.calls;
    observed.vertex_input = ci->pVertexInputState != nullptr;
    observed.input_assembly = ci->pInputAssemblyState != nullptr;
    if (const auto* vi = ci->pVertexInputState) {
        observed.bindings = vi->vertexBindingDescriptionCount;
        observed.attributes = vi->vertexAttributeDescriptionCount;
        if (observed.bindings) observed.binding = vi->pVertexBindingDescriptions[0];
        if (observed.attributes) observed.attribute = vi->pVertexAttributeDescriptions[0];
    }
    if (ci->pInputAssemblyState) observed.topology = ci->pInputAssemblyState->topology;
    observed.dynamic.assign(ci->pDynamicState->pDynamicStates,
                            ci->pDynamicState->pDynamicStates + ci->pDynamicState->dynamicStateCount);
    for (uint32_t i = 0; i < ci->stageCount; ++i) observed.stages.push_back(ci->pStages[i].stage);
    *out = reinterpret_cast<VkPipeline>(uintptr_t{stride_modes.size() + 1});
    const bool static_stride = ci->pVertexInputState &&
        std::find(observed.dynamic.begin(), observed.dynamic.end(), VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE) == observed.dynamic.end();
    stride_modes.emplace_back(*out, static_stride);
    input_modes.emplace_back(*out, std::find(observed.dynamic.begin(), observed.dynamic.end(), VK_DYNAMIC_STATE_VERTEX_INPUT_EXT) !=
                                       observed.dynamic.end());
    return VK_SUCCESS;
}
/* MIX */
/* TOPOLOGY_CLASS */
/* VERTEX_INFO */
/* PIPELINE_KEY_OF */
/* PIPELINE_KEY */
/* PIPELINE_NOTE_KEY */
/* BUILD_GRAPHICS */
"""

CACHE = r"""
// Replay actual cache decisions; buffer resolution and Vulkan calls are authored stand-ins.
#define FINE_SCOPE(...)
#define FINE_N(...)
// (what the command buffer has bound: vk_draw.cpp's CmdBound and the structs it is made of, as they are there)
/* LAST_VB */
/* VERTEX_SET */
/* INDEX_BIND */
/* DYN_STATE */
/* DYN_CONSTS */
/* DYN_FAST */
/* DESC_BOUND */
/* VERTEX_INPUT_SET */
/* CMD_BOUND */
CmdBound bound_state{};
struct BufferRef {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};
/* KEPT_VERTEX */
KeptVertex kept_vb[16]{};
/* DRAW_KEY */
/* VERTEX_BIND_REUSE */
/* VERTEX_SET_SAME */
/* VERTEX_BIND_RANGE */
unsigned vertex_binds = 0, pipeline_binds = 0, buffer_lookups = 0, binding_errors = 0, input_sets = 0;
bool model_stride_valid = false, model_input_valid = false;
std::vector<VkVertexInputBindingDescription2EXT> set_bindings;
std::vector<VkVertexInputAttributeDescription2EXT> set_attributes;
VkBuffer zero_buffer = reinterpret_cast<VkBuffer>(uintptr_t{1});
uint64_t gpu_bind_stamp() { return 1; }
BufferRef gpu_buffer_bind(uint64_t addr, uint64_t, bool) {
    ++buffer_lookups;
    return {reinterpret_cast<VkBuffer>(static_cast<uintptr_t>(addr)), 16};
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint point, VkPipeline pl) {
    ++pipeline_binds;
    if (point != VK_PIPELINE_BIND_POINT_GRAPHICS) ++binding_errors;
    const auto found = std::find_if(stride_modes.begin(), stride_modes.end(), [pl](const auto& item) { return item.first == pl; });
    if (found == stride_modes.end()) ++binding_errors;
    else if (found->second) model_stride_valid = false;
    // (a pipeline whose vertex input is not dynamic replaces the layout set; a native mesh one, which has none, is taken to as well)
    const auto input = std::find_if(input_modes.begin(), input_modes.end(), [pl](const auto& item) { return item.first == pl; });
    if (input == input_modes.end() || !input->second) model_input_valid = false;
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetVertexInputEXT(VkCommandBuffer, uint32_t nb, const VkVertexInputBindingDescription2EXT* b,
    uint32_t na, const VkVertexInputAttributeDescription2EXT* a) {
    ++input_sets;
    set_bindings.assign(b, b + nb), set_attributes.assign(a, a + na);
    for (const auto& d : set_bindings)   // (VUID-vkCmdSetVertexInputEXT-pVertexBindingDescriptions-04794, -divisor-06227)
        if (d.sType != VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT || d.pNext ||
            (d.divisor != 1 && d.inputRate != VK_VERTEX_INPUT_RATE_INSTANCE) ||
            std::count_if(set_bindings.begin(), set_bindings.end(), [&](const auto& o) { return o.binding == d.binding; }) != 1)
            ++binding_errors;
    for (const auto& d : set_attributes)   // (VUID-vkCmdSetVertexInputEXT-binding-04793)
        if (d.sType != VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT || d.pNext ||
            std::none_of(set_bindings.begin(), set_bindings.end(), [&](const auto& o) { return o.binding == d.binding; }))
            ++binding_errors;
    model_input_valid = true;
}
/* VERTEX_INPUT_OF */
/* VERTEX_INPUT_BIND */
VKAPI_ATTR void VKAPI_CALL vkCmdBindVertexBuffers2(VkCommandBuffer, uint32_t first, uint32_t count,
    const VkBuffer* buffers, const VkDeviceSize* offsets, const VkDeviceSize* sizes, const VkDeviceSize* strides) {
    ++vertex_binds;
    if (first != 0 || count != 16 || !buffers || !offsets || !sizes || !strides) ++binding_errors;
    else if (buffers[2] != reinterpret_cast<VkBuffer>(uintptr_t{0x1000}) ||
             offsets[2] != 16 || sizes[2] != 64 || strides[2] != 16) ++binding_errors;
    model_stride_valid = true;
}
// (a draw that reads vertex input finds what it needs: the strides, or with the layout dynamic the layout)
bool model_draw_valid(VkPipeline pl) {
    const auto input = std::find_if(input_modes.begin(), input_modes.end(), [pl](const auto& item) { return item.first == pl; });
    return input != input_modes.end() && input->second ? model_input_valid : model_stride_valid;
}
void replay_vertex_binding(const Program& p, VkPipeline pl, const NvnState& s) {
    VkCommandBuffer cmd = reinterpret_cast<VkCommandBuffer>(uintptr_t{1});
    CmdBound& cb = bound_state;
    /* BIND_PIPELINE */
    if (p.mesh || p.fallback) return; // These draw paths return before ordinary vertex-buffer binding.
    /* BIND_VERTICES */
}
"""

MAIN = r"""
int failures = 0;
void check(bool ok, const char* kind, int part, const char* what) {
    if (!ok) {
        std::printf("FAIL %s part %d: %s\n", kind, part, what);
        ++failures;
    }
}
bool dynamic(VkDynamicState state) {
    return std::find(observed.dynamic.begin(), observed.dynamic.end(), state) != observed.dynamic.end();
}
int main() {
    NvnState state{};
    state.nvattr = 1;
    nvn_va_st attribute{};
    attribute.fmt = 1;
    attribute.stream = 2;
    std::memcpy(&state.vattr[0], &attribute, sizeof attribute);
    state.vstream[2].stride = 16;
    Targets targets{};
    dev.props.vendorID = 0x8086;
    VkPipeline pipelines[3]{};
    for (int kind = 0; kind < 3; ++kind) {
        const char* name = kind == 0 ? "ordinary" : kind == 1 ? "native mesh" : "fallback";
        Program p;
        p.mesh = kind == 1;
        p.fallback = kind == 2;
        if (kind == 1) {
            p.stages = {{VK_SHADER_STAGE_TASK_BIT_EXT}, {VK_SHADER_STAGE_MESH_BIT_EXT}, {VK_SHADER_STAGE_FRAGMENT_BIT}};
        } else {
            if (p.fallback) p.stages = {{VK_SHADER_STAGE_COMPUTE_BIT}, {VK_SHADER_STAGE_COMPUTE_BIT}};
            p.stages.push_back({VK_SHADER_STAGE_VERTEX_BIT});
            p.stages.back().info.loads.mask = 1;
            p.stages.push_back({VK_SHADER_STAGE_FRAGMENT_BIT});
        }
        for (int part : {-1, 0}) {
            if (p.mesh && part == 0) continue; // Native mesh has no vertex-input library.
            observed = {};
            const auto pipeline = build_graphics(p, state, targets, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, part, nullptr);
            if (part == -1) pipelines[kind] = pipeline;
            check(pipeline != VK_NULL_HANDLE && observed.calls == 1, name, part, "pipeline creation reached once");
            check(observed.vertex_input == !p.mesh, name, part, "vertex-input state presence");
            check(observed.input_assembly == !p.mesh, name, part, "input-assembly state presence");
            check(observed.bindings == (kind == 0 ? 1u : 0u), name, part, "vertex binding count");
            check(observed.attributes == (kind == 0 ? 1u : 0u), name, part, "vertex attribute count");
            if (kind == 0)
                check(observed.binding.binding == 2 && observed.binding.stride == 16, name, part, "ordinary vertex binding preserved");
            if (!p.mesh)
                check(observed.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, name, part, "input-assembly topology preserved");
            check(dynamic(VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE) == (kind == 0), name, part,
                  "dynamic stride only for ordinary vertex input");
            check(dynamic(VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY) == !p.mesh, name, part,
                  "dynamic topology retained for non-mesh graphics");
            check(dynamic(VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE) == !p.mesh, name, part,
                  "dynamic primitive restart retained for non-mesh graphics");
            const std::vector<VkShaderStageFlagBits> expected = part == 0 ? std::vector<VkShaderStageFlagBits>{}
                : p.mesh ? std::vector<VkShaderStageFlagBits>{VK_SHADER_STAGE_TASK_BIT_EXT, VK_SHADER_STAGE_MESH_BIT_EXT,
                                                             VK_SHADER_STAGE_FRAGMENT_BIT}
                         : std::vector<VkShaderStageFlagBits>{VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT};
            check(observed.stages == expected, name, part, "graphics stages preserved without fallback compute stages");
        }
    }
    state.vbuf[2].address = 0x1000;
    state.vbuf[2].size = 64;
    Program ordinary, fallback, native_mesh;
    fallback.fallback = true;
    native_mesh.mesh = true;
    replay_vertex_binding(ordinary, pipelines[0], state);
    check(vertex_binds == 1 && model_stride_valid, "sequence", -1, "first ordinary draw sets strides");
    replay_vertex_binding(fallback, pipelines[2], state);
    check(vertex_binds == 1 && !model_stride_valid, "sequence", -1, "fallback invalidates stride without a vertex bind");
    replay_vertex_binding(ordinary, pipelines[0], state);
    check(vertex_binds == 2 && model_stride_valid, "sequence", -1, "third draw rebinds identical buffers after fallback");
    check(buffer_lookups == 1, "sequence", -1, "resolved buffer reference remains cached");
    replay_vertex_binding(ordinary, pipelines[0], state);
    check(vertex_binds == 2 && pipeline_binds == 3, "sequence", -1, "repeated ordinary draw still skips redundant binds");
    replay_vertex_binding(native_mesh, pipelines[1], state);
    replay_vertex_binding(ordinary, pipelines[0], state);
    check(vertex_binds == 2 && model_stride_valid, "sequence", -1, "native mesh without vertex-input state preserves strides");
    check(binding_errors == 0, "sequence", -1, "intercepted bind arguments are intact");

    // RX_VK_DYNAMIC_VERTEX_INPUT: the pipelines again, with the vertex layout the draw's
    const auto make = [](int kind) {
        Program p;
        p.mesh = kind == 1;
        p.fallback = kind == 2;
        if (kind == 1) {
            p.stages = {{VK_SHADER_STAGE_TASK_BIT_EXT}, {VK_SHADER_STAGE_MESH_BIT_EXT}, {VK_SHADER_STAGE_FRAGMENT_BIT}};
        } else {
            if (p.fallback) p.stages = {{VK_SHADER_STAGE_COMPUTE_BIT}, {VK_SHADER_STAGE_COMPUTE_BIT}};
            p.stages.push_back({VK_SHADER_STAGE_VERTEX_BIT});
            p.stages.back().info.loads.mask = 1;
            p.stages.push_back({VK_SHADER_STAGE_FRAGMENT_BIT});
        }
        return p;
    };
    const auto pack = [](uint32_t fmt, uint32_t stream, uint32_t offset) {
        nvn_va_st a{};
        a.fmt = fmt, a.stream = stream, a.offset = offset;
        uint32_t w;
        std::memcpy(&w, &a, 4);
        return w;
    };
    NvnState other = state;   // (another layout of the same stream: another format, 4 bytes on)
    other.vattr[0] = pack(3, 2, 4);
    dev.vertex_input_dynamic = true;
    VkPipeline dynamic_pipelines[3]{};
    for (int kind = 0; kind < 3; ++kind) {
        const char* name = kind == 0 ? "dynamic ordinary" : kind == 1 ? "dynamic native mesh" : "dynamic fallback";
        const Program p = make(kind);
        for (int part : {-1, 0, 1, 2, 3}) {
            if (p.mesh && part == 0) continue;
            if (kind != 0 && part > 0) continue;
            observed = {};
            const auto pipeline = build_graphics(p, state, targets, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, part, nullptr);
            if (part == -1) dynamic_pipelines[kind] = pipeline;
            check(pipeline != VK_NULL_HANDLE && observed.calls == 1, name, part, "pipeline creation reached once");
            if (part > 0) {   // (the libraries without vertex input: as without the switch, so the same for the driver's cache)
                check(dynamic(VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE) && !dynamic(VK_DYNAMIC_STATE_VERTEX_INPUT_EXT), name, part,
                      "a library without vertex input keeps the stride state");
                continue;
            }
            check(observed.vertex_input == !p.mesh, name, part, "vertex-input state presence");
            check(observed.bindings == 0 && observed.attributes == 0, name, part, "no vertex layout in the pipeline");
            check(dynamic(VK_DYNAMIC_STATE_VERTEX_INPUT_EXT) == (kind == 0), name, part,
                  "dynamic vertex input only for ordinary vertex input (VUID-VkGraphicsPipelineCreateInfo-pDynamicStates-07067)");
            check(!dynamic(VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE), name, part, "no dynamic stride beside the dynamic layout");
            check(dynamic(VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY) == !p.mesh, name, part, "dynamic topology retained for non-mesh graphics");
        }
    }
    {   // the keys: the layout left out where the draw sets it, kept in the notes' either way
        const Program o = make(0), f = make(2);
        const auto key = [&](const Program& p, const NvnState& s) {
            return pipeline_key(p, s, targets, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
        };
        const auto note = [&](const Program& p, const NvnState& s) {
            return pipeline_note_key(p, s, targets, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
        };
        check(key(o, state) == key(o, other), "keys", 1, "two layouts, one pipeline key with the layout dynamic");
        check(note(o, state) != note(o, other), "keys", 1, "the notes keep each layout with the layout dynamic");
        check(key(f, state) == key(f, other), "keys", 1, "the fallback's key has no layout");
        dev.vertex_input_dynamic = false;
        check(key(o, state) != key(o, other), "keys", 0, "two layouts, two pipeline keys without the switch");
        check(key(o, state) == note(o, state) && key(o, other) == note(o, other), "keys", 0,
              "the notes' key is the key without the switch");
        check(key(f, state) == key(f, other), "keys", 0, "the fallback's key has no layout");
        // the draw's layout is the one the pipeline held without the switch
        VkDeviceSize strides[16]{};
        strides[2] = 16;
        VkVertexInputBindingDescription2EXT b[16];
        VkVertexInputAttributeDescription2EXT a[16];
        uint32_t na = 0;
        const uint32_t nb = vertex_input_of(*vertex_info(o), other, strides, b, a, &na);
        observed = {};
        build_graphics(o, other, targets, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, -1, nullptr);
        check(nb == observed.bindings && na == observed.attributes && nb == 1 && na == 1 && b[0].binding == observed.binding.binding &&
              b[0].stride == observed.binding.stride && b[0].inputRate == observed.binding.inputRate && b[0].divisor == 1 &&
              a[0].location == observed.attribute.location && a[0].binding == observed.attribute.binding &&
              a[0].format == observed.attribute.format && a[0].offset == observed.attribute.offset && a[0].offset == 4,
              "layout", -1, "the draw's layout is the pipeline's without the switch");
        dev.vertex_input_dynamic = true;
    }
    // the draws: the layout set once while it stays, again after a pipeline whose vertex input is not dynamic
    bound_state = CmdBound{};   // (nothing bound: the pipeline, the streams, the layout)
    model_stride_valid = model_input_valid = false;
    const unsigned sets0 = input_sets;
    const Program dyn_ordinary = make(0), dyn_mesh = make(1), dyn_fallback = make(2);   // (with their stages: vertex_info)
    replay_vertex_binding(dyn_ordinary, dynamic_pipelines[0], state);
    check(input_sets == sets0 + 1 && model_draw_valid(dynamic_pipelines[0]), "dynamic sequence", -1, "the first draw sets its layout");
    check(set_bindings.size() == 1 && set_bindings[0].binding == 2 && set_bindings[0].stride == 16 &&
          set_bindings[0].inputRate == VK_VERTEX_INPUT_RATE_VERTEX && set_bindings[0].divisor == 1 && set_attributes.size() == 1 &&
          set_attributes[0].location == 0 && set_attributes[0].binding == 2 && set_attributes[0].format == VK_FORMAT_R32_SFLOAT &&
          set_attributes[0].offset == 0, "dynamic sequence", -1, "the layout set is the draw's, with the stride bound");
    replay_vertex_binding(dyn_ordinary, dynamic_pipelines[0], state);
    check(input_sets == sets0 + 1, "dynamic sequence", -1, "the same layout is not set again");
    replay_vertex_binding(dyn_ordinary, dynamic_pipelines[0], other);
    check(input_sets == sets0 + 2 && set_attributes[0].format == VK_FORMAT_R32G32_SFLOAT && set_attributes[0].offset == 4,
          "dynamic sequence", -1, "another layout, the same pipeline: set");
    replay_vertex_binding(dyn_fallback, dynamic_pipelines[2], state);
    check(!model_input_valid && input_sets == sets0 + 2, "dynamic sequence", -1, "the fallback's pipeline replaces the layout");
    replay_vertex_binding(dyn_ordinary, dynamic_pipelines[0], other);
    check(input_sets == sets0 + 3 && model_draw_valid(dynamic_pipelines[0]), "dynamic sequence", -1, "set again after the fallback");
    replay_vertex_binding(dyn_mesh, dynamic_pipelines[1], state);
    replay_vertex_binding(dyn_ordinary, dynamic_pipelines[0], other);
    check(input_sets == sets0 + 4 && model_draw_valid(dynamic_pipelines[0]), "dynamic sequence", -1, "set again after a mesh pipeline");
    NvnState zeros = state;   // (no Vulkan format: the zeros, as the integer input its program was translated for)
    zeros.vattr[0] = pack(2, 2, 0);
    replay_vertex_binding(dyn_ordinary, dynamic_pipelines[0], zeros);
    check(input_sets == sets0 + 5 && set_attributes.size() == 1 && set_attributes[0].binding == 15 &&
          set_attributes[0].format == VK_FORMAT_R32_UINT && set_bindings.size() == 1 && set_bindings[0].binding == 15 &&
          set_bindings[0].stride == 0, "dynamic sequence", -1,
          "an unset attribute reads binding 15's zeros as its type (VUID-vkCmdDraw-Input-08734)");
    check(binding_errors == 0, "dynamic sequence", -1, "intercepted bind arguments are intact");
    if (failures) return 1;
    std::puts("fallback pipeline state: ordinary, native mesh and fallback pass (5 pipeline creations)");
    std::puts("vertex cache sequence: ordinary/fallback/ordinary rebinds; ordinary/native reuse retained");
    std::puts("dynamic vertex input: no layout in the pipelines or their keys, the notes' keys keep it, the draw sets it once a change");
    return 0;
}
"""


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--source", type=Path, default=ROOT / "gpu/vk/vk_draw.cpp")
    args = parser.parse_args()
    source = args.source.read_text(encoding="utf-8")
    fixture = HEAD.replace("/* TARGETS */", block(source, "struct Targets {") + ";")
    fixture = fixture.replace("/* VERTEX_INFO */", block(source, "const Shader::Info* vertex_info("))
    signature = "(const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology topo) {"
    for token, marker in [("MIX", "inline uint64_t mix("), ("TOPOLOGY_CLASS", "int topology_class(VkPrimitiveTopology t) {"),
                          ("PIPELINE_KEY_OF", "uint64_t pipeline_key_of("), ("PIPELINE_KEY", "uint64_t pipeline_key" + signature),
                          ("PIPELINE_NOTE_KEY", "uint64_t pipeline_note_key" + signature)]:
        fixture = fixture.replace("/* " + token + " */", block(source, marker))
    fixture = fixture.replace("/* BUILD_GRAPHICS */", block(source, "VkPipeline build_graphics(const Program& p, "
                              "const NvnState& s, const Targets& at, VkPrimitiveTopology topo, int part, bool* cold) {"))
    # (the three vertex predicates are gpu/vk/draw_key.h's, which vk_draw.cpp includes; a --source from before the
    # header still has them in the file, and they are cut from it as they were)
    in_header = [m for m in ("bool vertex_bind_reuse(", "bool vertex_set_same(", "void vertex_bind_range(") if m not in source]
    if in_header and '#include "draw_key.h"' not in source:
        raise SystemExit("the source neither defines " + in_header[0] + " nor includes draw_key.h")
    cache = CACHE.replace("/* DRAW_KEY */", '#include "draw_key.h"\n' + "".join("using mkwvk::%s;\n" % m.split()[1][:-1] for m in in_header))
    # (the bound-state structs; DynFast's sizes are the line before it)
    at = source.index("constexpr int kDynF")
    cache = cache.replace("/* DYN_CONSTS */", source[at:source.index("\n", at)])
    for token, marker in [
            ("LAST_VB", "struct LastVb {"), ("VERTEX_SET", "struct VertexSet {"), ("VERTEX_INPUT_SET", "struct VertexInputSet {"),
            ("KEPT_VERTEX", "struct KeptVertex {"),
            ("INDEX_BIND", "struct IndexBind {"), ("DYN_STATE", "struct DynState {"), ("DYN_FAST", "struct DynFast {"),
            ("DESC_BOUND", "struct DescBound {"), ("CMD_BOUND", "struct CmdBound {"),
            ("VERTEX_BIND_REUSE", "bool vertex_bind_reuse("),
            ("VERTEX_SET_SAME", "bool vertex_set_same("),
            ("VERTEX_BIND_RANGE", "void vertex_bind_range("),
            ("VERTEX_INPUT_OF", "uint32_t vertex_input_of("), ("VERTEX_INPUT_BIND", "void vertex_input_bind("),
            ("BIND_PIPELINE", "if (pl != cb.pipeline) {")]:
        extracted = "" if marker in in_header else block(source, marker) + (";" if marker.startswith("struct ") else "")
        cache = cache.replace("/* " + token + " */", extracted)
    start = source.index("    uint64_t vaddr[16]{};")
    end = source.index("    if (g_fine) fine_ns[FT_VERTEX]", start)
    # (draw() reads vertex_complete after the block: whether the occlusion query may count the draw)
    cache = cache.replace("/* BIND_VERTICES */", source[start:end] + "    (void)vertex_complete;\n")
    with tempfile.TemporaryDirectory(prefix="longshot-fallback-pipeline-") as temp:
        cpp, exe = Path(temp) / "pipeline.cpp", Path(temp) / "pipeline.exe"
        cpp.write_text(fixture + cache + MAIN, encoding="utf-8")
        # (-Wno-narrowing: build_graphics takes the attributes' offsets from NVN's bit fields, promoted to int, as the renderer's
        # build allows: nx2/build.py builds it with -Wno-everything)
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-narrowing",
                        "-Wno-missing-field-initializers", "-I", str(args.headers), "-I", str(ROOT / "gpu/vk"),
                        str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
