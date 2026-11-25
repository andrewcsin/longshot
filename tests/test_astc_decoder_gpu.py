# SPDX-License-Identifier: GPL-3.0-or-later
"""Game-free check that the GPU ASTC decoder (gpu/vk/host_shaders/astc_decoder.comp) decodes exactly as ARM's astcenc does, and
that the one-pass converter built from it (ASTC_TO_BC3: astc_bc3_comp_spv.h), the image encoder (bc3_encoder.comp) and the two-step
route (RX_VK_ASTC_BC_SPLIT: the decoder built with ASTC_TO_TEXELS, then bc3_encoder.comp built with BC3_FROM_TEXELS) keep it.

Reference: gpu/vk/texdecode/astc.cpp (texdecode), equal to astcenc 6.0.0 byte for byte; tests/texdecode_astc_vectors.vec holds
4,694 blocks with astcenc's answers. Nothing here depends on suyu's decoder, which is wrong on some blocks.

Default mode (run_all.py; no GPU or Vulkan loader needed): compiles tests/astc_decoder_gpu.cpp against the checked-in SPIR-V headers
and texdecode; checks the vectors against astcenc's answers on the CPU, that the hand-built and synthetic blocks mean what they were
built to, that the level builder lays blocks out as texdecode's block-linear layout does, and that the SPIR-V headers are valid; and
here, that the encode half's one-colour table (host_shaders/bc3_encode.glsl) is the rule its comment states (--print-table prints
it) and that the shaders' push constants are gpu/vk/astc_convert.h's, field for field.

GPU mode (--device NAME, or --gpu; tests/run_vulkan_fixtures.py runs it on lavapipe with validation): dispatches the real compiled
shader, as the renderer does (the swizzled blocks as a storage buffer, its push constants, a storage view of an R8G8B8A8_UNORM
image), over every vector block in linear and sRGB mode, whole levels (layers, edge blocks, GOB tiles, a short binding) and the
hand-built blocks, and demands every texel equal to texdecode's. An illegal block is transparent black (the renderer's colour), a
partition with an HDR endpoint mode magenta (as texdecode and astcenc). On a failure it prints a table of how many blocks of each
class are equal, one step off and further off; --table prints it always. Then the converter on the same levels: its tile against
texdecode with no tolerance, its BC3 byte for byte the same encode half's fed texdecode's decode, decoded within stated PSNR
floors per footprint (vectors, gradients, flats, edges), tile edges in every footprint and size, and the image encoder; then the
two steps on the same levels: their texels bit-exact against texdecode, their BC3 byte-equal to the converter's, nothing written
around either, and their cheaper encode half (BC3_LSQ_PASSES=0, BC3_BOX=0) within the same floors; --table prints the PSNR tables
too.

python -I -B tests/test_astc_decoder_gpu.py --headers <Vulkan headers> [--device llvmpipe] [--table] [--print-table]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "gpu/vk/host_shaders"


def expand(q, bits):
    return (q << 3 | q >> 2) if bits == 5 else (q << 2 | q >> 4)


def best_pair(v, bits):
    """The pair (a, b) whose 2/3 point (2 E(a) + E(b)) / 3 is nearest v, plus 3/100 of |E(a) - E(b)|: the first in (a, b) order"""
    top = (1 << bits) - 1
    best_cost, best = None, None
    for a in range(top + 1):
        for b in range(top + 1):
            ea, eb = expand(a, bits), expand(b, bits)
            cost = abs(3 * (2 * ea + eb) - 9 * v) * 100 + 27 * abs(ea - eb)   # (the cost x 900, in integers: ties exact)
            if best_cost is None or cost < best_cost:
                best_cost, best = cost, (a, b)
    return best


def expected_table():
    out = []
    for v in range(256):
        a5, b5 = best_pair(v, 5)
        a6, b6 = best_pair(v, 6)
        out.append(a5 | b5 << 6 | a6 << 16 | b6 << 22)
    return out


def names(block, pattern):
    found = []
    for decl in re.findall(pattern, re.sub(r"//[^\n]*", "", block)):
        found += [n.strip().split("[")[0] for n in decl.split(",")]
    return found


def check_sources():
    """The one-colour table is its rule; the converter's and the image encoder's push constants are astc_convert.h's"""
    encode = (SHADERS / "bc3_encode.glsl").read_text(encoding="utf-8")
    found = re.search(r"const uint bc3_solid\[256\] = uint\[\]\((.*?)\);", encode, re.S)
    if not found or [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{8})u", found.group(1))] != expected_table():
        raise SystemExit("FAIL: bc3_encode.glsl's one-colour table is not the rule (--print-table prints the right one)")
    header = (ROOT / "gpu/vk/astc_convert.h").read_text(encoding="utf-8")
    push = names(re.search(r"struct Push \{(.*?)\};", header, re.S).group(1), r"\buint32_t\s+([^;]+);")
    image = names(re.search(r"struct ImagePush \{(.*?)\};", header, re.S).group(1), r"\b(?:u?int32_t)\s+([^;]+);")
    decoder = (SHADERS / "astc_decoder.comp").read_text(encoding="utf-8")
    block = re.search(r"^BEGIN_PUSH_CONSTANTS$(.*?)^END_PUSH_CONSTANTS$", decoder, re.S | re.M).group(1)
    shader = re.findall(r"UNIFORM\(\d+\)\s+u?(?:int|vec2)\s+(\w+);", block)
    if shader != ["block_dims", *push[1:]] or push[0] != "block_dims":
        raise SystemExit("FAIL: astc_decoder.comp's push constants %s are not astc_convert::Push's %s" % (shader, push))
    encoder = (SHADERS / "bc3_encoder.comp").read_text(encoding="utf-8")
    pc = names(re.search(r"uniform Push \{(.*?)\} pc;", encoder, re.S).group(1), r"\b(?:uint|int)\s+([^;]+);")
    if pc != image:
        raise SystemExit("FAIL: bc3_encoder.comp's push constants %s are not astc_convert::ImagePush's %s" % (pc, image))
    # (the two-step route's encode, bc3_encoder.comp built with BC3_FROM_TEXELS)
    texels = names(re.search(r"struct TexelsPush \{(.*?)\};", header, re.S).group(1), r"\buint32_t\s+([^;]+);")
    tp = names(re.search(r"uniform TexelsPush \{(.*?)\} pc;", encoder, re.S).group(1), r"\buint\s+([^;]+);")
    if tp != texels:
        raise SystemExit("FAIL: bc3_encoder.comp's BC3_FROM_TEXELS push constants %s are not astc_convert::TexelsPush's %s" % (tp, texels))
    print("PASS: the encode half's one-colour table is the rule (256 values, 5 and 6 bits); the converter's push constants are "
          "astc_convert::Push (%d fields), the image encoder's ImagePush (%d), the two steps' encode's TexelsPush (%d)"
          % (len(push), len(image), len(texels)), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or "g++")
    parser.add_argument("--headers", type=Path, required=True, help="path to Vulkan-Headers include directory")
    parser.add_argument("--gpu", action="store_true", help="dispatch astc_decoder_comp_spv.h on a Vulkan device")
    parser.add_argument("--gpu-device", "--device", dest="device", help="case-insensitive device-name substring (implies --gpu)")
    parser.add_argument("--table", action="store_true", help="print the per-class and PSNR tables even when everything passes")
    parser.add_argument("--print-table", action="store_true", help="print the encode half's one-colour table as its const array")
    args = parser.parse_args()
    args.gpu = args.gpu or bool(args.device)
    if args.print_table:
        words = expected_table()
        print("const uint bc3_solid[256] = uint[](")
        print(",\n".join("    " + ", ".join("0x%08Xu" % w for w in words[i:i + 8]) for i in range(0, 256, 8)))
        print(");")
        return 0
    check_sources()

    texdecode = ROOT / "gpu/vk/texdecode"
    sources = [ROOT / "tests/astc_decoder_gpu.cpp", texdecode / "astc.cpp", texdecode / "block_linear.cpp"]
    with tempfile.TemporaryDirectory(prefix="longshot-astc-gpu-") as directory:
        exe = Path(directory) / ("astc_decoder_gpu.exe" if os.name == "nt" else "astc_decoder_gpu")
        link_flags = ["-pthread"]
        if os.name == "nt" and "mingw" in args.cxx.lower():
            link_flags += ["-static"]
        libraries = ["-ldl"] if os.name != "nt" else ["-lshell32"]
        subprocess.run(
            [args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
             "-I", str(args.headers), "-I", str(ROOT / "gpu/vk"), "-I", str(ROOT / "tests"),
             *map(str, sources), "-o", str(exe), *link_flags, *libraries],
            check=True, timeout=300)
        env = os.environ.copy()
        if os.name == "nt":
            cxx_dir = str(Path(args.cxx).resolve().parent)
            if Path(cxx_dir).is_dir():
                env["PATH"] = cxx_dir + os.pathsep + env.get("PATH", "")
        cmd = [str(exe), str(ROOT / "tests/texdecode_astc_vectors.vec")]
        if args.gpu:
            cmd.append("--gpu")
            if args.device:
                cmd += ["--device", args.device]
        else:
            cmd.append("--cpu-only")
        if args.table:
            cmd.append("--table")
        result = subprocess.run(cmd, timeout=600 if args.gpu else 60, env=env)
        if result.returncode:
            raise SystemExit(result.returncode)
    return 0


if __name__ == "__main__":
    sys.exit(main())
