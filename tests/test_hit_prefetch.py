"""A handle table's places in the resolved handles' table are asked for at once (gpu/vk/vk_draw.cpp HitTable::prefetch).

A texture binding that is a handle table (OoT's clustered lights: one array element a light) looks each element up in
texture_view_of's flat table (RX_VK_TEX_HIT_FLAT), a miss a lookup one after another. build_descriptors now prefetches
every element's home place right after reading the table's handles. A hint only:

  - HitSlot and HitTable are cut out of the source and run: prefetching 10,000 random keys leaves every place as it
    was, and an empty table takes a prefetch;
  - the prefetches come after the table's handles are read and are keyed as texture_view_of keys its lookups below (the
    slot, the texture's view type, ViewUse::Sample, no storage format), only with the flat table on.

python -I -B tests/test_hit_prefetch.py [--cxx g++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block, between

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
typedef struct VkImageView_T* VkImageView;
struct Texture;
@HIT@
static int bad;
static void check(bool ok, const char* what) { if (!ok && bad++ < 10) std::printf("FAIL: %s\n", what); }
int main() {
    uint64_t seed = 0x9E3779B97F4A7C15ull;
    auto rnd = [&] { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return seed; };
    HitTable t;
    for (int i = 0; i < 3000; i++) {
        HitSlot& s = t.put(rnd());
        s.view = (VkImageView)(uintptr_t)(i + 1);
    }
    std::vector<unsigned char> before(t.slots.size() * sizeof(HitSlot));
    std::memcpy(before.data(), t.slots.data(), before.size());
    const uint32_t used = t.used;
    for (int i = 0; i < 10000; i++) t.prefetch(rnd());
    check(!std::memcmp(before.data(), t.slots.data(), before.size()) && t.used == used, "prefetch leaves the table as it was");
    HitTable empty;
    empty.prefetch(1);
    check(empty.slots.empty() && empty.used == 0, "an empty table takes a prefetch and stays empty");
    if (!bad) std::puts("ok");
    return bad != 0;
}
"""


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def compiler(given):
    """The C++ compiler: --cxx, else CXX, else the configured llvm-mingw's clang++ (LONGSHOT_MINGW), else clang++, g++ or c++
    from the path"""
    for c in (given, os.environ.get("CXX")):
        if c:
            return shutil.which(c) or c
    mingw = os.path.join(os.environ.get("LONGSHOT_MINGW", ""), "bin", "clang++.exe")
    if os.environ.get("LONGSHOT_MINGW") and os.path.isfile(mingw):
        return mingw
    for name in ("clang++", "g++", "c++"):
        if shutil.which(name):
            return shutil.which(name)
    sys.exit("no C++ compiler: give --cxx or set CXX")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", help="the C++ compiler (else CXX, then llvm-mingw's clang++, then clang++, g++ or c++)")
    a = p.parse_args()
    a.cxx = compiler(a.cxx)
    draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    view = block(draw, "VkImageView texture_view_of(uint32_t handle, VkImageViewType want, ViewUse use,")
    need("(uint64_t)(handle & 0xFFFFF) | (uint64_t)want << 20 | (uint64_t)use << 28 | (uint64_t)storage_as << 32" in view,
         "texture_view_of's key is not the one this check compares the prefetches' with")
    build = block(draw, "void build_descriptors(")
    tex = between(build, "for (const auto& d : info.texture_descriptors) {", "for (const auto& d : info.image_descriptors) {")
    need("hits.prefetch((uint64_t)(table[k] & 0xFFFFF) | (uint64_t)vt << 20 | (uint64_t)ViewUse::Sample << 28 |\n"
         "                                      (uint64_t)VK_FORMAT_UNDEFINED << 32);" in tex,
         "a handle table's prefetches are not keyed as its lookups")
    need("texture_view_of(handle, vt, ViewUse::Sample, VK_FORMAT_UNDEFINED, &tex)" in tex,
         "the table's lookups are not texture_view_of(handle, vt, ViewUse::Sample, VK_FORMAT_UNDEFINED)")
    need(tex.index("stage_handles(s, st, d.handle_program, d.count, table.data());") < tex.index("hits.prefetch("),
         "the prefetches come before the table's handles are read")
    need(tex.index("if (flat) {") < tex.index("hits.prefetch("), "the prefetches are made with the flat table off")
    hit = block(draw, "struct HitSlot {") + ";\n" + block(draw, "struct HitTable {") + ";"
    need("void prefetch(uint64_t key) const {" in hit, "HitTable has no prefetch")
    with tempfile.TemporaryDirectory(prefix="hit-prefetch-") as tmp:
        c = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
        c.write_text(FIXTURE.replace("@HIT@", hit), encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True, timeout=120)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print(r.stdout, end="")
        if r.returncode or "ok" not in r.stdout:
            raise SystemExit("FAIL: HitTable::prefetch")
    print("PASS: a handle table's places are asked for at once, keyed as its lookups, and nothing changes")


if __name__ == "__main__":
    main()
