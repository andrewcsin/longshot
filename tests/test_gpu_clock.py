"""Compile and run the GPU clock's rules (gpu/vk/gpu_clock.h; no game/GPU), and check that the renderer still uses them: the
device's render node and power level read, the state asked through an amdgpu context of its own, once the device is made, and
the Steam Deck told apart as the Quality preset Auto (this PC) tells it.

python -I -B tests/test_gpu_clock.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit(where + " no longer has: " + needle)


def body(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def check_source():
    main = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    create = body(main, "bool create_device() {")
    call = "gpu_clock_device_created(has_extension(exts, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME));"
    need("create_device", create, [call])
    if not create.index("vkCreateDevice(") < create.index(call):
        raise SystemExit("create_device: the GPU clock is asked for before the device is made")
    # (the Deck as auto_profile tells it: the same names, the same flag)
    profile = body(main, "void auto_profile() {")
    need("auto_profile", profile, ['"Custom GPU 0405"', '"Custom GPU 0932"', 'getenv("SteamDeck")'])
    rules = (ROOT / "gpu/vk/gpu_clock.h").read_text(encoding="utf-8")
    need("gpu_clock.h", rules, ['"Custom GPU 0405"', '"Custom GPU 0932"'])

    clock = (ROOT / "gpu/vk/vk_gpu_clock.cpp").read_text(encoding="utf-8")
    held = body(clock, "void gpu_clock_device_created(bool drm) {")
    need("vk_gpu_clock.cpp", clock, ["static_assert(sizeof(Ctx) == 16", "kOpAllocCtx = 1;", "kOpSetStablePstate = 6;",
                                     "_IOWR('d', 0x40 + 0x02, Ctx)", "O_RDWR | O_CLOEXEC"])
    need("gpu_clock_device_created", held, ["VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT", "power_dpm_force_performance_level",
                                            'getenv("RX_VK_GPU_CLOCK")', 'getenv("SteamDeck")', "makedev("])
    # (the level read before the choice: a level someone chose stays theirs)
    if not held.index("f.level = read_line(") < held.index("gpu_clock::choose(f)"):
        raise SystemExit("gpu_clock_device_created: the power level must be read before the choice")
    # (held: after the state is set, nothing closes the file; the driver puts the level back at the process's end)
    after = held[held.index("a.in.op = kOpSetStablePstate"):]
    after = after[after.index("!= 0) {"):]
    after = after[after.index("}") + 1:]
    if "close(fd)" in after:
        raise SystemExit("gpu_clock_device_created: the render node's file must stay open once the state is held")
    # (off by default: nothing is opened or read unless RX_VK_GPU_CLOCK asks for it)
    if not held.index("gpu_clock::asked(f.env)") < held.index("vkGetPhysicalDeviceProperties2("):
        raise SystemExit("gpu_clock_device_created: unset, RX_VK_GPU_CLOCK must return before anything is asked or read")
    need("gpu_clock_device_created", held, ["VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU"])
    need("auto_profile", profile, ["hw.integrated"])
    need("docs/development.md", (ROOT / "docs/development.md").read_text(encoding="utf-8"), ["`RX_VK_GPU_CLOCK=1`"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="gpu-clock-") as tmp:
        exe = Path(tmp) / "gpu-clock"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_gpu_clock.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
