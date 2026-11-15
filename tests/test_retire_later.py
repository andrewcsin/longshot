"""What the GPU may still be using is held until the stamp it was retired at is past, then freed once
(gpu/vk/retire_later.h). The rule is compiled and run directly; the three frame-stamped holders (vk_reactive.cpp,
vk_fsr3_inputs.cpp, vk_temporal.cpp) have their own `later` / `free_dead` cut out of the source and run against it; the
two timeline holders (vk_fsr3.cpp, vk_fsr3fi.cpp) are run by test_fsr_image_retirement.py. No game or GPU is needed.
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu/vk"
# (the free_dead to cut out, and whether it takes the `all` flag)
FRAME_HOLDERS = {
    "vk_reactive.cpp": ("void free_dead() {", False),
    "vk_fsr3_inputs.cpp": ("void free_dead() {", False),
    "vk_temporal.cpp": ("void free_dead(bool all) {", True),
}


def block(source, marker):
    start = source.index(marker)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def line_of(source, marker):
    start = source.index(marker)
    return source[start:source.index("\n", start)]


def compile_and_run(cxx, tmp, name, code, defines):
    cpp = Path(tmp) / (name + ".cpp")
    exe = Path(tmp) / (name + (".exe" if os.name == "nt" else ".test"))
    cpp.write_text(code, encoding="utf-8")
    subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I" + str(VK), str(cpp), "-o", str(exe)] + defines,
                   check=True)
    subprocess.run([str(exe)], check=True)
    print(name, "passed", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    fixture = (ROOT / "tests/retire_later_test.cpp").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="retire-later-") as tmp:
        compile_and_run(args.cxx, tmp, "retire_later.h", fixture, [])

        for name, (free_marker, has_all) in FRAME_HOLDERS.items():
            source = (VK / name).read_text(encoding="utf-8")
            for needle in ('#include "retire_later.h"',
                           "retire_later::Held<std::function<void()>> dead;",
                           "st().dead.hold(texture_frame_no(), vk_retirement_value(), std::move(f))"):
                if needle not in source:
                    raise SystemExit(name + " no longer has: " + needle)
            free_dead = block(source, free_marker)
            if "> 4" in free_dead:
                raise SystemExit(name + " has its own frame age again: it is retire_later::kFrameAge")
            if "free_aged(texture_frame_no(), vk_timeline_completed()," not in free_dead:
                raise SystemExit(name + " no longer frees by frame age and the timeline's progress")
            code = fixture.replace("// HOLDER_SOURCE", line_of(source, "void later(") + "\n" + free_dead)
            defines = ["-DHOLDER_SOURCE", "-DFREE_ARGS(x)=" + ("x" if has_all else "")] + (["-DHAS_ALL"] if has_all else [])
            compile_and_run(args.cxx, tmp, name, code, defines)

        for name in ("vk_fsr3.cpp", "vk_fsr3fi.cpp"):
            source = (VK / name).read_text(encoding="utf-8")
            for needle in ("free_reached(vk_timeline_completed(), destroy_now)",
                           "hold(vk_retirement_value(), std::move(t))"):
                if needle not in source:
                    raise SystemExit(name + " no longer has: " + needle)


if __name__ == "__main__":
    main()
