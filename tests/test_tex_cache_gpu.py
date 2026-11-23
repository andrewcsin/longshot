"""The disk texture cache's copies keep every byte (gpu/vk/tex_cache.h's regions, vk_texture.cpp's tc_copies, the store of
gpu/vk/tex_cache.cpp), on a Vulkan device.

Always (the suite, no GPU): tc_copies is cut out of vk_texture.cpp and compiled with the store into the harness
(tests/tex_cache_gpu_test.cpp), whose CPU part checks the regions of the shapes it runs.
With --device NAME (tests/run_vulkan_fixtures.py on lavapipe, or a real GPU): synthetic ASTC (tests/texdecode_astc_vectors.vec's
blocks, swizzled as the game's storage) decoded by the renderer's ASTC decoder into RGBA8, or re-encoded by its BC encoder (both from their embedded SPIR-V; linear
and sRGB decode modes), level by level; the image captured with tc_copies must be its layers packed level after level (read back by the driver's own tight
copies); written as a file by the store and read back, it must be the capture; copied with tc_copies into a fresh image (garbage
first), it must read back as the first. BC3 1365 x 1365 x 3, 683 x 683 x 1 and x 3 (sRGB mode), RGBA8 683 x 683 x 3, 1365 x 1365 x 1 and 683 x 683 x 1 (sRGB mode), every chain
down to 1 x 1.

python -I -B tests/test_tex_cache_gpu.py --cxx g++ --headers <Vulkan headers> [--device llvmpipe]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--headers", type=Path)
    parser.add_argument("--device", help="case-insensitive device-name substring; no fallback to another device")
    args = parser.parse_args()
    if not args.headers:
        parser.error("--headers is needed (the Vulkan headers' folder)")
    src = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    copies = block(src, "std::vector<VkBufferImageCopy> tc_copies(const tc::Shape& s, uint64_t base) {")
    with tempfile.TemporaryDirectory(prefix="longshot-tex-cache-gpu-") as tmp:
        Path(tmp, "tc_copies_cut.inc").write_text("// (cut out of gpu/vk/vk_texture.cpp by tests/test_tex_cache_gpu.py)\n" + copies + "\n",
                                                  encoding="utf-8")
        exe = Path(tmp) / "tex_cache_gpu.exe"
        libraries = [] if os.name == "nt" else ["-ldl"]
        static = ["-static"] if os.name == "nt" and "mingw" in args.cxx.lower() else []
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers", *static,
                        "-pthread", "-I" + str(ROOT / "gpu/vk"), "-I" + str(args.headers), "-I" + tmp,
                        str(ROOT / "tests/tex_cache_gpu_test.cpp"), str(ROOT / "gpu/vk/tex_cache.cpp"),
                        str(ROOT / "gpu/vk/texdecode/block_linear.cpp"), "-o", str(exe), *libraries], check=True, timeout=300)
        folder = Path(tmp) / "files"
        folder.mkdir()
        command = [str(exe), str(ROOT / "tests/texdecode_astc_vectors.vec"), str(folder)]
        if args.device is not None:
            command += ["--device", args.device]
        result = subprocess.run(command, timeout=600)
        if result.returncode:
            raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()
