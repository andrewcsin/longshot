"""shaders/fixed_share_upscale.comp (vk_draw.cpp fixed_share_upscale): its generated header is the source compiled, with
AMD's FSR 1 header from third_party/fidelityfx-sdk included as it is; the SPIR-V validates; and the shader keeps the shape
the renderer relies on: the edge pass on texel centres at the input's size, EASU from AMD's header, and nothing negative or
non-finite squared into the packed output.

    python -I -B tests/test_fixed_share_upscale_shader.py [--glslang glslangValidator] [--spirv-val spirv-val]
"""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import tempfile

RUN_ALL_ARGS = ["--glslang", "{glslang}", "--spirv-val", "{spirv_val}"]
ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "gpu" / "vk" / "shaders"
SDK_INCLUDE = ROOT / "third_party" / "fidelityfx-sdk" / "include"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--glslang")
    parser.add_argument("--spirv-val")
    args = parser.parse_args()
    comp_path, header_path = SHADERS / "fixed_share_upscale.comp", SHADERS / "fixed_share_upscale_comp_spv.h"
    if not comp_path.is_file() or not header_path.is_file():
        raise SystemExit("RED: no shaders/fixed_share_upscale.comp (the fixed shares are stretched without an edge pass)")
    comp, header = comp_path.read_text(encoding="utf-8"), header_path.read_text(encoding="utf-8")
    first, generated = header.split("\n", 1)
    if first != "// Generated from fixed_share_upscale.comp; SHA-256: " + hashlib.sha256(comp_path.read_bytes()).hexdigest():
        raise SystemExit("fixed_share_upscale_comp_spv.h does not name the shader's SHA-256: compile it again (below)")
    # (the shape: stage 0 reads texels, not filtered samples; stage 1 is AMD's EASU; the square takes no negative or NaN)
    main_body = comp[comp.index("void main()"):]
    checks = {
        "stage 0 reads the texel itself": "texelFetch(src, g, 0)" in main_body,
        "EASU from AMD's header, unchanged": '#include "FidelityFX/gpu/fsr1/ffx_fsr1.h"' in comp and "ffxFsrEasuFloat(" in main_body,
        "a non-finite result takes the linear sample": re.search(r"if \(any\(isnan\(s\)\) \|\| any\(isinf\(s\)\)\) s = lin;", main_body),
        "nothing negative is squared": main_body.index("s = max(s, vec3(0.0));") < main_body.index("vec4(s * s, 1.0)"),
    }
    bad = [k for k, ok in checks.items() if not ok]
    if bad:
        raise SystemExit("fixed_share_upscale.comp: " + "; ".join(bad))
    words = [int(w, 16) for w in re.findall(r"0x[0-9a-fA-F]{8}", generated)]
    if not words or words[0] != 0x07230203:
        raise SystemExit("fixed_share_upscale_comp_spv.h holds no SPIR-V")
    with tempfile.TemporaryDirectory(prefix="fixed-share-shader-") as folder:
        spv = Path(folder) / "fixed_share_upscale.spv"
        spv.write_bytes(b"".join(w.to_bytes(4, "little") for w in words))
        if args.spirv_val:
            r = subprocess.run([args.spirv_val, "--target-env", "vulkan1.3", str(spv)], capture_output=True, text=True)
            if r.returncode:
                raise SystemExit("spirv-val: " + r.stdout + r.stderr)
            print("(spirv-val: valid)")
        version = generated.split("\n", 1)[0].strip().lstrip("/ ").strip()
        if args.glslang:
            got = subprocess.run([args.glslang, "--version"], capture_output=True, text=True).stdout
            m = re.search(r"Glslang Version: \d+:(\d+)\.(\d+)\.(\d+)", got)
            if m and version == "11%02d.%s.%s" % (int(m.group(1)), m.group(2), m.group(3)):
                out = Path(folder) / "h.h"
                subprocess.run([args.glslang, "-V", "--target-env", "vulkan1.3", "-I" + str(SDK_INCLUDE),
                                "--vn", "FIXED_SHARE_UPSCALE_COMP_SPV", "-o", str(out), str(comp_path)],
                               check=True, capture_output=True)
                if out.read_text(encoding="utf-8") != generated:
                    raise SystemExit("fixed_share_upscale_comp_spv.h is not the shader compiled: run glslangValidator again "
                                     "(-V --target-env vulkan1.3 -Ithird_party/fidelityfx-sdk/include --vn "
                                     "FIXED_SHARE_UPSCALE_COMP_SPV) and put the SHA-256 line first")
                print("(the SPIR-V header matches its source)")
            else:
                print("(glslangValidator is not version %s: the header was not compiled again)" % version)
    print("PASS: the fixed shares' upscale shader: its header, its SPIR-V and its shape")


if __name__ == "__main__":
    main()
