"""Compile and run the prepared-texture cache's rules (gpu/vk/tex_cache.h: the key, the producer stamp, the file's header, the
payload's layout and copy regions, eviction, the size rules and the cost model; no game, no GPU), then its store
(gpu/vk/tex_cache.cpp, tests/tex_cache_store_test.cpp) on a temporary folder: files written whole and named by their key, listed
at a later start, read back byte for byte, a bad file refused and deleted, the eviction at the start, stale temporary files, the cap.
And that vk_texture.cpp wires it as the rules need: the fill after reuse_upload and before the decode, for a first whole upload
only; the capture after the GPU decode, for a first whole upload; the copies built from
tex_cache::regions both ways; the read-backs finished in texture_frame once the recording is done; the counts at close.
(The copies themselves run on a GPU in tests/test_tex_cache_gpu.py.)

python -I -B tests/test_tex_cache.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def need(text, needle, where):
    if needle not in text:
        raise SystemExit("FAIL: %s no longer has: %s" % (where, needle))


def check_source():
    src = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    inner = block(src, "bool upload_inner(Texture& tex, const Ranges* dirty) {")
    order = ["const uint64_t gen = memory_generation();",
             "if (!dirty && !tex.uploaded && reuse_upload(tex, total)) return up_route = UP_ASTC, true;",
             "if (!dirty && !tex.uploaded && tex_cache_fill(tex, total)) return up_route = UP_CACHE, true;",
             "const bool first = !dirty && !tex.uploaded;",
             "upload_astc_gpu(tex, total, dirty)",
             "if (first)",
             "tex_cache_capture(tex, total, gen,"]
    at = 0
    for needle in order:
        found = inner.find(needle, at)
        if found < 0:
            raise SystemExit("FAIL: upload_inner: %r missing or out of order (the hash's generation, reuse, the cache's fill, "
                             "the decode, then the capture of a first whole upload)" % needle)
        at = found + len(needle)
    fill = block(src, "bool tex_cache_fill(Texture& tex, uint64_t total) {")
    need(fill, "tc_copies(s, st.offset)", "tex_cache_fill")
    need(fill, "vkCmdCopyBufferToImage(cmd, st.buffer, tex.image, VK_IMAGE_LAYOUT_GENERAL", "tex_cache_fill")
    need(block(src, "bool tc_read_back(Texture& tex, const tc::Shape& s, TcPending& p) {"),
         "vkCmdCopyImageToBuffer(cmd, tex.image, VK_IMAGE_LAYOUT_GENERAL, p.buf", "tc_read_back")
    copies = block(src, "std::vector<VkBufferImageCopy> tc_copies(const tc::Shape& s, uint64_t base) {")
    for needle in ("tc::regions(s)", "c.bufferRowLength = g.row_texels, c.bufferImageHeight = g.rows;",
                   "c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, g.level, g.layer, g.layers};"):
        need(copies, needle, "tc_copies (whole-block rows, the regions of tex_cache.h)")
    frame = block(src, "void tex_cache_frame() {")
    need(frame, "tc_pending.front().value <= completed_value", "tex_cache_frame (a read-back waits for its recording)")
    need(frame, "memory_written_since(p.guest, p.guest_size, p.gen)", "tex_cache_frame (the storage unchanged since its hash)")
    tf = block(src, "void texture_frame(uint64_t completed)")
    if not 0 <= tf.find("completed_value = completed;") < tf.find("tex_cache_frame();"):
        raise SystemExit("FAIL: texture_frame no longer finishes the disk cache's read-backs after completed_value is updated")
    stamp = block(src, "uint64_t tc_stamp() {")
    for needle in ("BUILTIN_SPV(ASTC_DECODER_COMP_SPV)", "BUILTIN_SPV(BC_ENCODER_COMP_SPV)", "BUILTIN_SPV(BC7_ENCODER_COMP_SPV)",
                   "bc7_enabled()", "astc_nvn_srgb(nvn)", "tc::make_stamp(in)"):
        need(stamp, needle, "tc_stamp (every shader that makes a cached texel, the decode mode's rule: a changed one is another stamp)")
    need(block(src, "tc::Shape tc_shape(const Texture& t) {"), "s.decode_srgb = astc_nvn_srgb(t.nvn_format)", "tc_shape")
    # (the stamp is in the key and in the header of every file; the CPU route's texels are not cached at all)
    for needle in ("want.stamp = tc_stamp()", "tc::fold_key(tex.blocks_hash, s, want.stamp)"):
        need(fill, needle, "tex_cache_fill")
    need(block(src, "const char* tc_refused(const Texture& t, uint64_t total, tc::Shape& s) {"), "c.gpu_route = !astc_on_cpu() && astc_ready()",
         "tc_refused (a texture decoded on the CPU is not cached: no CPU decoder version is needed in the stamp)")
    need((ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8"), "texture_cache_close();", "vk_main.cpp mkwvk_close_asked")
    need((ROOT / "gpu/vk/vk_bug_report.cpp").read_text(encoding="utf-8"), "logs/ only: never cache/", "vk_bug_report.cpp")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="tex-cache-") as tmp:
        exe = Path(tmp) / "tex-cache"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_tex_cache.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        store = Path(tmp) / "tex-cache-store"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread",
                        str(ROOT / "tests/tex_cache_store_test.cpp"), str(ROOT / "gpu/vk/tex_cache.cpp"), "-o", str(store)],
                       check=True)
        folder = Path(tmp) / "folder"
        folder.mkdir()
        subprocess.run([str(store), str(folder)], check=True, timeout=120)


if __name__ == "__main__":
    main()
