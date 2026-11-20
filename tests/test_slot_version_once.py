"""A texture or image binding reads its slot's version once (gpu/vk/vk_draw.cpp build_descriptors).

The descriptors' fingerprint (desc_fp_note, Descriptor reuse) and the view's lookup (texture_view_of) each called
texture_slot_version, in vk_bank.cpp, for every binding. build_descriptors now reads it once and gives both the value:

  - desc_fp_note's two forms are cut out of the source and compiled with a counting texture_slot_version: the one given
    the version records what the one that reads it records, reads nothing itself, and neither records or reads with the
    fingerprint off;
  - the texture and image loops read the version once, before the fingerprint, and hand that one to desc_fp_note and to
    texture_view_of; texture_view_of given a version reads none and keeps its hits by it, and the form without one reads
    the handle's slot's.

python -I -B tests/test_slot_version_once.py [--cxx g++]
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
#include <cstdint>
#include <cstdio>
#include <vector>
static int reads;
static uint32_t versions[1 << 20];
uint32_t texture_slot_version(int id) { reads++; return id >= 0 && id < (1 << 20) ? versions[id] : 0; }
static std::vector<uint64_t> fp;
static std::vector<uint64_t>& desc_fp() { return fp; }
static bool desc_fp_dummy = false, desc_fp_on = false;
@NOTE@
static int bad;
static void check(bool ok, const char* what) { if (!ok) std::printf("FAIL: %s\n", what), bad = 1; }
int main() {
    versions[0x12345] = 0xABCDE, versions[0] = 3, versions[0xFFFFF] = 0xFFFFFFFFu;
    const uint32_t handles[] = {0x7F012345u, 0x12345u, 0u, 0xFFFFFu, 0x001FFFFFu};
    for (uint32_t h : handles) {
        desc_fp_on = true, fp.clear(), desc_fp_dummy = false, reads = 0;
        desc_fp_note(h);
        check(reads == 1 && fp.size() == 1, "the fingerprint reads the version itself when it is not given one");
        const uint64_t read = fp[0];
        const bool dummy = desc_fp_dummy;
        fp.clear(), desc_fp_dummy = false, reads = 0;
        desc_fp_note(h, texture_slot_version((int)(h & 0xFFFFF)));
        check(reads == 1 && fp.size() == 1 && fp[0] == read && desc_fp_dummy == dummy,
              "given the version, the fingerprint records what it records reading it, and reads nothing more");
        check(read == ((uint64_t)versions[h & 0xFFFFF] << 20 | (h & 0xFFFFF)), "the entry is (version << 20 | slot)");
        check(dummy == (h == 0), "a handle read as 0 is noted");
        desc_fp_on = false, fp.clear(), desc_fp_dummy = false, reads = 0;
        desc_fp_note(h), desc_fp_note(h, 7);
        check(reads == 0 && fp.empty() && !desc_fp_dummy, "the fingerprint off: nothing read, nothing recorded");
    }
    if (!bad) std::puts("ok");
    return bad;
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
    src = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")

    # ---- texture_view_of: given the version, it reads none; the form without reads the handle's slot's ----
    given = block(src, "VkImageView texture_view_of(uint32_t handle, uint32_t version, VkImageViewType want, ViewUse use,")
    need("texture_slot_version(" not in given, "texture_view_of reads the slot's version though it is given it")
    need("it->second.version == version" in given and ", version, texture_epoch()," in given,
         "texture_view_of no longer keeps its hits by the version it is given")
    plain = block(src, "VkImageView texture_view_of(uint32_t handle, VkImageViewType want, ViewUse use,")
    need("texture_view_of(handle, texture_slot_version((int)(handle & 0xFFFFF)), want, use, storage_as, tex_out, level_out)" in plain,
         "texture_view_of without a version does not read the handle's slot's")

    # ---- build_descriptors: one read a binding, given to both ----
    build = block(src, "void build_descriptors(")
    read = "const uint32_t version = texture_slot_version((int)(handle & 0xFFFFF));"
    for loop, view in (
            (between(build, "for (const auto& d : info.texture_descriptors) {", "for (const auto& d : info.image_descriptors) {"),
             "texture_view_of(handle, version, vt, ViewUse::Sample,"),
            (block(build, "for (const auto& d : info.image_descriptors) {"), "texture_view_of(handle, version, vt, ViewUse::Storage,")):
        what = loop.splitlines()[0].strip()
        need(loop.count("texture_slot_version(") == 1 and read in loop, "a binding of this loop does not read its version once: " + what)
        need(loop.count("desc_fp_note(") == 1 and "desc_fp_note(handle, version);" in loop, "the fingerprint is not given the version: " + what)
        need(loop.count("texture_view_of(") == 1 and view in loop, "the view's lookup is not given the version: " + what)
        need(loop.index(read) < loop.index("desc_fp_note(handle, version);") < loop.index(view), "the version is not read first: " + what)

    note = block(src, "void desc_fp_note(uint32_t handle, uint32_t version) {") + "\n" + block(src, "void desc_fp_note(uint32_t handle) {")
    with tempfile.TemporaryDirectory(prefix="slot-version-") as tmp:
        c = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
        c.write_text(FIXTURE.replace("@NOTE@", note), encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True, timeout=120)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
        print(r.stdout, end="")
        if r.returncode or "ok" not in r.stdout:
            raise SystemExit("FAIL: desc_fp_note")
    print("PASS: a texture or image binding reads its slot's version once, for the fingerprint and the view")


if __name__ == "__main__":
    main()
