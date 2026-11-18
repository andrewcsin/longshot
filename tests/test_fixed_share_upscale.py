"""Run the production fixed shares' upscale (vk_draw.cpp fixed_share_upscale) with Vulkan spies: two dispatches of
shaders/fixed_share_upscale.comp, the edge pass at the input's size into an RGBA16F image of that size and the stretch at
the output's, each in an RX_VK_PASS_TIMING span of its name, a barrier between them, every binding a valid image, EASU's
constants for the ratio, the image made once (and logged once) and made again at a new size with the old one given back
120 presents later, EASU left out beyond 2x a side (33%), an image that cannot be made logged once and not tried again;
and the switches (RX_VK_TAAU_FXAA 0/1/2, RX_VK_FIXED_SHARE_EASU 0/1), both off giving the call back to the plain stretch.
Also fixed_share_network: the four keys (67%, 58%, 50%, 33%) and nothing near them. Each case is a process of its own, as
the switches are read once.

    python -I -B tests/test_fixed_share_upscale.py --cxx g++ --headers <Vulkan headers' include folder>
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ['--cxx', '{cxx}', '--headers', '{vulkan_headers}']
ROOT = Path(__file__).resolve().parents[1]


def block(text, signature):
    start = text.rindex(signature)   # (the definition, after the forward declaration)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


FIXTURE = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "gpu/vk/compat/longshot_env.h"
#include "gpu/vk/shaders/fixed_share_upscale_comp_spv.h"
using VmaAllocation = void*;
struct Texture { uint32_t width = 640, height = 360; VkFormat format = VK_FORMAT_B10G11R11_UFLOAT_PACK32; };
struct { bool push_descriptor = true; VkDevice device = nullptr; } dev;
template <class T> T handle(uintptr_t n) { return reinterpret_cast<T>(n); }
uintptr_t next_handle = 100;
uint64_t frame = 10;
unsigned images = 0, retired = 0, dispatches = 0, disturbed = 0, barriers = 0, logs = 0;
std::vector<std::string> events, logged;
bool image_fails = false;
unsigned image_tries = 0;
VkImage last_image = nullptr;
VkImageView mid_view = nullptr;
VkExtent3D mid_extent{};
struct Push { int32_t size[2]; int32_t mode, stage; uint32_t con[16]; } push{};
uint64_t texture_frame_no() { return frame; }
struct IntelDriverGate {};
struct BuiltinSpv { const uint32_t* code; size_t size; };
#define BUILTIN_SPV(words) BuiltinSpv{words, sizeof words}
VkResult vkCreateDescriptorSetLayout(VkDevice, const VkDescriptorSetLayoutCreateInfo* i, const VkAllocationCallbacks*, VkDescriptorSetLayout* p) {
    assert(i->bindingCount == 3 && (i->flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR));
    *p = handle<VkDescriptorSetLayout>(++next_handle); return VK_SUCCESS;
}
VkResult vkCreatePipelineLayout(VkDevice, const VkPipelineLayoutCreateInfo* i, const VkAllocationCallbacks*, VkPipelineLayout* p) {
    assert(i->pushConstantRangeCount == 1 && i->pPushConstantRanges[0].size == sizeof(Push));
    *p = handle<VkPipelineLayout>(++next_handle); return VK_SUCCESS;
}
VkResult guarded_shader_module(const VkShaderModuleCreateInfo* i, VkShaderModule* p) {
    assert(i->pCode == FIXED_SHARE_UPSCALE_COMP_SPV); *p = handle<VkShaderModule>(++next_handle); return VK_SUCCESS;
}
VkResult guarded_compute(VkPipelineCache, const VkComputePipelineCreateInfo*, VkPipeline* p) { *p = handle<VkPipeline>(++next_handle); return VK_SUCCESS; }
void vkDestroyShaderModule(VkDevice, VkShaderModule, const VkAllocationCallbacks*) {}
VkResult vkCreateSampler(VkDevice, const VkSamplerCreateInfo* i, const VkAllocationCallbacks*, VkSampler* p) {
    assert(i->magFilter == VK_FILTER_LINEAR && i->addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    *p = handle<VkSampler>(++next_handle); return VK_SUCCESS;
}
void vkDestroyImageView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}
void destroy_image(VkImage, VmaAllocation) { ++retired; }
bool create_image(const VkImageCreateInfo& i, VkImage& image, VmaAllocation& mem) {
    assert(i.format == VK_FORMAT_R16G16B16A16_SFLOAT && (i.usage & VK_IMAGE_USAGE_STORAGE_BIT) && (i.usage & VK_IMAGE_USAGE_SAMPLED_BIT));
    ++image_tries;
    if (image_fails) return false;
    ++images; mid_extent = i.extent; image = last_image = handle<VkImage>(++next_handle); mem = handle<void*>(++next_handle); return true;
}
VkResult vkCreateImageView(VkDevice, const VkImageViewCreateInfo* i, const VkAllocationCallbacks*, VkImageView* p) {
    assert(i->image == last_image && i->format == VK_FORMAT_R16G16B16A16_SFLOAT);
    *p = mid_view = handle<VkImageView>(++next_handle); return VK_SUCCESS;
}
void vkCmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo* d) {
    ++barriers;
    if (d->imageMemoryBarrierCount) {
        assert(d->pImageMemoryBarriers[0].image == last_image && d->pImageMemoryBarriers[0].newLayout == VK_IMAGE_LAYOUT_GENERAL);
        events.push_back("layout");
    } else {
        assert(d->memoryBarrierCount == 1 && (d->pMemoryBarriers[0].srcAccessMask & VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT) &&
               (d->pMemoryBarriers[0].dstAccessMask & VK_ACCESS_2_SHADER_SAMPLED_READ_BIT));
        events.push_back("barrier");
    }
}
void vkCmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline) { events.push_back("bind"); }
VkImageView bound[3]{};
void VKAPI_CALL push_set(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t count, const VkWriteDescriptorSet* w) {
    assert(count == 3);
    for (uint32_t i = 0; i < 3; i++) { assert(w[i].dstBinding == i && w[i].pImageInfo->imageView); bound[i] = w[i].pImageInfo->imageView; }
    assert(w[0].pImageInfo->sampler);
}
PFN_vkCmdPushDescriptorSetKHR vkCmdPushDescriptorSetKHR = push_set;
void vkCmdPushConstants(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t bytes, const void* p) {
    assert(bytes == sizeof(Push)); memcpy(&push, p, sizeof push);
}
void vkCmdDispatch(VkCommandBuffer, uint32_t x, uint32_t y, uint32_t z) {
    ++dispatches; assert(z == 1);
    assert(x == ((uint32_t)push.size[0] + 7) / 8 && y == ((uint32_t)push.size[1] + 7) / 8);
    char e[96]; snprintf(e, sizeof e, "stage%d %dx%d mode%d", push.stage, push.size[0], push.size[1], push.mode);
    events.push_back(e);
    if (push.stage == 0) assert(bound[0] == handle<VkImageView>(31) && bound[1] == mid_view && bound[2] == handle<VkImageView>(32));
    else assert(bound[0] == mid_view && bound[1] == mid_view && bound[2] == handle<VkImageView>(32));
}
void descriptors_disturbed() { ++disturbed; }
template <class... T> void logf(const char* f, T...) { ++logs; logged.push_back(f); }
unsigned count_logged(const char* part) {
    return (unsigned)std::count_if(logged.begin(), logged.end(), [&](const std::string& s) { return s.find(part) != std::string::npos; });
}
// (vk_gprof.h's span, as RX_VK_PASS_TIMING opens and closes it: here each one is an event with its label)
struct GprofSpan {
    GprofSpan(VkCommandBuffer, const char* label) { events.push_back(std::string("span ") + label); }
    ~GprofSpan() { events.push_back("end"); }
};
/* PRODUCTION */
float f(uint32_t u) { float v; memcpy(&v, &u, 4); return v; }
int keys_case() {
    const uint64_t yes[] = {0x6676619641320ba7ull, 0xf10782f9e58b6a7cull, 0x72ba090c70fe2614ull, 0x0775215f8da720e6ull};
    // (one bit off each, the gameplay networks, and nothing)
    const uint64_t no[] = {0x6676619641320ba6ull, 0xf10782f9e58b6a7dull, 0x72ba090c70fe2615ull, 0x0775215f8da720e7ull,
                           0x72ba090c70fe2604ull, 0xfd029a317a9a4b94ull, 0x9dc98871eb7fc101ull, 0};
    for (uint64_t k : yes)
        if (!fixed_share_network(k)) { printf("RED: %016llx (a fixed share's network) not taken\n", (unsigned long long)k); return 7; }
    for (uint64_t k : no)
        if (fixed_share_network(k)) { printf("RED: %016llx taken as a fixed share's network\n", (unsigned long long)k); return 7; }
    puts("PASS: the four keys and nothing near them");
    return 0;
}
int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string arg = argv[1];
    if (arg == "keys") return keys_case();
    Texture in, out;
    if (arg == "no-image") {   // (an image that cannot be made: the plain stretch, logged once, not tried every frame)
        image_fails = true;
        out.width = 1280, out.height = 720;
        auto run = [&] { return fixed_share_upscale(nullptr, handle<VkImageView>(31), handle<VkImageView>(32), &in, &out); };
        if (run() || run() || run()) { puts("RED: drawn without its image"); return 7; }
        if (image_tries != 1 || count_logged("could not be made") != 1 || dispatches) {
            printf("RED: %u tries, %u failure lines, %u dispatches\n", image_tries, count_logged("could not be made"), dispatches);
            return 7;
        }
        puts("PASS: no image: the plain stretch, said once, not tried again");
        return 0;
    }
    const int want = atoi(argv[1]);   // (the mode bits the switches give: 1 FXAA, 2 EASU, 4 FXAA's colours; 0: not drawn here)
    out.width = 1280, out.height = 720;
    auto run = [&] { return fixed_share_upscale(nullptr, handle<VkImageView>(31), handle<VkImageView>(32), &in, &out); };
    if (!want) {
        if (run()) { puts("RED: drawn with both passes off"); return 7; }
        assert(dispatches == 0 && images == 0);
        puts("PASS: both off: the plain stretch draws it");
        return 0;
    }
    if (!run()) { puts("RED: the fixed shares' two-pass upscale did not draw"); return 7; }
    const std::string stretch = want & 2 ? "span fixed shares' upscale: FSR 1 EASU" : "span fixed shares' upscale: linear stretch";
    const std::vector<std::string> first = {"layout", "bind", "span fixed shares' upscale: FXAA at the Render resolution",
                                            "stage0 640x360 mode" + std::to_string(want), "end", "barrier", stretch,
                                            "stage1 1280x720 mode" + std::to_string(want), "end"};
    if (events != first) {
        printf("RED: the dispatches were");
        for (auto& e : events) printf(" [%s]", e.c_str());
        puts("");
        return 7;
    }
    assert(images == 1 && mid_extent.width == 640 && mid_extent.height == 360 && disturbed == 1);
    assert(count_logged("image made") == 1 && count_logged("FSR 1's 2x") == 0);
    // (EASU's constants at 2x: ffxFsrPopulateEasuConstants)
    assert(f(push.con[0]) == 0.5f && f(push.con[1]) == 0.5f && f(push.con[2]) == -0.25f && f(push.con[3]) == -0.25f);
    assert(f(push.con[4]) == 1.0f / 640 && f(push.con[7]) == -1.0f / 360 && f(push.con[13]) == 4.0f / 360 && push.con[14] == 0);
    events.clear(); ++frame;
    assert(run() && images == 1 && events.size() == 8 && events[0] == "bind");   // (the same image, no second layout change)
    assert(count_logged("image made") == 1);   // (made once, not every frame)
    in.width = 1024, in.height = 576, out.width = 2048, out.height = 1152;   // (a new size: a new image, the old one kept)
    ++frame; events.clear();
    assert(run() && images == 2 && retired == 0 && mid_extent.width == 1024 && events[0] == "layout");
    assert(events[3] == "stage0 1024x576 mode" + std::to_string(want) && events[7] == "stage1 2048x1152 mode" + std::to_string(want));
    assert(count_logged("image made") == 2);
    frame += 119; assert(run() && retired == 0);
    frame += 1; assert(run() && retired == 1);   // (given back 120 presents after it was replaced)
    // (33%: 683x384 -> 2048x1152 is 3x a side, beyond FSR 1's 2x: the edge pass, then the linear stretch; with no edge pass,
    // nothing of this pass's own: the plain stretch)
    in.width = 683, in.height = 384; ++frame; events.clear();
    const int third = want & ~2;
    if (!(third & 1)) {
        if (run()) { puts("RED: 3x drawn with no edge pass"); return 7; }
    } else {
        assert(run() && events[3] == "stage0 683x384 mode" + std::to_string(third));
        if (events[6] != "span fixed shares' upscale: linear stretch" || events[7] != "stage1 2048x1152 mode" + std::to_string(third)) {
            printf("RED: 3x stretched by [%s] [%s]\n", events[6].c_str(), events[7].c_str());
            return 7;
        }
        assert(push.mode == third);
    }
    assert(count_logged("FSR 1's 2x") == ((want & 3) == 3 ? 1u : 0u));   // (said once, when the edge pass still runs)
    in.width = 640, in.height = 360; out.width = 1280; out.height = 720; ++frame; assert(run());
    out.format = VK_FORMAT_R16G16B16A16_SFLOAT; const unsigned before = dispatches;
    assert(!run() && dispatches == before);   // (only the packed output these networks write)
    puts("PASS: two passes, a barrier between, the image kept and retired");
}
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cxx', default='g++')
    parser.add_argument('--headers', required=True)
    parser.add_argument('--source-root', type=Path, default=ROOT)
    args = parser.parse_args()
    draw = (args.source_root / 'gpu/vk/vk_draw.cpp').read_text(encoding='utf-8')
    signature = 'static bool fixed_share_upscale(VkCommandBuffer cmd, VkImageView input_view, VkImageView output_view, const Texture* in,'
    if signature not in draw or not (args.source_root / 'gpu/vk/shaders/fixed_share_upscale_comp_spv.h').is_file():
        raise SystemExit('RED: vk_draw.cpp has no fixed_share_upscale (the fixed shares are stretched without an edge pass)')
    keys = block(draw, 'bool fixed_share_network(uint64_t key)')
    fixture = FIXTURE.replace('/* PRODUCTION */', 'static ' + keys + '\n' + block(draw, signature))
    with tempfile.TemporaryDirectory(prefix='fixed-share-upscale-') as folder:
        cpp, exe = Path(folder) / 'test.cpp', Path(folder) / 'test.exe'
        cpp.write_text(fixture, encoding='utf-8')
        subprocess.run([args.cxx, '-std=c++20', '-O1', '-I' + str(args.source_root), '-I' + args.headers, str(cpp), '-o', str(exe)],
                       check=True)
        # (RX_VK_TAAU_FXAA, RX_VK_FIXED_SHARE_EASU -> the mode bits)
        for fxaa, easu, want in ((None, None, 3), ('1', '1', 3), ('2', None, 7), ('0', None, 2), (None, '0', 1), ('0', '0', 0)):
            env = {k: v for k, v in os.environ.items() if k not in ('RX_VK_TAAU_FXAA', 'RX_VK_FIXED_SHARE_EASU')}
            if fxaa is not None:
                env['RX_VK_TAAU_FXAA'] = fxaa
            if easu is not None:
                env['RX_VK_FIXED_SHARE_EASU'] = easu
            subprocess.run([str(exe), str(want)], env=env, check=True)
        for case in ('keys', 'no-image'):
            subprocess.run([str(exe), case], check=True)
    print('fixed shares\' upscale: two passes, the barrier, the image\'s life and the switches pass')


if __name__ == '__main__':
    main()
