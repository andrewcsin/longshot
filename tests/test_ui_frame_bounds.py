"""The game side's UI frame, as the renderer reads it (the renderer process plan's section 9, the game side's structured
data): with the renderer in its own process the frame's counts and indices are a hijacked game's. Cuts draw_mesh
(gpu/vk/vk_ui.cpp) and user_texture_update and make (gpu/vk/vk_paint.cpp) out of the renderer, builds them with stubs
under ASan and UBSan (plain when clang has no sanitizers) and checks:
- a mesh batch whose first index sits near 2^32 reads no index past the frame's (first + i wrapped round to a small
  number and passed the bound, then indexed far past the indices);
- a page's dirty rect at the end of int's range writes nothing (x + w overflowed int and passed the bound);
- a page or an image larger than any GPU's image (past 16384 a side) is not made: its pixels alone could be 16 GB.
The other parts of the frame are bounded where they are read (vk_ui.cpp: clips by nclips, quads by nquads, batches by
nbatches, indices' vertices by nvertices), the world layer's meshes by world_models.h's bad_mesh, the effects' passes by
fx_list.h and fx_spirv_check, the texture replacements by rp_custom.c (sides and bytes): tests/test_rp_marshal.py and
their own checks.

    python -I -B tests/test_ui_frame_bounds.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

PRELUDE = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "gpu/vk/ui_draw.h"
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
struct Pt { float x, y, u, v; float c[4]; };
using Poly = std::vector<Pt>;
namespace paint { struct List { int tris = 0; }; enum class Format { kRgba8, kAlpha8 }; }
static int fans;
static void fan(paint::List*, const Poly& p) { fans += (int)p.size() / 3; }
static const Poly* rounded_clip(const MkwUiFrame&, uint32_t, const float*) { return nullptr; }
static void clip_poly(Poly&, const Poly&) {}
namespace paint {
struct Texture {
    int w = 0, h = 0;
    Format format = Format::kRgba8;
    bool kept = false;
    std::vector<unsigned char> pixels;
    int bpp() const { return format == Format::kAlpha8 ? 1 : 4; }
};
static bool ready = true;
static int users = 0;
constexpr int kUserTextures = 64;
static std::vector<Texture*> live;
static void mark(Texture&, int, int, int, int) {}
'''

MAIN = r'''
}  // namespace paint
int main() {
    // a mesh batch near 2^32: no index read past the frame's
    std::vector<uint32_t> idx = {0, 1, 2, 0, 2, 3};
    std::vector<MkwUiVertex> v(4);
    MkwUiFrame f{};
    f.indices = idx.data(), f.nindices = (uint32_t)idx.size(), f.vertices = v.data(), f.nvertices = 4;
    MkwUiBatch b{};
    b.kind = MKW_UI_BATCH_MESH, b.first = 0xFFFFFFFEu, b.count = 6;
    paint::List dl;
    draw_mesh(&dl, f, b);
    CHECK(fans == 0);
    b.first = 0, b.count = 6;
    draw_mesh(&dl, f, b);
    CHECK(fans == 2);   // (a good batch still draws)
    // a page's dirty rect past int's range writes nothing; a good one is written
    paint::Texture t;
    t.w = 16, t.h = 16, t.kept = true, t.pixels.assign(16 * 16 * 4, 0);
    std::vector<unsigned char> px(64, 7);
    paint::user_texture_update(&t, 0x7FFFFFF0, 0, 0x20, 1, px.data());
    paint::user_texture_update(&t, 0, 0x7FFFFFF0, 1, 0x20, px.data());
    for (unsigned char c : t.pixels) CHECK(c == 0);
    paint::user_texture_update(&t, 2, 3, 4, 4, px.data());
    CHECK(t.pixels[(3 * 16 + 2) * 4] == 7);
    // past any GPU's image: not made
    CHECK(!paint::make(65536, 65536, paint::Format::kRgba8, true));
    CHECK(!paint::make(16385, 4, paint::Format::kAlpha8, true));
    paint::Texture* ok = paint::make(16384, 4, paint::Format::kAlpha8, true);
    CHECK(ok && ok->pixels.size() == 16384u * 4);
    for (paint::Texture* x : paint::live) delete x;   // (the test's own: else LeakSanitizer may count them)
    paint::live.clear();
    std::printf("ok ui frame bounds: mesh indices, a page's dirty rect, the pages' and images' sides\n");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    args = parser.parse_args()
    ui = (ROOT / "gpu/vk/vk_ui.cpp").read_text(encoding="utf-8")
    paint = (ROOT / "gpu/vk/vk_paint.cpp").read_text(encoding="utf-8")
    src = "\n".join([PRELUDE, "}  // namespace paint",
                     "static " + block(ui, "void draw_mesh(paint::List* dl, const MkwUiFrame& f, const MkwUiBatch& b) {"),
                     "namespace paint {",
                     "static " + block(paint, "Texture* make(int w, int h, Format format, bool kept) {"),
                     "static " + block(paint, "void user_texture_update(Texture* tex, int x, int y, int w, int h, const unsigned char* bytes) {"),
                     MAIN])
    compiler = shutil.which(args.cxx)
    if not compiler:
        raise SystemExit("FAIL: C++ compiler not found: " + args.cxx)
    with tempfile.TemporaryDirectory(prefix="ui-frame-bounds-") as temporary:
        c, exe = Path(temporary) / "t.cpp", Path(temporary) / "t"
        c.write_text(src, encoding="utf-8")
        base = [compiler, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-I" + str(ROOT),
                str(c), "-o", str(exe)]
        r = subprocess.run(base[:1] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[1:],
                           capture_output=True, text=True, timeout=300)
        if r.returncode:
            r = subprocess.run(base, capture_output=True, text=True, timeout=300)
            if r.returncode:
                raise SystemExit("FAIL: the compile:\n" + r.stdout + r.stderr)
            print("(no sanitizers with this compiler: built plain)")
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print((r.stdout + r.stderr).strip()[-3000:])
        if r.returncode:
            raise SystemExit("FAIL: the check exited %d" % r.returncode)
    print("PASS: the UI frame's mesh indices, a page's dirty rect and the pages' and images' sides stay bounded")


if __name__ == "__main__":
    main()
