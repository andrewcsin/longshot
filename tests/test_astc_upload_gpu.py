# SPDX-License-Identifier: GPL-3.0-or-later
"""The renderer's ASTC upload path, run on a Vulkan device as it is written (gpu/vk/vk_texture.cpp; no game).

Cuts upload_astc_gpu, texture_copy_into_bc, astc_ready, bc_ready, the one-pass converter's batch (bc3_out_ready, bc3_regions,
bc3_copy), full_barrier, the recording's upload command buffer (upload_cmd, texture_begin_recording, texture_uploads_recorded),
the views (make_view, cached_image_view, astc_target_view, astc_level_view), level_geo and the chunk rule out of the source into
tests/astc_upload_gpu_test.cpp, which supplies a device, guest memory, staging and replay_flush_upload, and runs them:
BC3 through the converter (two footprints, both tile classes, every level, layers, sRGB), RGBA8 through the decoder, a copy into
a BC3 texture, the AMD per-layer copy regions, repacked levels, a failed upload followed by another texture, across chunk
flushes (RX_VK_ASTC_CHUNK_MPX=1) and a full output buffer (made 128 KB here, 16 MB in the renderer). Every level read back:
RGBA8 equal to texdecode, BC3 equal to the converter dispatched alone on the level, the copy's region equal to the image encoder
alone and the rest unchanged; the Khronos validation layer with synchronization validation reports nothing.

Default (run_all.py, no GPU): the cut source compiles against the fixture. --device NAME (run_vulkan_fixtures.py: llvmpipe):
runs it.

python -I -B tests/test_astc_upload_gpu.py --headers <Vulkan headers> [--cxx g++] [--device llvmpipe]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
TEX = ROOT / "gpu/vk/vk_texture.cpp"
# (the converter's output buffer, 16 MB in the renderer: small here, so a batch fills it mid-level)
OUT_SIZE = ("constexpr uint64_t kBc3OutBytes = 16ull << 20,", "constexpr uint64_t kBc3OutBytes = 128ull << 10,")


def production(tex):
    """The cut source: the anonymous namespace's part, and the renderer-wide part (declared in vk_texture.h)"""
    anon = [
        block(tex, "uint64_t mix(uint64_t h, uint64_t v) {", where=TEX),
        block(tex, "bool is_bc(VkFormat f) {", where=TEX),
        between(tex, "// ---- the recording's upload command buffer ----", "// ---- staging: host-visible arenas", where=TEX),
        between(tex, "struct AstcPush {", "/// (longshot) ASTC decoded on the CPU", where=TEX),
        block(tex, "bool astc_ready() {", where=TEX),
        block(tex, "VkImageView make_view(", where=TEX),
        block(tex, "template<class Make>\nVkImageView cached_image_view(", where=TEX),
        between(tex, "// ---- (longshot) the one-pass converter", "bool bc_ready() {", where=TEX),
        block(tex, "bool bc_ready() {", where=TEX),
        block(tex, "bool bc3_out_ready() {", where=TEX),
        block(tex, "void bc3_regions(", where=TEX),
        block(tex, "void bc3_copy(", where=TEX),
        block(tex, "VkImageView astc_target_view(", where=TEX),
        block(tex, "struct LevelGeo {", where=TEX) + ";",
        block(tex, "LevelGeo level_geo(", where=TEX),
        "using Ranges = std::vector<std::pair<uint64_t, uint64_t>>;",
        block(tex, "bool overlaps(", where=TEX),
        block(tex, "VkImageView astc_level_view(", where=TEX),
        between(tex, "std::atomic<int64_t> step_ns[8];", "/// ASTC decoded on the GPU", where=TEX),
        "thread_local const char* astc_fail = nullptr;",
        block(tex, "bool upload_never_put_off(const Texture& tex) {", where=TEX),
        block(tex, "uint64_t astc_chunk_texels(", where=TEX),
        block(tex, "bool upload_astc_gpu(Texture& tex, uint64_t total, const Ranges* dirty) {", where=TEX),
    ]
    public = [
        block(tex, "void full_barrier(VkCommandBuffer cmd, const char* why) {", where=TEX),
        block(tex, "void texture_begin_recording(VkCommandBuffer upload, uint64_t value) {", where=TEX),
        block(tex, "bool texture_uploads_recorded() {", where=TEX),
        block(tex, "bool texture_copy_into_bc(", where=TEX),
    ]
    text = "\n\n".join(anon)
    if text.count(OUT_SIZE[0]) != 1:
        raise SystemExit("FAIL: the converter's output buffer size is not where the check makes it small: " + OUT_SIZE[0])
    return text.replace(*OUT_SIZE), "\n\n".join(public), block(tex, "struct Staging {", where=TEX) + ";"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default=os.environ.get("CXX") or shutil.which("g++") or "g++")
    p.add_argument("--headers", type=Path, required=True, help="Vulkan-Headers include directory")
    p.add_argument("--gpu", action="store_true")
    p.add_argument("--gpu-device", "--device", dest="device", help="case-insensitive device-name substring (implies --gpu)")
    p.add_argument("--source", type=Path, default=ROOT, help="the tree whose gpu/vk/vk_texture.cpp is cut (a mutation check's copy)")
    a = p.parse_args()
    anon, public, staging = production((a.source / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8"))
    fixture = (ROOT / "tests/astc_upload_gpu_test.cpp").read_text(encoding="utf-8")
    for mark in ("/* PRODUCTION */", "/* PRODUCTION_PUBLIC */", "/* STAGING_STRUCT */"):
        if fixture.count(mark) != 1:
            raise SystemExit("FAIL: the fixture lost its mark " + mark)
    fixture = fixture.replace("/* STAGING_STRUCT */", staging).replace("/* PRODUCTION */", anon).replace("/* PRODUCTION_PUBLIC */", public)
    texdecode = ROOT / "gpu/vk/texdecode"
    with tempfile.TemporaryDirectory(prefix="longshot-astc-upload-") as temp:
        src = Path(temp) / "astc_upload_gpu.cpp"
        exe = Path(temp) / ("astc_upload_gpu.exe" if os.name == "nt" else "astc_upload_gpu")
        src.write_text(fixture, encoding="utf-8")
        link = ["-static"] if os.name == "nt" and "mingw" in a.cxx.lower() else []
        libs = ["-ldl"] if os.name != "nt" else []
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                        "-Wno-unused-function", "-Wno-unused-parameter", "-Wno-unused-variable",
                        "-Wno-unknown-warning-option", "-Wno-unused-but-set-global", "-I", str(a.headers), "-I", str(ROOT / "gpu/vk"),
                        str(src), str(texdecode / "astc.cpp"), str(texdecode / "block_linear.cpp"), "-o", str(exe), *link,
                        "-pthread", *libs], check=True, timeout=300)
        cmd = [str(exe), str(ROOT / "tests/texdecode_astc_vectors.vec")]
        if a.gpu or a.device:
            cmd += ["--device", a.device] if a.device else ["--gpu"]
            # (first, in a process of its own whose output is kept here: a dispatch's write read by a copy with no barrier must be
            # reported, or the synchronization checks of the run below see nothing. Its report is a validation error, which
            # run_vulkan_fixtures.py would take for one of the run's)
            probe = subprocess.run(cmd + ["--hazard-selftest"], timeout=300, capture_output=True, text=True, errors="replace")
            if "HAZARD-SELFTEST seen=1" not in probe.stdout or "SYNC-HAZARD-READ-AFTER-WRITE" not in probe.stdout + probe.stderr:
                if "HAZARD-SELFTEST" not in probe.stdout and "SKIP" in probe.stdout:
                    print(probe.stdout, end="")
                    return
                print(probe.stdout[-2000:] + probe.stderr[-2000:])
                raise SystemExit("FAIL: synchronization validation did not report a missing barrier after a dispatch: its checks would be hollow")
            print("synchronization validation reports a dispatch's write read by a copy with no barrier between, in a process of its own",
                  flush=True)
        r = subprocess.run(cmd, timeout=600)
        if r.returncode:
            raise SystemExit(r.returncode)


if __name__ == "__main__":
    main()
