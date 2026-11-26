"""Run the renderer's dma-buf queue selection and submission with a fake Vulkan device."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import between, block

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

FIXTURE = r"""
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <vector>

struct {
    unsigned queue_family = 0;
    bool dma_buf_import = true, sparse_buffers = false;
    VkDevice device{};
    VkQueue queue{}, present_queue{}, dma_buf_sparse_queue{};
    std::mutex present_mu, present_queue_mu;
} dev;
struct { VkPhysicalDeviceFeatures features{}; } f;
bool requested[3]{};
VkQueue used{};
void vkGetDeviceQueue(VkDevice, uint32_t family, uint32_t index, VkQueue* out) {
    *out = requested[family] && !index ? (VkQueue)(uintptr_t)(family + 1) : VK_NULL_HANDLE;
}
void queue_flush_locked() {}
VkResult vkQueueBindSparse(VkQueue queue, uint32_t, const VkBindSparseInfo*, VkFence) {
    used = queue;
    return VK_SUCCESS;
}
bool check(bool graphics_sparse, bool separate_sparse, bool feature, unsigned expected_queue) {
    dev.dma_buf_sparse_queue = used = VK_NULL_HANDLE;
    requested[0] = true;
    requested[1] = requested[2] = false;
    std::vector<VkQueueFamilyProperties> families(3);
    for (auto& family : families) family.queueCount = 1;
    families[0].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    families[1].queueFlags = VK_QUEUE_COMPUTE_BIT;
    if (graphics_sparse) families[0].queueFlags |= VK_QUEUE_SPARSE_BINDING_BIT;
    if (separate_sparse) families[2].queueFlags |= VK_QUEUE_SPARSE_BINDING_BIT;
    f.features.sparseBinding = feature;
    [[maybe_unused]] auto queues = [](uint32_t family, uint32_t count) { requested[family] = count == 1; };
    @SELECT@
    @FETCH@
    auto import = [] {
        uint64_t lo = 0, hi = 80ull << 20, piece = 64ull << 20;
        @GATE@
        VkBindSparseInfo si{};
        VkFence fence{};
        VkResult res;
        @BIND@
        return res == VK_SUCCESS;
    };
    return import() == !!expected_queue && (uintptr_t)used == expected_queue;
}
int main() {
    if (!check(false, true, true, 3)) { puts("split sparse family cannot bind the 80 MiB pool"); return 1; }
    if (!check(true, true, true, 1)) return 2;
    if (!check(false, false, true, 0)) return 3;
    if (!check(false, true, false, 0)) return 4;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--headers", required=True)
    args = parser.parse_args()
    vk = ROOT / "gpu/vk"
    device = (vk / "vk_main.cpp").read_text(encoding="utf-8")
    memory = (vk / "vk_memory.cpp").read_text(encoding="utf-8")
    pieces = block(memory, "bool import_dma_buf_pieces(")
    source = FIXTURE.replace("@SELECT@", between(device, "dev.sparse_buffers =", "    {   // (longshot) what this PC is"))
    source = source.replace("@FETCH@", between(device, "vkGetDeviceQueue(dev.device, dev.queue_family", "    dev.present_queue ="))
    source = source.replace("@GATE@", between(memory, "if (hi - lo > piece &&", "    radv_import_headroom"))
    source = source.replace("@BIND@", between(pieces, "std::lock_guard qk(dev.present_mu);", "        }"))
    with tempfile.TemporaryDirectory() as tmp:
        cpp = Path(tmp) / "queue.cpp"
        exe = Path(tmp) / "queue.exe"
        cpp.write_text(source, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-I" + args.headers, str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
