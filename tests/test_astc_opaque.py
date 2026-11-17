"""Which ASTC blocks are provably opaque (gpu/vk/astc_opaque.h, RX_VK_ASTC_BC1), with no game and no GPU.

Hand-built blocks of each kind (every colour endpoint mode in one partition and in several, partitions of different modes,
void-extent blocks, reserved modes, blocks that are not legal), the walk of a level's blocks in its block-linear storage
against the GPU decoder's address arithmetic, and 420000 random blocks against the tree's own ASTC decoder
(gpu/third_party/suyu/video_core/textures/astc.cpp): a block judged opaque must decode to alpha 255 in every texel.

    python -I -B tests/test_astc_opaque.py [--cxx g++]
"""
import argparse
import hashlib
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def check_source():
    """The texture code still asks the header, behind the switch, before it makes a BC1 image and of what each upload stages"""
    src = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    for needle in ('#include "astc_opaque.h"', 'env_on("RX_VK_ASTC_BC1")', "astc_opaque::level(",
                   "astc_bc1_on() && astc_blocks_opaque(x, x.guest_size)",
                   "opaque = opaque && astc_layer_opaque(tex, held.data() + k * tail, n);"):
        if needle not in src:
            raise SystemExit("vk_texture.cpp no longer has: " + needle)


# The renderer's own decoder (host_shaders/astc_decoder.comp) is what samples these textures, not the CPU one the fixture
# links: the functions astc_opaque.h's rules follow (the error checks, the block size and weight bits, the colour endpoint
# modes' alpha, the HDR texel path, void extents, the addressing), as they were when it was checked against them. A change
# there is a change to check astc_opaque.h against, then to put its hash here
DECODER_FUNCTIONS = ["bool IsError(uint mode)", "uvec2 DecodeBlockSize(uint mode)", "uint DecodeMaxWeight(uint mode)",
                     "int FindLayout(uint mode)", "uint GetBitLength(uint n_vals, uint encoding_index)",
                     "void FillError(ivec3 coord)", "void FillVoidExtentLDR(ivec3 coord)", "void DecompressBlock(ivec3 coord)",
                     "void ComputeEndpoints(out uvec4 ep1, out uvec4 ep2, uint color_endpoint_mode, uint color_values[32],",
                     "ivec4 BlueContract(int a, int r, int g, int b)", "bool IsHDRColorEndpointMode(uint cem)",
                     "uint SwizzleOffset(uvec2 pos)", "void main()"]
DECODER_SHA256 = "44c7f6974e537a8021889ed0621ada38b57125a3bbd6609c54d8a270d42b03d6"
# BC1 for an opaque source is BC3's colour block in the four-colour order (host_shaders/bc_encoder.comp: no texel's alpha
# under 0.5, so never the three-colour mode, whose index 3 is black in BC1_RGB)
ENCODER_FUNCTIONS = ["uvec2 EncodeColor(in vec4 texels[16], bool punch_through)", "void main()"]
ENCODER_SHA256 = "3a55b49c39d0f2a85b32d1d2fcb48a0686cc37ec9569b305cd24c9152d297f9a"


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def check_shaders():
    """The shaders astc_opaque.h and BC1 rest on are as they were checked against"""
    for path, functions, want, what in (
            ("gpu/vk/host_shaders/astc_decoder.comp", DECODER_FUNCTIONS, DECODER_SHA256, "check gpu/vk/astc_opaque.h against it"),
            ("gpu/vk/host_shaders/bc_encoder.comp", ENCODER_FUNCTIONS, ENCODER_SHA256,
             "check that BC1 for opaque texels is still BC3's colour block in the four-colour order")):
        src = (ROOT / path).read_text(encoding="utf-8")
        digest = hashlib.sha256("".join(block(src, f) for f in functions).encode("utf-8")).hexdigest()
        if digest != want:
            raise SystemExit("%s changed (%s): %s, then put the new hash in this test" % (path, digest, what))

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    check_shaders()
    gpu = ROOT / "gpu"
    with tempfile.TemporaryDirectory(prefix="astc-opaque-") as tmp:
        exe = Path(tmp) / "astc-opaque.exe"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-DNDEBUG", "-Wall", "-Wextra", "-Werror",
                        *([] if os.name == "nt" else ["-pthread"]),
                        # (the decoder's include folders, in the build's order (nx2/build.py), as system folders: its own
                        # warnings are not this test's)
                        "-isystem", str(gpu / "vk" / "compat"), "-isystem", str(gpu / "compat"),
                        "-isystem", str(gpu / "third_party" / "suyu"),
                        str(ROOT / "tests/astc_opaque_test.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=600)


if __name__ == "__main__":
    main()
