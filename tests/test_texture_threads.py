"""The texture cache shared by the threads that draw (M1 Task 3d): gpu/vk/vk_texture.cpp's table, look-up, views and
retirement, and gpu/vk/vk_draw.cpp's texture_view_of, cut out unmodified and run on threads against stand-ins for Vulkan,
the texture's making and its upload. No GPU or game is involved.

tests/texture_threads_test.cpp, compiled with gpu/vk/vk_direct_ctx.cpp (the contexts and their grace epoch), one case a process:
- one_texture_per_key: 8 threads, each in a Direct context's op, resolve the same 200 texture slots as two view types at once:
  each texture made once, every thread given the same Texture* per slot and the same view per (slot, view type);
- evicted_texture_outlives_inflight_op: a texture (a sampled one, and a render target's, which goes to the target pool) that a
  Direct context's op holds while the present evicts it is not freed, nor its image or view destroyed or pooled, until the op
  ends; a view the op asks for after the eviction is not made (nothing would destroy it); with no op in flight it goes
  at once, as before;
- copy_upload_beside_sampling: texture_for_copy's upload (a copy's destination filled from memory first) on one thread while
  another makes views of the texture (cached_image_view, as a draw's sampling does): no view is made while the upload runs;
- read_texels_beside_create: WriteTexels (texture_read_texels) on one thread marks the textures at a storage while another
  makes more textures there: the walk of by_gpu sees a table no insert is changing, and every texture there is marked.

python -I -B tests/test_texture_threads.py [--cxx clang++] [--texture <vk_texture.cpp>] [--header <vk_texture.h>]
                                           [--draw <vk_draw.cpp>]

--texture, --header and --draw read other sources (the negative control: the cache as it was before it was shared fails).
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block, between, find  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
CASES = ("one_texture_per_key", "evicted_texture_outlives_inflight_op", "copy_upload_beside_sampling",
         "read_texels_beside_create")


def line_of(text, marker, where):
    at = find(text, marker, where)
    return text[at:text.index("\n", at) + 1]


def cuts(texture, header, draw):
    """The fixture's three cut files: the table and its types; the look-up, views and retirement; texture_view_of"""
    tw, hw, dw = "gpu/vk/vk_texture.cpp", "gpu/vk/vk_texture.h", "gpu/vk/vk_draw.cpp"
    first = [
        block(header, "struct Texture {", hw) + ";",
        block(texture, "uint64_t mix(uint64_t h, uint64_t v) {", tw),
        block(texture, "struct Key {", tw) + ";",
        block(texture, "struct KeyHash {", tw) + ";",
        between(texture, "std::shared_mutex tex_mu;", "// (RX_VK_LOG_REMADE=1)", tw),
        between(texture, "struct Dead {", "// ---- (longshot) Render target images, reused.", tw),
    ]
    second = [
        between(texture, "std::atomic<uint64_t> destroy_gen{1};", "void vw_forget(const Texture& t);", tw),
        "template<class Make>\n" + block(texture, "VkImageView cached_image_view(Texture* tex, uint64_t key, Make&& make) {", tw),
        block(texture, "inline bool texture_touch_quick_inline(Texture* tex, bool for_sampling) {", tw),
        block(texture, "Texture* texture_get(const nvn_tex* t, bool for_sampling) {", tw),
        block(texture, "uint64_t texture_destroy_generation() {", tw),
        block(texture, "bool texture_still_resolved(uint32_t id, uint64_t since, uint64_t now) {", tw),
        block(texture, "uint32_t texture_epoch() {", tw),
        block(texture, "void dead_reap(uint64_t completed) {", tw),
        block(texture, "bool texture_for_copy(Texture* tex) {", tw),
        block(texture, "void texture_read_texels(const nvn_tex* t, unsigned level, unsigned layer0, const NVNcopyRegion* r,", tw),
    ]
    view_of = [
        "namespace mkwvk {",
        between(draw, "struct HandleHit {", "// (longshot) RX_VK_TRACE_TEX", dw),
        line_of(draw, "thread_local VkFormat last_view_format", dw),
        block(draw, "VkImageView texture_view_of(uint32_t handle, VkImageViewType want, ViewUse use,", dw),
        "}  // namespace mkwvk",
    ]
    return "\n\n".join(first) + "\n", "\n\n".join(second) + "\n", "\n\n".join(view_of) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"), help="GCC/Clang C++ compiler")
    parser.add_argument("--texture", default=str(ROOT / "gpu" / "vk" / "vk_texture.cpp"))
    parser.add_argument("--header", default=str(ROOT / "gpu" / "vk" / "vk_texture.h"))
    parser.add_argument("--draw", default=str(ROOT / "gpu" / "vk" / "vk_draw.cpp"))
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        sys.exit("C++ compiler not found: " + args.cxx)
    read = lambda p: Path(p).read_text(encoding="utf-8")
    first, second, view_of = cuts(read(args.texture), read(args.header), read(args.draw))
    windows = os.name == "nt"
    creation = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if windows else 0
    env = dict(os.environ)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")   # (llvm-mingw's runtime DLLs beside it)
    with tempfile.TemporaryDirectory(prefix="longshot-texture-threads-") as folder:
        for name, text in (("texture_threads_cut1.inc", first), ("texture_threads_cut2.inc", second),
                           ("texture_threads_view_of.inc", view_of)):
            (Path(folder) / name).write_text(text, encoding="utf-8")
        exe = Path(folder) / ("texture_threads.exe" if windows else "texture_threads")
        made = subprocess.run([cxx, "-std=c++20", "-O1", *([] if windows else ["-pthread"]), "-Wall", "-Wno-unused-function",
                               "-Wno-unused-variable", "-I" + folder, "-I" + str(ROOT / "gpu" / "vk"),
                               str(ROOT / "tests" / "texture_threads_test.cpp"), str(ROOT / "gpu" / "vk" / "vk_direct_ctx.cpp"),
                               "-o", str(exe)],
                              capture_output=True, text=True, env=env, timeout=300, creationflags=creation)
        if made.returncode:
            print(made.stdout + made.stderr, end="")
            sys.exit("FAIL: texture_threads_test.cpp does not compile")
        failed = 0
        for case in CASES:
            r = subprocess.run([str(exe), case], capture_output=True, text=True, env=env, timeout=300, creationflags=creation)
            out = (r.stdout + r.stderr).strip()
            print(out or "FAIL: %s: no output (exit %d)" % (case, r.returncode))
            failed += r.returncode != 0 or out != "PASS: " + case
    if failed:
        sys.exit("FAIL: %d of %d cases" % (failed, len(CASES)))


if __name__ == "__main__":
    main()
