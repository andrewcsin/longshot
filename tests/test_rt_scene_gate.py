"""The scene gate (gpu/vk/rt_scene_gate.h, vk_rt_mask.cpp mask_note_draw): a target with no world never becomes the mode's scene.

In the full6 run (play-1118-125126) the mode took a 2560x1440 target as the scene three times (the guides', the reflections', the buffer way's and the late layers' images made again at that size; 1280x720 four
times, 2560x1440 three) where the owner changed place (a loading screen, a menu, a cut at the output's size), and each time went back. The established scene's draws were ignored in between by the quarter-area
rule (1280 x 720 is exactly a quarter of 2560 x 1440). This builds the gate as C++ and runs the run's sequences through the rule mask_note_draw applies (note, allow, then the view taken when allowed):

  1. the 1280x720 scene alone (700 draws a frame) with the game's small 128x128 target beside it: the scene is taken after its first frame, the small one never;
  2. the scene, then a 2560x1440 screen with a few draws for a long loading screen (longer than the 120 frames after which the scene is no longer established), then the scene again: the screen is never
     the scene, the scene is the scene again after one frame (it needs its 24 draws the frame before);
  3. a real change of resolution (1280x720 to 2560x1440 with the whole scene's draws): the new size is the scene after a frame, the old one's draws gone;
  4. a 2560x1440 menu with 23 draws never; with 24 it is a scene only where the established one has stopped.

python -I -B tests/test_rt_scene_gate.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

DRIVER = r"""
#include <cstdio>
#include <vector>
#include "rt_scene_gate.h"
using namespace mkwvk::rt;
struct World {
    SceneGate gate;
    bool valid = false;
    uint64_t view_frame = 0, view_area = 0;
    uint64_t took_area = 0;   // (the scene the mode follows: the last view's)
    void draw(uint64_t area, uint64_t now) {   // (one scene-formatted draw: mask_note_draw's gate, then the view it takes)
        gate.note(area, now);
        if (!gate.allow(area, valid, view_frame, view_area, now)) return;
        valid = true, view_frame = now, view_area = area;
    }
};
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
int main() {
    const uint64_t a720 = 1280ull * 720, a1440 = 2560ull * 1440, small = 128ull * 128;
    {   // 1. the scene and the small target
        World w;
        uint64_t f = 1;
        for (; f < 300; f++) {
            for (int i = 0; i < 700; i++) w.draw(a720, f);
            for (int i = 0; i < 12; i++) w.draw(small, f);
            if (f == 1) CHECK(!w.valid);                        // (a frame's first draws: none counted the frame before)
            if (f >= 2) CHECK(w.valid && w.view_area == a720);  // (taken after its first frame)
        }
    }
    {   // 2. the scene, a long loading screen, the scene again
        World w;
        uint64_t f = 1;
        for (; f < 200; f++)
            for (int i = 0; i < 700; i++) w.draw(a720, f);
        CHECK(w.valid && w.view_area == a720);
        for (uint64_t g = 0; g < 600; g++, f++) {              // (600 frames: far past the 120 after which no scene is established)
            for (int i = 0; i < 4; i++) w.draw(a1440, f);
            CHECK(w.view_area == a720);                         // (never the screen)
        }
        for (uint64_t g = 0; g < 50; g++, f++) {
            for (int i = 0; i < 700; i++) w.draw(a720, f);
            if (g >= 1) CHECK(w.valid && w.view_area == a720 && w.view_frame == f);   // (the scene again after one frame: past 120 frames it needs the 24 draws of the frame before)
        }
        // (and with the scene drawn beside the screen on the screen's frames: the scene's draws go on being the view)
        for (uint64_t g = 0; g < 50; g++, f++) {
            for (int i = 0; i < 700; i++) w.draw(a720, f);
            for (int i = 0; i < 6; i++) w.draw(a1440, f);
            CHECK(w.view_area == a720 && w.view_frame == f);
        }
    }
    {   // 3. a real change of resolution
        World w;
        uint64_t f = 1;
        for (; f < 100; f++)
            for (int i = 0; i < 700; i++) w.draw(a720, f);
        for (int g = 0; g < 3; g++, f++)
            for (int i = 0; i < 700; i++) w.draw(a1440, f);     // (the old size's draws are gone)
        CHECK(w.valid && w.view_area == a1440);                 // (the new size is the scene after a frame)
        for (int g = 0; g < 60; g++, f++)
            for (int i = 0; i < 700; i++) w.draw(a1440, f);
        CHECK(w.view_area == a1440 && w.view_frame == f - 1);
    }
    {   // 4. a menu: 23 draws never, 64 only where the established scene stopped
        World w;
        uint64_t f = 1;
        for (; f < 50; f++)
            for (int i = 0; i < 700; i++) w.draw(a720, f);
        for (int g = 0; g < 100; g++, f++) {
            for (int i = 0; i < 23; i++) w.draw(a1440, f);
            CHECK(w.view_area == a720);
        }
        for (int g = 0; g < 100; g++, f++) {                    // (24 draws while the scene goes on being drawn into: still no)
            for (int i = 0; i < 700; i++) w.draw(a720, f);
            for (int i = 0; i < 24; i++) w.draw(a1440, f);
            CHECK(w.view_area == a720);
        }
        for (int g = 0; g < 5; g++, f++)                         // (24 draws and the scene stopped: the menu is the scene after a frame)
            for (int i = 0; i < 24; i++) w.draw(a1440, f);
        CHECK(w.view_area == a1440);
    }
    {   // RX_VK_RT_SCENE_GATE=0: the gate is off (every size at once)
        World w;
        w.gate.need = 0;
        w.draw(a1440, 1);
        CHECK(w.valid && w.view_area == a1440);
    }
    {   // the very first scene: nothing established, 24 draws needed
        World w;
        for (uint64_t f = 1; f < 5; f++)
            for (int i = 0; i < 10; i++) w.draw(a1440, f);
        CHECK(!w.valid);
    }
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
"""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    mask = (ROOT / "gpu/vk/vk_rt_mask.cpp").read_text(encoding="utf-8")
    if "k.gate.allow(area, k.view.valid, k.view.frame, static_cast<uint64_t>(k.view.width) * k.view.height, now)" not in mask or "k.gate.note(area, now);" not in mask:
        print("FAIL: mask_note_draw does not apply the gate the way this test runs it")
        return 1
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "gate.cpp"
        exe = Path(tmp) / "gate.exe"
        src.write_text(DRIVER, encoding="utf-8")
        r = subprocess.run([args.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu/vk"), str(src), "-o", str(exe)], capture_output=True, text=True)
        if r.returncode:
            print("FAIL: the gate did not build:\n" + r.stderr[-2000:])
            return 1
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        print(r.stdout.strip())
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
