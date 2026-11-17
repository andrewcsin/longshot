"""The workgroup split (gpu/vk/wg_split.cpp, RX_VK_WG_SPLIT): its rewrite run on a hand-written module shaped like the ground
fog's lighting pass 27ee9883 (tests/wg_split/fixture.spvasm), game-free.

tests/wg_split/wg_split_test.cpp is compiled with gpu/vk/wg_split.cpp and:
  - splits the fixture 2, 4 and 8 ways and runs the rewritten module's ID and index arithmetic for every invocation of an
    asymmetric grid (3x2x5 groups): every logical (workgroup, local) pair the 8x8x8 module had comes out exactly once, and
    every workgroup-memory word index is the one the 8x8x8 module computes for that pair, each invocation's own within its
    new workgroup and inside the array;
  - checks that three remaps made wrong on purpose (z not remapped, WorkgroupId.z not divided, the local offset from z / k
    instead of z % k) are each caught by that;
  - checks the refusals: a barrier, memory barrier or group operation wider than a subgroup, a workgroup atomic in a called
    function (one in an uncalled function is left alone), slots that overlap (y or z stride) or run past their size, an index
    that is not affine, a z size k does not divide, z planes that are not whole waves of 32, LocalInvocationIndex read;
  - the dispatch's choice (direct, indirect, direct again; z * k at and past the limit; z = 0; not made yet), split_for and
    listed.
Then spirv-val, where this PC has it, on the 2-, 4- and 8-way modules. fixture_spv.h must be fixture.spvasm's as it is: its
first line names the SHA-256 of the .spvasm it was made from (--regenerate makes it again, with spirv-as).

    python -I -B tests/test_wg_split.py [--cxx g++] [--regenerate]
"""
import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / "tests" / "wg_split"
ASM, HEADER, TEST = HERE / "fixture.spvasm", HERE / "fixture_spv.h", HERE / "wg_split_test.cpp"


def asm_sha():
    return hashlib.sha256(ASM.read_bytes().replace(b"\r\n", b"\n")).hexdigest()


def fixture_words():
    """kFixture's words, read back from fixture_spv.h"""
    text = HEADER.read_text(encoding="utf-8")
    body = text[text.index("{") + 1:text.index("}")]
    return [int(t, 16) for t in body.replace("\n", " ").split(",") if t.strip()]


def regenerate():
    spirv_as = shutil.which("spirv-as")
    if not spirv_as:
        sys.exit("--regenerate needs spirv-as")
    with tempfile.TemporaryDirectory() as tmp:
        out = os.path.join(tmp, "f.spv")
        subprocess.run([spirv_as, "--target-env", "vulkan1.3", str(ASM), "-o", out], check=True)
        data = Path(out).read_bytes()
    words = struct.unpack("<%dI" % (len(data) // 4), data)
    lines = ["// generated from tests/wg_split/fixture.spvasm (sha256 %s) by spirv-as --target-env vulkan1.3:" % asm_sha(),
             "// python -I -B tests/test_wg_split.py --regenerate", "#pragma once", "#include <cstdint>",
             "static const uint32_t kFixture[] = {"]
    for i in range(0, len(words), 8):
        lines.append("    " + ", ".join("0x%08x" % w for w in words[i:i + 8]) + ",")
    lines.append("};")
    HEADER.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print("wrote", HEADER)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default="g++")
    ap.add_argument("--regenerate", action="store_true")
    a = ap.parse_args()
    if a.regenerate:
        regenerate()
    first = HEADER.read_text(encoding="utf-8").splitlines()[0]
    if asm_sha() not in first:
        print("FAIL: fixture_spv.h is not fixture.spvasm's (run --regenerate with spirv-as)")
        return 1
    with tempfile.TemporaryDirectory() as tmp:
        exe = os.path.join(tmp, "wg_split_test.exe")
        r = subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk"), "-I", str(HERE),
                            str(TEST), str(ROOT / "gpu" / "vk" / "wg_split.cpp"), "-o", exe])
        if r.returncode:
            print("FAIL: the test did not build")
            return 1
        r = subprocess.run([exe, tmp])
        if r.returncode:
            return 1
        spirv_val = shutil.which("spirv-val")
        if not spirv_val:
            print("note: no spirv-val here: the split modules are not validated")
            return 0
        original = os.path.join(tmp, "split1.spv")
        Path(original).write_bytes(struct.pack("<%dI" % len(fixture_words()), *fixture_words()))
        for k in (1, 2, 4, 8):
            m = os.path.join(tmp, "split%d.spv" % k)
            v = subprocess.run([spirv_val, "--target-env", "vulkan1.3", m], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if v.returncode:
                print("FAIL: spirv-val on the %d-way module:\n%s" % (k, v.stdout))
                return 1
            print("spirv-val: the %s module is valid" % ("8x8x8 fixture" if k == 1 else "%d-way" % k))
    return 0


if __name__ == "__main__":
    sys.exit(main())
