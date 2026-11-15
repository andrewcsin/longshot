"""The cooperative matrix test's dispatch after its 5 s wait runs out, game-free. No GPU. A hazard on every GPU, reached when the
GPU runs late.

The test at start (gpu/vk/vk_coopmat.cpp run_shader, from coopmat_init) waits 5 s for its one dispatch. A dispatch not seen done
by then may still be running, and the fence, the command pool, the descriptor pool, the pipeline, the buffer and its memory it
uses must not be destroyed under it: it is waited for, without a limit, first. The real run_shader runs against a GPU that
finishes in time, one that does not, and a submit that fails (whose fence nothing will signal: no wait without a limit there).

    python -I -B tests/test_coopmat_safe_free.py --headers <Vulkan-Headers/include> [--cxx clang++] [--source <tree>]

--source <tree> reads another tree's sources (the negative control: a tree without the fix fails the late dispatch's checks).
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    start = text.index(marker)
    at = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[at] == "{") - (text[at] == "}")
        at += 1
    return text[start:at]


def compile_run(a, name, code, failures):
    with tempfile.TemporaryDirectory(prefix="coopmat-safe-free-") as tmp:
        cpp, exe = Path(tmp) / (name + ".cpp"), Path(tmp) / (name + ".exe")
        cpp.write_text(code, encoding="utf-8")
        r = subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                            "-Wno-missing-field-initializers", "-I" + str(a.headers), str(cpp), "-o", str(exe)],
                           capture_output=True, text=True, timeout=300)
        if r.returncode:
            failures.append("%s: the fixture did not build: %s" % (name, (r.stdout + r.stderr).strip()[-600:]))
            return
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        if r.returncode:
            failures.append("%s: %s" % (name, (r.stdout + r.stderr).strip()[-600:]))


FIXTURE = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
static int failed;
static void check(bool ok, const char* what) { if (!ok) { std::printf("FAIL: %s\n", what); failed++; } }

// ---- a GPU whose dispatch may not finish within a bounded wait; destroying what it uses while it runs is a fault ----
const uint32_t DONE = 0xd0d0d0d0u;   // (what the dispatch writes into the buffer's first word when it finishes)
bool gpu_busy = false, stuck = false, submit_fails = false, fence_submitted = false;
int faults = 0, unbounded_waits = 0, endless_waits = 0, made = 0, destroyed = 0;
uint32_t buffer_words[64];
void reset() {
    gpu_busy = stuck = submit_fails = fence_submitted = false;
    faults = unbounded_waits = endless_waits = made = destroyed = 0;
    std::memset(buffer_words, 0, sizeof buffer_words);
}
template <class T> T made_one(uintptr_t v) { made++; return (T)v; }
// (the fence, the pools, the pipeline, the buffer and its memory: what the dispatch uses. The module, the pipeline layout and the
// set layout may go once the pipeline and the set are made)
void gone(bool used_by_the_dispatch) { destroyed++; faults += used_by_the_dispatch && gpu_busy; }

VkResult vkCreateBuffer(VkDevice, const VkBufferCreateInfo*, const VkAllocationCallbacks*, VkBuffer* b) {
    *b = made_one<VkBuffer>(10); return VK_SUCCESS;
}
void vkGetBufferMemoryRequirements(VkDevice, VkBuffer, VkMemoryRequirements* r) { *r = {sizeof buffer_words, 16, 1}; }
void vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p) {
    *p = {};
    p->memoryTypeCount = 1;
    p->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}
VkResult vkAllocateMemory(VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*, VkDeviceMemory* m) {
    *m = made_one<VkDeviceMemory>(11); return VK_SUCCESS;
}
VkResult vkBindBufferMemory(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize) { return VK_SUCCESS; }
VkResult vkMapMemory(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void** p) {
    *p = buffer_words; return VK_SUCCESS;
}
VkResult vkCreateDescriptorSetLayout(VkDevice, const VkDescriptorSetLayoutCreateInfo*, const VkAllocationCallbacks*,
                                     VkDescriptorSetLayout* l) {
    *l = made_one<VkDescriptorSetLayout>(12); return VK_SUCCESS;
}
VkResult vkCreatePipelineLayout(VkDevice, const VkPipelineLayoutCreateInfo*, const VkAllocationCallbacks*, VkPipelineLayout* l) {
    *l = made_one<VkPipelineLayout>(13); return VK_SUCCESS;
}
VkResult vkCreateDescriptorPool(VkDevice, const VkDescriptorPoolCreateInfo*, const VkAllocationCallbacks*, VkDescriptorPool* p) {
    *p = made_one<VkDescriptorPool>(14); return VK_SUCCESS;
}
VkResult vkAllocateDescriptorSets(VkDevice, const VkDescriptorSetAllocateInfo*, VkDescriptorSet* s) {
    *s = (VkDescriptorSet)(uintptr_t)15; return VK_SUCCESS;   // (freed with its pool)
}
void vkUpdateDescriptorSets(VkDevice, uint32_t, const VkWriteDescriptorSet*, uint32_t, const VkCopyDescriptorSet*) {}
VkResult vkCreateCommandPool(VkDevice, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*, VkCommandPool* p) {
    *p = made_one<VkCommandPool>(16); return VK_SUCCESS;
}
VkResult vkAllocateCommandBuffers(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer* c) {
    *c = (VkCommandBuffer)17; return VK_SUCCESS;   // (freed with its pool)
}
VkResult vkBeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*) { return VK_SUCCESS; }
void vkCmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline) {}
void vkCmdBindDescriptorSets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkDescriptorSet*,
                             uint32_t, const uint32_t*) {}
void vkCmdDispatch(VkCommandBuffer, uint32_t, uint32_t, uint32_t) {}
void vkCmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo*) {}
VkResult vkEndCommandBuffer(VkCommandBuffer) { return VK_SUCCESS; }
VkResult vkCreateFence(VkDevice, const VkFenceCreateInfo*, const VkAllocationCallbacks*, VkFence* f) {
    fence_submitted = false;
    *f = made_one<VkFence>(18); return VK_SUCCESS;
}
VkResult vkQueueSubmit2(VkQueue, uint32_t, const VkSubmitInfo2*, VkFence) {
    if (submit_fails) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    gpu_busy = fence_submitted = true;
    return VK_SUCCESS;
}
VkResult vkWaitForFences(VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t timeout) {
    if (!fence_submitted) {   // (nothing will signal it: a bounded wait runs out, one without a limit never returns)
        endless_waits += timeout == UINT64_MAX;
        return timeout == UINT64_MAX ? VK_SUCCESS : VK_TIMEOUT;
    }
    if (!gpu_busy) return VK_SUCCESS;
    if (stuck && timeout != UINT64_MAX) return VK_TIMEOUT;
    unbounded_waits += timeout == UINT64_MAX;
    buffer_words[0] = DONE;   // (the GPU gets to it)
    gpu_busy = false;
    return VK_SUCCESS;
}
void vkDestroyFence(VkDevice, VkFence, const VkAllocationCallbacks*) { gone(true); }
void vkDestroyCommandPool(VkDevice, VkCommandPool, const VkAllocationCallbacks*) { gone(true); }
void vkDestroyDescriptorPool(VkDevice, VkDescriptorPool, const VkAllocationCallbacks*) { gone(true); }
void vkDestroyPipeline(VkDevice, VkPipeline, const VkAllocationCallbacks*) { gone(true); }
void vkDestroyBuffer(VkDevice, VkBuffer, const VkAllocationCallbacks*) { gone(true); }
void vkFreeMemory(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*) { gone(true); }
void vkDestroyShaderModule(VkDevice, VkShaderModule, const VkAllocationCallbacks*) { gone(false); }
void vkDestroyPipelineLayout(VkDevice, VkPipelineLayout, const VkAllocationCallbacks*) { gone(false); }
void vkDestroyDescriptorSetLayout(VkDevice, VkDescriptorSetLayout, const VkAllocationCallbacks*) { gone(false); }

namespace mkwvk {
struct { VkDevice device = (VkDevice)1; VkPhysicalDevice physical = (VkPhysicalDevice)2; VkQueue queue = (VkQueue)3;
         uint32_t queue_family = 0; VkShaderStageFlags sg32_stages = VK_SHADER_STAGE_COMPUTE_BIT; } dev;
struct IntelDriverGate { IntelDriverGate() {} ~IntelDriverGate() {} };
void logf(const char*, ...) {}
VkResult extern_guarded_shader_module(const VkShaderModuleCreateInfo*, VkShaderModule* m) {
    *m = made_one<VkShaderModule>(19); return VK_SUCCESS;
}
VkResult extern_guarded_compute(VkPipelineCache, const VkComputePipelineCreateInfo*, VkPipeline* p) {
    *p = made_one<VkPipeline>(20); return VK_SUCCESS;
}
// (no other stand-ins: run_shader calls only the above)
/* ACTUAL */
} // namespace mkwvk

int main() {
    const std::vector<uint32_t> code(5, 0x07230203u);
    std::vector<uint32_t> data(16, 0);
    reset();
    check(mkwvk::run_shader(code, data) && data[0] == DONE, "a dispatch done in time: its words read back, as before");
    check(!faults && !unbounded_waits && destroyed == made, "a dispatch done in time: everything destroyed after it, once, as before");

    reset(), stuck = true, data.assign(16, 0);
    check(!mkwvk::run_shader(code, data) && data[0] == 0, "a dispatch not done in 5 s is not taken as done, as before");
    check(!faults, "a dispatch not done in 5 s: its fence, pools, pipeline, buffer and memory are not destroyed while it may still run");
    check(unbounded_waits == 1, "a dispatch not done in 5 s is waited for, without a limit, before they are destroyed");
    check(destroyed == made, "a dispatch not done in 5 s: everything is still destroyed once (nothing kept)");

    reset(), submit_fails = true, data.assign(16, 0);
    check(!mkwvk::run_shader(code, data) && data[0] == 0, "a dispatch whose submit failed is not taken as done, as before");
    check(!endless_waits, "a dispatch whose submit failed: nothing waits without a limit for a fence nothing will signal");
    check(!faults && destroyed == made, "a dispatch whose submit failed: everything destroyed once, as before");
    return failed ? 1 : 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--headers", type=Path, required=True)
    p.add_argument("--cxx", default="c++")
    p.add_argument("--source", type=Path, default=ROOT)
    a = p.parse_args()
    coopmat = (a.source.resolve() / "gpu" / "vk" / "vk_coopmat.cpp").read_text(encoding="utf-8")
    failures = []
    actual = block(coopmat, "bool run_shader(const std::vector<uint32_t>& code, std::vector<uint32_t>& data) {")
    compile_run(a, "coopmat_run_shader", FIXTURE.replace("/* ACTUAL */", actual), failures)
    for f in failures:
        print("FAIL " + f)
    if failures:
        raise SystemExit("FAIL: %d" % len(failures))
    print("PASS: the cooperative matrix test's dispatch keeps what it uses until it is done")


if __name__ == "__main__":
    main()
