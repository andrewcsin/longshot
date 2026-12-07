"""The screen effects before the upscale on the input the game keeps as RGB9E5 bits (gpu/vk/vk_effects.cpp, shaders/fx_store.comp;
docs/modding/gfx.md "Where it runs").

With the Vanilla tone map the game packs its square-root scene into the B10G11R11 image's storage as RGB9E5 bits, and its
upscale network samples them as RGB9E5 (host/scene_format.h). The effects refused that input ("its bits are RGB9E5 at this
Render resolution"), so `beforeUpscale`, and the scene's depth that is offered only there, ran almost nowhere. They now read
it through an RGB9E5 view and pack it again through an R32UI view of the same image.

tests/fx_rgb9e5_test.cpp compiles the real functions, cut out here: vk_effects.cpp's not_drawable (which inputs the effects
take) and fx_store.comp's pack_rgb9e5 (against the Vulkan specification's decode and shared exponent conversion). On main
it runs not_drawable's old form and fails for the refusal. The source checks hold what needs a GPU: the packed input taken
before the upscale only, through an RGB9E5 view sampled only and an R32UI view stored only, with the RGB9E5 store.
python -I -B tests/test_fx_rgb9e5.py [--cxx c++]   (default: $CXX, else g++, else clang++)
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8")


def check_wiring(problems):
    def check(ok, what):
        if not ok:
            problems.append(what)

    fx = read("gpu/vk/vk_effects.cpp")
    if "bool packed_e5(" not in fx:
        problems.append("vk_effects.cpp has no packed_e5: the RGB9E5 input is never read or written back")
        return
    recipes = read("gpu/vk/shaders/recipes.toml")
    check('{ name = "fx_store_e5_comp", source = "fx_store.comp", target = "vulkan1.2", defines = ["FX_RGB9E5"] }' in recipes,
          "recipes.toml does not build fx_store.comp with FX_RGB9E5")
    check("make_compute(s, BUILTIN_SPV(FX_STORE_E5_COMP_SPV), true, s.store_e5)" in fx,
          "the RGB9E5 store is not made with the square root (kRoot): the upscale's input is square-root encoded")
    run = block(fx, "bool run_effects(State& s, VkCommandBuffer cmd, int point, const std::vector<Effect*>& run, Texture* target,\n"
                    "                 VkFormat view_format, bool swizzled) {")
    check("const bool e5 = !why && point == MKWVK_FX_BEFORE_UPSCALE && packed_e5(target, view_format);" in run,
          "run_effects takes the packed input at another point than before the upscale")
    check("picture_view(s, target, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, VK_IMAGE_USAGE_SAMPLED_BIT)" in run and
          "picture_view(s, target, VK_FORMAT_R32_UINT, VK_IMAGE_USAGE_STORAGE_BIT)" in run,
          "run_effects does not sample through an RGB9E5 view and store through an R32UI one, each for its use alone")
    check("copy_pass(cmd, s, e5 ? s.store_e5 : s.store[rgba][root], s.img[c][at].view, store_view, w, h);" in run,
          "run_effects does not write the packed input back with the RGB9E5 store")
    view = block(fx, "VkImageView picture_view(")
    check("if (format != t->format && usage) vc.pNext = &vu;" in view,
          "picture_view does not limit another format's view to its use (an RGB9E5 view cannot be a storage image)")
    draw = read("gpu/vk/vk_draw.cpp")
    check("fx_run(cmd, MKWVK_FX_BEFORE_UPSCALE, scene_in, scene_format, scene_swizzled)" in draw,
          "vk_draw.cpp does not tell fx_run whether the upscale's view of its input moves the channels")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default=os.environ.get("CXX") or ("g++" if shutil.which("g++") else "clang++"))
    a = p.parse_args()
    problems = []
    check_wiring(problems)
    fx = read("gpu/vk/vk_effects.cpp")
    store = read("gpu/vk/shaders/fx_store.comp")
    old = "const char* not_drawable(const Texture* t, VkFormat view_format) {" in fx
    cut = (block(fx, "const char* not_drawable(") if old else
           block(fx, "bool packed_e5(") + "\n" + block(fx, "const char* not_drawable("))
    defines = ["-DCUT_OLD"] if old else []
    pack = ""
    if "uint pack_rgb9e5(vec3 c) {" in store:
        pack = block(store, "uint pack_rgb9e5(vec3 c) {")
        defines.append("-DHAVE_PACK")
    with tempfile.TemporaryDirectory(prefix="fx-rgb9e5-") as folder:
        folder = Path(folder)
        (folder / "fx_rgb9e5_cut.inc").write_text(cut + "\n", encoding="utf-8")
        (folder / "fx_rgb9e5_pack.inc").write_text(pack + "\n", encoding="utf-8")
        exe = folder / "t"
        r = subprocess.run([a.cxx, "-std=c++17", "-O0", "-Wall", "-Wextra", "-Werror", *defines, "-I", str(folder),
                            str(ROOT / "tests" / "fx_rgb9e5_test.cpp"), "-o", str(exe)],
                           capture_output=True, text=True, timeout=120)
        if r.returncode:
            raise SystemExit("FAIL: fx_rgb9e5_test.cpp does not compile\n" + r.stdout + r.stderr)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print(r.stdout, end="")
        if r.returncode:
            problems.append("fx_rgb9e5_test failed")
    if problems:
        raise SystemExit("FAIL:\n  " + "\n  ".join(problems))
    print("PASS: the effects before the upscale take the input kept as RGB9E5 bits and pack it again as the specification does")


if __name__ == "__main__":
    main()
