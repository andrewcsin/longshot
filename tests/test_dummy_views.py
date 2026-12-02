"""Without nullDescriptor, a texture or storage image that does not resolve must get a dummy view, never VK_NULL_HANDLE
(VUID-VkWriteDescriptorSet-descriptorType-02997). Runs the real make_dummies against stubbed Vulkan calls."""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]


def block(source, marker):
    start = source.index(marker)
    at = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[at] == '{') - (source[at] == '}')
        at += 1
    return source[start:at]


FIXTURE = r'''
#include <vulkan/vulkan.h>
#include <cstdio>
#include <atomic>
#include <initializer_list>
#include <cstdlib>
typedef struct VmaAllocation_T* VmaAllocation;
struct { VkDevice device = (VkDevice)1; bool null_descriptor = false; VkPhysicalDevice physical = (VkPhysicalDevice)1; VkPhysicalDeviceFeatures features{}; } dev;
struct Texture {};
struct Dummies { Texture* tex[7]{}; VkImageView view[7]{}, depth_view[7]{}; } dummies;
thread_local VkCommandBuffer rec_cmd = VK_NULL_HANDLE;
static int images = 0, fail_image = -1, views = 0, cleared = 0, depth_clears = 0;
static VkFormat last_depth_view = VK_FORMAT_UNDEFINED;
static bool support_depth = false, support_d32 = true;
bool create_image(const VkImageCreateInfo&, VkImage& image, VmaAllocation& mem) {
    if (images++ == fail_image) return false;
    image = (VkImage)(uintptr_t)(0x100 + images), mem = (VmaAllocation)(uintptr_t)(0x200 + images);
    return true;
}
static int destroyed = 0;
void destroy_image(VkImage, VmaAllocation) { destroyed++; }
void logf(const char*, ...) {}
void vkCmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo*) {}
void vkCmdClearColorImage(VkCommandBuffer, VkImage, VkImageLayout, const VkClearColorValue*, uint32_t, const VkImageSubresourceRange*) { cleared++; }
void vkGetPhysicalDeviceFormatProperties2(VkPhysicalDevice, VkFormat format, VkFormatProperties2* props) {
    auto* features = static_cast<VkFormatProperties3*>(props->pNext);
    if (support_depth && (format == VK_FORMAT_D16_UNORM || (format == VK_FORMAT_D32_SFLOAT && support_d32)))
        features->optimalTilingFeatures = VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT |
                                          VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |
                                          VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT;
}
void vkCmdClearDepthStencilImage(VkCommandBuffer, VkImage, VkImageLayout, const VkClearDepthStencilValue* clear,
                                 uint32_t, const VkImageSubresourceRange* range) {
    if (clear->depth == 0.0f && range->aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT) depth_clears++;
}
VkResult vkCreateImageView(VkDevice, const VkImageViewCreateInfo* info, const VkAllocationCallbacks*, VkImageView* v) {
    if (info->subresourceRange.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT) last_depth_view = info->format;
    *v = (VkImageView)(uintptr_t)(0x300 + ++views);
    return VK_SUCCESS;
}
/* DUMMIES */
static void require(bool ok, const char* what) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); } }
int main(int argc, char** argv) {
    const char* c = argc > 1 ? argv[1] : "made";
    rec_cmd = (VkCommandBuffer)1;
    if (!std::strcmp(c, "made")) {
        dev.features.imageCubeArray = VK_TRUE;
        make_dummies();
        for (int v = 0; v < 7; v++) require(dummies.view[v] != VK_NULL_HANDLE, "every view type has a dummy view");
        require(images == 3 && cleared == 3, "three images made and cleared");
        make_dummies();
        require(images == 3, "made once");
    } else if (!std::strcmp(c, "depth") || !std::strcmp(c, "depth-d16")) {
        support_depth = true;
        support_d32 = !std::strcmp(c, "depth");
        dev.features.imageCubeArray = VK_TRUE;
        make_dummies();
        require(dummies.depth_view[VK_IMAGE_VIEW_TYPE_2D] != VK_NULL_HANDLE,
                "comparison binding needs a depth view when nullDescriptor is unavailable");
        require(dummies.depth_view[VK_IMAGE_VIEW_TYPE_CUBE_ARRAY] != VK_NULL_HANDLE,
                "comparison fallback preserves the cube-array view type");
        require(dummies.depth_view[VK_IMAGE_VIEW_TYPE_2D] != dummies.view[VK_IMAGE_VIEW_TYPE_2D],
                "comparison fallback must not use the color view");
        require(depth_clears == 1 && last_depth_view == (support_d32 ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_D16_UNORM),
                "clear a supported depth format, falling back to D16");
    } else if (!std::strcmp(c, "comparison")) {
        support_depth = true;
        Texture texture;
        for (bool table : {false, true}) {
            auto view = (VkImageView)1;
            auto* bound = &texture;
            guard_depth_comparison(view, bound, VK_FORMAT_R32_SFLOAT, false, table, 0, 0);
            require(view && bound, "a plain sample keeps the R32 view");
            guard_depth_comparison(view, bound, VK_FORMAT_D16_UNORM, true, table, 0, 0);
            require(view && bound, "a supported comparison keeps the actual depth view");
            guard_depth_comparison(view, bound, VK_FORMAT_R32_SFLOAT, true, table, 0, 0);
            require(!view && !bound, "an unsupported comparison drops the actual R32 view");
        }
    } else if (!std::strcmp(c, "no-cube-array")) {
        make_dummies();
        require(dummies.view[VK_IMAGE_VIEW_TYPE_CUBE_ARRAY] == VK_NULL_HANDLE, "no cube array view without imageCubeArray");
        require(dummies.view[VK_IMAGE_VIEW_TYPE_2D] != VK_NULL_HANDLE, "2D view made");
    } else if (!std::strcmp(c, "null-descriptor")) {
        dev.null_descriptor = true;
        make_dummies();
        require(images == 0 && dummies.view[1] == VK_NULL_HANDLE, "nothing made with nullDescriptor");
    } else if (!std::strcmp(c, "image-fails")) {
        fail_image = 1;
        make_dummies();
        require(destroyed == 1 && dummies.view[1] == VK_NULL_HANDLE, "the images made are given back");
    }
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--source', type=Path, default=ROOT)
    p.add_argument('--headers', type=Path, required=True)
    p.add_argument('--cxx', default='g++')
    a = p.parse_args()
    draw = (a.source / 'gpu/vk/vk_draw.cpp').read_text(encoding='utf-8')
    # (a storage image that does not resolve gets the dummy view too, not VK_NULL_HANDLE)
    assert 'if (!view && !dev.null_descriptor) view = VK_NULL_HANDLE;' not in draw, 'storage image written as VK_NULL_HANDLE'
    fixture = FIXTURE.replace('#include <cstdlib>', '#include <cstdlib>\n#include <cstring>\n#include <cstdint>')
    fixture = fixture.replace('/* DUMMIES */', '\n'.join(block(draw, marker) for marker in (
        'VkFormatFeatureFlags2 depth_compare_features(', 'void guard_depth_comparison(', 'void make_depth_dummies(', 'void make_dummies(')))
    with tempfile.TemporaryDirectory(prefix='dummy-views-') as tmp:
        cpp, exe = Path(tmp) / 'fixture.cpp', Path(tmp) / 'fixture.exe'
        cpp.write_text(fixture, encoding='utf-8')
        subprocess.run([a.cxx, '-std=c++20', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers',
                        '-Wno-unused-parameter', '-I' + str(a.headers), str(cpp), '-o', str(exe)], check=True)
        for case in ['depth', 'depth-d16', 'comparison', 'made', 'no-cube-array', 'null-descriptor', 'image-fails']:
            subprocess.run([str(exe), case], check=True, timeout=15)


if __name__ == '__main__':
    main()
