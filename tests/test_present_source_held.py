"""The texture a present shows is held for dead_targets::kPresentHold presents (gpu/vk/vk_texture.cpp texture_for_present,
dead_targets_sweep, reuse_retire_frame; gpu/vk/vk_replay.cpp do_present). No game or GPU required.

do_present picks its source (texture_for_present), then texture_frame runs (the eviction pass, the dead targets' sweep, the
retirement of images that served a new texture) before present_image copies the source to the window, and that copy is known to
be done only when its frame slot's fence is waited, up to kPresentSlotsMax presents later. A source none of those leave alone can
be erased and its image pooled or destroyed while the window still copies it: texture_for_present's fallback (a texture rendered
at the presented storage in another description), which a plain blit leaves at its old last_frame and last_value, is the one at
risk. This cuts the real texture_for_present, dead_targets_sweep and reuse_retire_frame out of vk_texture.cpp, and do_present's
line that picks the source out of vk_replay.cpp, and runs them against stand-ins:

  - a present's fallback source, drawn over by another target, stays through the presents after it (another texture shown,
    its retirement asked) and goes once the hold is over;
  - the Output preview's texture (texture_for_present's early return) is held the same way;
  - a present of nothing and a dropped output have no source: present_source is cleared;
  - the hold is longer than the frame slots (kPresentSlotsMax, vk_internal.h).

texture_frame's eviction pass is run so by tests/test_target_retention.py (cases 3 and 4), and the compaction's exclusion read
by tests/test_vram_compact.py.

python -I -B tests/test_present_source_held.py [--cxx clang++]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from compiler_command import compiler_command, parse_compiler   # noqa: E402
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "dead_targets.h"
#include "target_overlap.h"
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
namespace mkwvk {
constexpr unsigned VK_IMAGE_ASPECT_COLOR_BIT = 1;
struct nvn_tex { uint64_t gpu; int output_preview; };
struct Texture {   // (vk_texture.h's, the fields these read)
    uint64_t gpu = 0, guest_size = 0x1000, bytes = 0x1000, last_frame = 0, presented = 0, first_render_frame = 1, last_value = 0,
             last_written = 1;
    uint32_t id = 0, width = 64, height = 16, depth = 1, levels = 1, layers = 1, nvn_format = 0, aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    bool gpu_written = true, uploaded = false, reuse_retire = false;
};
uint64_t frame_no = 1, completed_value = 100;
const Texture* present_source = nullptr;
std::unordered_map<uint64_t, std::unique_ptr<Texture>> textures;   // (by an id here; by its key there)
std::multimap<uint64_t, Texture*> by_gpu;   // (every texture at its storage)
std::map<uint64_t, Texture*> described;     // (the texture of a present's description: texture_get's answer)
std::set<const Texture*> went;              // (destroy_later's: its image to the pool or the dead list)
Texture* texture_get(const nvn_tex* t, bool) {
    if (!t) return nullptr;
    auto it = described.find(t->gpu);
    return it == described.end() ? nullptr : it->second;
}
void destroy_later(Texture& t, uint64_t) { went.insert(&t); }
void forget_gpu(Texture* t) {
    for (auto it = by_gpu.begin(); it != by_gpu.end();) it = it->second == t ? by_gpu.erase(it) : std::next(it);
}
void watch_tex(const Texture*, const char*) {}
bool remade_log_on() { return false; }
struct Evicted { uint64_t frame; bool rendered; };
std::mutex evicted_mu, from_memory_mu, reuse_mu;
std::unordered_map<uint64_t, Evicted> evicted_at;
std::unordered_map<const Texture*, uint64_t> remade;
std::unordered_map<uint64_t, uint64_t> evicted_from_memory;
uint64_t evicted_key(uint64_t gpu, uint32_t, uint32_t, uint32_t) { return gpu; }
uint64_t dead_min_unused_presents() { return 1; }
uint64_t st_dead_swept, st_dead_swept_bytes;
std::atomic<int64_t> st_reuse_retired{0};
std::vector<Texture*> rendered_targets, reuse_gone;
/* CUT */
Texture* do_present_source(const nvn_tex* t, bool dropped_output) {   // (do_present's line, as vk_replay.cpp has it)
    /* PRESENT */
    return tex;
}
Texture* make(uint64_t id, uint64_t gpu, bool rendered) {
    auto& t = textures[id];
    t = std::make_unique<Texture>();
    t->id = (uint32_t)id, t->gpu = gpu, t->gpu_written = rendered;
    by_gpu.emplace(gpu, t.get());
    if (rendered) rendered_targets.push_back(t.get());
    return t.get();
}
/// presents `from` to `to` (texture_frame's frame_no), `shown` presented at each but the last: the sweep and the retirement
/// run as texture_frame runs them, and `held` must stay until `until`, then go
void presents(uint64_t from, uint64_t to, const nvn_tex& shown, Texture* held, uint64_t until, Texture* other) {
    for (uint64_t f = from; f <= to; f++) {
        frame_no = f, other->last_frame = f;
        if (f == from + 1) held->reuse_retire = true, reuse_gone.push_back(held);   // (its image served a new texture)
        dead_targets_sweep(100);
        reuse_retire_frame();
        CHECK((went.count(held) != 0) == (f > until));   // (held while the window may still copy it, then gone)
        CHECK(!went.count(other));
        if (f < to) CHECK(do_present_source(&shown, false) == other && present_source == other);
    }
}
/// a dead target at `at` and the target drawn at `at` + 2 KB after its last use, covering half of it (presented by its storage)
std::pair<Texture*, Texture*> dead_pair(uint64_t id, uint64_t at) {
    Texture* dead = make(id, at, true);
    Texture* over = make(id + 1, at + 0x800, true);
    described[at + 0x800] = over;
    over->last_written = 1000;
    return {dead, over};
}
}  // namespace mkwvk
using namespace mkwvk;
int main() {
    const uint64_t hold = 9;   // (dead_targets::kPresentHold)
#if CASE == 1
    // the game presents storage G in a description never rendered (a): the present shows b, rendered at G in another one (the
    // fallback). c covers half of b: b is a dead target, as soon as nothing holds it
    const uint64_t G = 0x100000;
    described[G] = make(1, G, false);
    auto [b, c] = dead_pair(2, G);
    const nvn_tex shown{G, 0}, other{G + 0x800, 0};
    frame_no = 20;
    CHECK(do_present_source(&shown, false) == b && present_source == b);
    presents(21, 30, other, b, 20 + hold, c);
    CHECK(!textures.count(2) && std::find(rendered_targets.begin(), rendered_targets.end(), b) == rendered_targets.end());
    std::puts("PASS: a fallback source held for the presents after it, then let go");
#elif CASE == 2
    // the Output preview's texture (texture_for_present's own return for it), drawn over the same way: held the same
    const uint64_t P = 0x200000;
    auto [p, q] = dead_pair(4, P);
    described[P] = p;
    const nvn_tex preview{P, 1}, after{P + 0x800, 0};
    frame_no = 40;
    CHECK(do_present_source(&preview, false) == p && present_source == p);
    presents(41, 50, after, p, 40 + hold, q);
    std::puts("PASS: the Output preview's texture held for the presents after it, then let go");
#else
    // a dropped output (a held present after its generation's release) and a present of nothing show nothing: no source, not
    // the one shown before
    auto [p, q] = dead_pair(6, 0x300000);
    (void)p;
    const nvn_tex after{0x300000 + 0x800, 0};
    frame_no = 60;
    CHECK(do_present_source(&after, false) == q && present_source == q);
    CHECK(do_present_source(&after, true) == nullptr && present_source == nullptr);
    CHECK(do_present_source(&after, false) == q && present_source == q);
    CHECK(do_present_source(nullptr, false) == nullptr && present_source == nullptr);
    std::puts("PASS: no source for a dropped output or an empty present");
#endif
    (void)hold;
    return 0;
}
"""

