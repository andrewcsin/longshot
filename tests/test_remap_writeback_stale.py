"""A remap's write-back keeps a newer image's texels over an older one's (texture_flush_to_guest, gpu/vk/vk_texture.cpp).

Before virtual pages are remapped (and when the CPU invalidates a range), texture_flush_to_guest writes every texture the GPU
drew there into its memory, in the texture list's order. OoT draws images inside the storage of an older render target it has
stopped using (the HUD labels in a 1920 x 1080 target's memory: evict_reason.h's write_back_stale, issue 993). Written after
them, the old target's write-back put its stale texels over theirs and marked those pages written: what the memory then holds,
and what the labels upload from, is the old target's.

Cut out of the source unmodified: texture_flush_to_guest and drawn_others. They run against a stub texture list, write-back
and guest memory; no GPU or game is involved. Each case lists the two textures in both orders and checks what the memory holds
where they overlap.

python -I -B tests/test_remap_writeback_stale.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "evict_reason.h"

struct Texture {
    uint32_t id = 0;
    uint64_t gpu = 0, guest_size = 0, last_written = 0, upload_gen = 0;
    bool gpu_written = true, uploaded = false, vw_listed = true;
};
std::vector<std::pair<int, std::unique_ptr<Texture>>> textures;   // (the real list's order is a hash's: here, the case's)
constexpr uint64_t kFlushMax = 16ull << 20;
std::mutex vw_mu;
std::map<uint64_t, uint64_t> vw;
constexpr uint64_t kBase = 0x1001e88fc00ull;
uint8_t memory[0x10000];   // (guest memory from kBase: each texture's write-back fills its clipped range with its id)
bool flushable(const Texture&) { return true; }
bool flush_texture(Texture& t, uint64_t lo, uint64_t hi) {
    const uint64_t from = std::max(t.gpu, lo), to = std::min(t.gpu + t.guest_size, hi);
    if (from < to) std::memset(memory + (from - kBase), (int)t.id, (size_t)(to - from));
    return true;
}
uint64_t memory_generation() { return 1; }
void watch_tex(const Texture*, const char*) {}
void logf(const char*, ...) {}

namespace {
/* DRAWN_OTHERS */
}

/* FLUSH_TO_GUEST */

// The old target #1 at kBase (0x8000 bytes), #2 drawn inside it at +0x1000 (0x400 bytes); both in the remapped range.
// target_frame / inner_frame: their last drawings. Returns the id the memory holds over #2's storage, 0 if mixed
static int run(uint64_t target_frame, uint64_t inner_frame, bool inner_first) {
    textures.clear();
    std::memset(memory, 0, sizeof memory);
    auto target = std::make_unique<Texture>(), inner = std::make_unique<Texture>();
    target->id = 1, target->gpu = kBase, target->guest_size = 0x8000, target->last_written = target_frame;
    inner->id = 2, inner->gpu = kBase + 0x1000, inner->guest_size = 0x400, inner->last_written = inner_frame;
    if (inner_first) textures.emplace_back(2, std::move(inner)), textures.emplace_back(1, std::move(target));
    else textures.emplace_back(1, std::move(target)), textures.emplace_back(2, std::move(inner));
    texture_flush_to_guest(kBase, 0x10000);
    const uint8_t v = memory[0x1000];
    for (int i = 0x1000; i < 0x1400; i++)
        if (memory[i] != v) return 0;
    return v;
}

int main() {
    int failed = 0;
    for (const bool inner_first : {true, false}) {
        const char* order = inner_first ? "the inner one listed first" : "the target listed first";
        // (#2 drawn at frame 3987 inside #1, last drawn at 3804: the memory there is #2's)
        if (const int got = run(3804, 3987, inner_first); got != 2) {
            std::printf("FAIL: an image drawn inside an older target (%s): its storage holds %s after the write-back, not its "
                        "own texels\n", order, got ? "the older target's texels" : "a mix");
            failed++;
        }
        // (the target drawn again over #2 after it: the memory there is the target's)
        if (const int got = run(4000, 3987, inner_first); got != 1) {
            std::printf("FAIL: a target drawn again over an image inside it (%s): that storage holds %s, not the target's "
                        "texels\n", order, got ? "the older image's texels" : "a mix");
            failed++;
        }
    }
    if (!failed) std::printf("remap write-back over a newer image's storage: ok\n");
    return failed ? 1 : 0;
}
"""


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    source = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    fixture = (FIXTURE.replace("/* DRAWN_OTHERS */", block(source, "std::vector<uint64_t> drawn_others(const std::vector<const Texture*>& ts)"))
               .replace("/* FLUSH_TO_GUEST */", block(source, "int texture_flush_to_guest(uint64_t lo, uint64_t size)")))
    with tempfile.TemporaryDirectory(prefix="longshot-remap-writeback-") as temp:
        cpp, exe = Path(temp) / "fixture.cpp", Path(temp) / "fixture.exe"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-I", str(ROOT / "gpu/vk"), str(cpp), "-o", str(exe)], check=True)
        if subprocess.run([str(exe)], timeout=30).returncode:
            raise SystemExit("remap write-back over a newer image's storage: failed")


if __name__ == "__main__":
    main()
