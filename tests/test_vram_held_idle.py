"""VRAM held for nothing: the BC3 scratch is made for the layers its passes take, and frame generation's images are let go
when it is off.

The scratch (vk_texture.cpp bc_scratch_make) was 2048 x 2048 x 8 RGBA8 and a 32 MB output buffer, 160 MB held for the whole
run (RX_VK_BC_IDLE_S), while a pass took one layer (RX_VK_BC_LAYERS, 1 by default): 140 MB never touched, on every card that
keeps ASTC as BC3 (under 8.5 GB, integrated GPUs, the Steam Deck). Frame interpolation's images (vk_framegen.cpp) and FSR 3.1's
(vk_fsr3fi.cpp) were let go only when the window's size changed: about 150 MB at 2560x1440 2x, 800 MB at 4K 8x, kept for the
run by a player who tried it and turned it off. These checks keep both.

python -I -B tests/test_vram_held_idle.py
"""
from pathlib import Path
import unittest
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


class BcScratchLayersTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tex = (VK / "vk_texture.cpp").read_text(encoding="utf-8")

    def test_one_layer_by_default_and_at_most_eight(self):
        f = block(self.tex, "uint32_t bc_layers()")
        self.assertIn('getenv("RX_VK_BC_LAYERS")', f)
        self.assertIn("1u, kBcLayers)", f)
        self.assertIn(": 1u;", f)

    def test_the_scratch_and_its_buffer_are_made_for_those_layers(self):
        for name in ("bool bc_scratch_make()", "bool bc_scratch2_make()"):
            make = block(self.tex, name)
            self.assertIn("ii.arrayLayers = bc_layers();", make, name)
            self.assertIn("0, 1, 0, bc_layers()}", make, name)
            self.assertNotIn("kBcLayers", make, name)
        self.assertIn("(kBcDim / 4) * bc_layers() * 16", block(self.tex, "bool bc_scratch_make()"))
        self.assertNotIn("kBcLayers", block(self.tex, "bool bc_scratch_layout("))

    def test_no_pass_takes_more_layers_than_the_scratch_has(self):
        upload = block(self.tex, "bool upload_astc_gpu(Texture& tex")
        self.assertIn("const uint32_t run = bc_layers();", upload)
        copy = block(self.tex, "bool texture_copy_into_bc(")
        self.assertIn("l0 += bc_layers()", copy)
        self.assertIn("std::min(bc_layers(), layers - l0)", copy)
        self.assertNotIn("kBcLayers", copy)


class FramegenIdleTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fg = (VK / "vk_framegen.cpp").read_text(encoding="utf-8")
        cls.fi = (VK / "vk_fsr3fi.cpp").read_text(encoding="utf-8")
        cls.replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")

    def test_each_present_asks(self):
        self.assertIn("framegen_idle();", self.replay)

    def test_off_for_a_while_drains_then_drops(self):
        idle = block(self.fg, "void framegen_idle()")
        self.assertIn("kIdlePresents = 120", idle)
        self.assertIn("off = on ? 0 : off + 1;", idle)
        self.assertIn("!fg.w", idle)
        # (the display thread and the GPU done with the sets before they go, as ensure_size does)
        for part in ("fg.jobs.empty()", "device_wait_idle_locked();", "drop_size();"):
            self.assertIn(part, idle, part)
        self.assertLess(idle.index("device_wait_idle_locked();"), idle.index("drop_size();"))

    def test_fsr3_interpolation_goes_too_and_its_dead_images_are_freed(self):
        idle = block(self.fg, "void framegen_idle()")
        self.assertIn("fsr3fi::frames_wanted()", idle)
        self.assertIn("fsr3fi::release();", idle)
        release = block(self.fi, "void release()")
        for part in ("drop_image(", "g.ready = 0;", "free_dead();"):
            self.assertIn(part, release, part)


class RecordingMemoryTests(unittest.TestCase):
    """A recording slot's stream (1 MB, grown on demand) and descriptor pool (half, made whole after one ran out)."""
    @classmethod
    def setUpClass(cls):
        cls.draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")

    def test_the_stream_starts_at_1_mb_and_still_grows(self):
        self.assertIn('stream_grow_off() ? 24u : 1u) << 20;', self.draw)

    def test_a_pool_starts_at_half_and_is_made_whole_after_running_out(self):
        first = block(self.draw, "uint32_t pool_shift_first()")
        self.assertIn('getenv("RX_VK_DESC_POOL_GROW")', first)
        make = block(self.draw, "VkDescriptorPool make_pool(uint32_t shift = 0)")
        self.assertIn("div0 << std::min(shift, 4u)", make)
        begin = block(self.draw, "void draw_begin_recording(int slot, VkCommandBuffer cmd, uint64_t value)")
        self.assertIn("r.pool = make_pool(r.pool_shift);", begin)
        grow = begin[begin.index("vkResetDescriptorPool"):begin.index("r.extra.clear();")]
        self.assertIn("!r.extra.empty() && r.pool_shift > 0", grow)
        self.assertIn("make_pool(0)", grow)
        # (the pools added when one ran out stay whole)
        self.assertIn("const VkDescriptorPool pool = make_pool();", self.draw)


if __name__ == "__main__":
    unittest.main()