SLOTS = r"""
#include <cstdint>
#include "dead_targets.h"
constexpr int kPresentSlotsMax = @SLOTS@;   // (vk_internal.h's)
static_assert(mkwvk::dead_targets::kPresentHold > (uint64_t)kPresentSlotsMax,
              "a present's source is held past the window copy's frame slot coming round again");
int main() { return 0; }
"""


def default_cxx():
    """--cxx, else CXX, else the configured llvm-mingw (LONGSHOT_MINGW), else clang++, g++ or c++ on the PATH"""
    if os.environ.get("CXX"):
        return compiler_command("CXX")
    mingw = os.environ.get("LONGSHOT_MINGW")
    for name in ("clang++.exe", "clang++"):
        if mingw and os.path.isfile(os.path.join(mingw, "bin", name)):
            return [os.path.join(mingw, "bin", name)]
    found = compiler_command("CXX", "clang++", "g++", "c++")
    if not found[0]:
        raise SystemExit("test_present_source_held: no C++ compiler (pass --cxx)")
    return found


def compiled(cxx, name, source, defines=()):
    """Compiles and runs one case. Returns what failed, or None"""
    with tempfile.TemporaryDirectory(prefix="present-source-held-") as temp:
        src, exe = Path(temp) / (name + ".cpp"), Path(temp) / (name + ".exe")
        src.write_text(source, encoding="utf-8")
        built = subprocess.run(cxx + ["-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                                      "-Wno-unused-variable", *defines, "-I", str(ROOT / "gpu" / "vk"), str(src), "-o",
                                      str(exe)], text=True, capture_output=True)
        if built.returncode:
            return "%s: does not compile: %s" % (name, built.stderr.strip()[-1500:])
        r = subprocess.run([str(exe)], text=True, capture_output=True, timeout=60)
        print(name + ": " + r.stdout, end="")
        if r.returncode:
            return "%s: %s" % (name, (r.stderr or "exit %d" % r.returncode).strip())
        return None


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default=None)
    a = p.parse_args()
    cxx = parse_compiler(a.cxx) if a.cxx else default_cxx()
    tex = (ROOT / "gpu" / "vk" / "vk_texture.cpp").read_text(encoding="utf-8")
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    internal = (ROOT / "gpu" / "vk" / "vk_internal.h").read_text(encoding="utf-8")
    cut = "\n".join(block(tex, marker) for marker in (
        "template <class Set> void rendered_forget(const Set& gone) {", "Texture* texture_for_present(const nvn_tex* t) {",
        "void dead_targets_sweep(uint64_t completed) {", "void reuse_retire_frame() {"))
    present = block(replay, "void do_present(const nvn_tex* t, const int crop[4], uint64_t native_generation")
    line = between(present, "Texture* tex = ", "\n", where="vk_replay.cpp do_present")
    if "texture_for_present(" not in line or present.count("texture_for_present(") != 1:
        raise SystemExit("FAIL: do_present no longer picks its source in one line 'Texture* tex = ...texture_for_present(...)'")
    slots = re.search(r"constexpr int kPresentSlotsMax = (\d+);", internal)
    if not slots:
        raise SystemExit("FAIL: vk_internal.h has no 'constexpr int kPresentSlotsMax = <n>;'")
    hold = FIXTURE.replace("/* CUT */", cut).replace("/* PRESENT */", line)
    fails = [f for f in [compiled(cxx, name, hold, ["-DCASE=%d" % n]) for n, name in (
        (1, "fallback_source_held"), (2, "output_preview_held"), (3, "dropped_or_empty_no_source"))]
        + [compiled(cxx, "hold_over_slots", SLOTS.replace("@SLOTS@", slots.group(1)))] if f]
    for f in fails:
        print("FAIL: " + f)
    if fails:
        raise SystemExit(1)
    print("PASS: the present's source held for dead_targets::kPresentHold presents")


if __name__ == "__main__":
    main()
