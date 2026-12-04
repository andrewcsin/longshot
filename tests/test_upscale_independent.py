"""Execute production scaler/init functions with authored API spies, without a game or Vulkan device.

The direct-present view's forwarding/age bookkeeping is a separate, explicitly source-based wiring check.
--scale-source can supply an original vk_framegen.cpp for the runtime negative control.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(Path(__file__).resolve().parents[1] / "gpu" / "vk" / "compat" / "longshot_env.h")

ROOT = Path(__file__).resolve().parents[1]


def block(source, marker):
    if source.count(marker) != 1:
        raise ValueError("Expected exactly one " + marker)
    start = source.index(marker)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--scale-source", type=Path)
    a = p.parse_args()
    source = (ROOT / "gpu/vk/vk_framegen.cpp").read_text(encoding="utf-8")
    scale_source = a.scale_source.read_text(encoding="utf-8") if a.scale_source else source
    replay = block((ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8"), "void do_present(")
    # Wiring check only: resource/dispatch behavior is exercised by the real functions below.
    capture = replay.index("direct_view = texture_view(")
    age = replay.index("texture_frame(completed());")
    assert replay.index("std::lock_guard lk(replay_mu)") < capture < age
    assert capture < replay.index("tex->last_frame = texture_frame_no();") < age
    assert capture < replay.index("tex->last_value = std::max(tex->last_value, value);") < age
    assert "present_image_with_trial(src, sw, sh, crop, direct_view, source_srgb, direct_scale, trial);" in replay
    functions = (block(source, "struct ScaleState") + " scale;\n" + block(source, "struct WideSides") + ";\nstd::atomic<WideSides> wide_now;\n" +
                 block(source, "bool init_scale(") + "\n" +
                 block(source, "bool framegen_wanted(") + "\n" + block(source, "bool framegen_on(") + "\n" +
                 block(scale_source, "VkImage framegen_scale("))
    template = (ROOT / "tests/upscale_independent_test.cpp").read_text(encoding="utf-8")
    assert template.count("// PRODUCTION_FUNCTIONS") == 1
    fixture = template.replace("// PRODUCTION_FUNCTIONS", block(source, "void drop_pipe(") + "\n" + functions)
    with tempfile.TemporaryDirectory(prefix="upscale-independent-") as tmp:
        owned = Path(tmp).resolve()
        assert owned.parent == Path(tempfile.gettempdir()).resolve() and owned.name.startswith("upscale-independent-")
        cpp, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture.exe"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-include", ENV_ON_H, "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "gpu/vk"),
                        str(cpp), "-o", str(exe)], check=True)
        for allow in ("0", "1"):
            env = os.environ.copy()
            env["RX_VK_FRAMEGEN"] = allow
            if allow == "0":
                env["RX_VK_UPSCALE_LOG"] = "1"
            else:
                env.pop("RX_VK_UPSCALE_LOG", None)
            subprocess.run([str(exe)], env=env, check=True)
    # (RX_VK_UPSCALE_LOG's line: the first dispatch's, whatever its mode or filter, its arguments in its words' order, the
    # filter the one the mode was taken from: the fixture's one logged dispatch is 1:1, so its sizes are one, and Lanczos:
    # checked here, after the fixture)
    scaler = block(scale_source, "VkImage framegen_scale(")
    # (one framegen_scale for every build: no preprocessor conditional in it, as in the fixture's)
    assert not [line for line in scaler.splitlines() if line.lstrip().startswith("#")], \
        "framegen_scale: a preprocessor line in it: the fixture checks one build only"
    # (mode 3's condition, word for word: the fixture's matrix checks what it does with the sizes and sides, and nothing
    # else may decide it, frame generation's made frames, headless runs and shots included, all of which call this)
    assert '''
    const bool one_to_one = source.w == dw && source.h == dh && !wide.side;
    const int filter = opts.upscale;   // (read once: the pass's mode and its log line, as the menu may change it meanwhile)
    struct { int mode; float x0, x1; int side; int crop[4]; } pc{
        one_to_one ? 3 : filter, wide.x0, 1.0f - wide.x0, wide.side,
        {(int)source.x, (int)source.y, (int)source.w, (int)source.h}};
''' in scaler and \
        scaler.count("one_to_one") == 2 and scaler.count("pc.mode") == 1, \
        "framegen_scale: mode 3's condition is not the checked crop at the window's size with no sides, alone (or the " \
        "mode is set again after it)"
    assert "    const int filter = opts.upscale;" in scaler and "        one_to_one ? 3 : filter," in scaler and \
        scaler.count("opts.upscale") == 2, \
        "framegen_scale: the pass's mode and its log line do not take one reading of the filter"
    assert ('''    static const bool report = env_on("RX_VK_UPSCALE_LOG");
    static bool reported = false;
    if (report && !reported) {
        reported = true;
        logf("vk: upscale dispatched: mode %d (the filter %d), source %ux%u, "
             "crop request %d,%d %dx%d, destination %ux%u",
             pc.mode, filter, sw, sh, crop ? crop[0] : 0, crop ? crop[1] : 0,
             crop ? crop[2] : (int)sw, crop ? crop[3] : (int)sh, dw, dh);
    }''' in scaler), "framegen_scale: the upscale log line is not the first dispatch's, its arguments in its words' order"


if __name__ == "__main__":
    main()
