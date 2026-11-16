"""Memory priorities (VK_EXT_memory_priority): asked for where the device has it, and every VMA pool and allocation given one.

Where VRAM is overcommitted the driver or the OS moves the lowest priority to system memory first. VMA gives an allocation a
priority only with VMA_ALLOCATOR_CREATE_EXT_MEMORY_PRIORITY_BIT, and a pool or a dedicated allocation left at its zero-initialised
0.0 would be the lowest of all, below the host-visible streams: these checks keep every one set.

python -I -B tests/test_memory_priority.py
"""
from pathlib import Path
import re
import unittest
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

VK = Path(__file__).resolve().parents[1] / "gpu" / "vk"


class MemoryPriorityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.vma = (VK / "vk_vma.cpp").read_text(encoding="utf-8")
        cls.main = (VK / "vk_main.cpp").read_text(encoding="utf-8")

    def test_asked_for_with_its_feature_and_a_switch(self):
        self.assertIn('optional(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME, memory_priority)', self.main)
        self.assertIn('getenv("RX_VK_MEMORY_PRIORITY")', self.main)
        self.assertIn("memory_priority && mem_priority.memoryPriority", self.main)
        self.assertIn("memory_priority_set(memory_priority);", self.main)
        self.assertIn("VMA_ALLOCATOR_CREATE_EXT_MEMORY_PRIORITY_BIT", block(self.vma, "bool vma_init("))

    def test_every_pool_has_a_priority(self):
        pools = len(re.findall(r"VmaPoolCreateInfo pi\{\};", self.vma))
        self.assertGreaterEqual(pools, 3)
        self.assertEqual(pools, len(re.findall(r"\bpi\.priority = ", self.vma)))

    def test_every_allocation_info_has_a_priority(self):
        made = len(re.findall(r"VmaAllocationCreateInfo (ai|sai)\{\};", self.vma))
        # (the three pools' representative infos only find a memory type: no allocation is made with them)
        finders = len(re.findall(r"vmaFindMemoryTypeIndexForImageInfo", self.vma))
        self.assertEqual(made - finders, len(re.findall(r"\b(ai|sai)\.priority = ", self.vma)))

    def test_render_targets_highest_host_visible_lowest(self):
        self.assertIn("kPriorityDrawn = 1.0f, kPriorityHostVisible = 0.1f", self.vma)
        self.assertIn("pi.priority = kPriorityDrawn;", block(self.vma, "VmaPool target_images_pool()"))
        self.assertIn("ai.priority = host_visible ? kPriorityHostVisible : 0.5f;", self.vma)


if __name__ == "__main__":
    unittest.main()
