"""Task and mesh programs keep the driver's optimizer on Mesa's RADV and AMD RDNA 4.

On AMD pre-RDNA 4 the task and mesh programs are built without the optimizer (PR 430: the RX 6600 losing the device in
issues 461 and 484), but on RADV the unoptimized task programs run long enough to reset the GPU while the save loads at
the Great Deku Tree (issue 1000). On RDNA 4 (RX 9 / GFX12) the optimizer is enabled by default, and RX_VK_MESH_OPT=0/1
still overrides the default.

python -I -B tests/test_radv_mesh_optimizer.py --cxx g++
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
DRAW = ROOT / "gpu" / "vk" / "vk_draw.cpp"
ENV_H = ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"

DRIVER_AMD_PROP = 1
DRIVER_RADV = 3
DRIVER_NVIDIA = 4
DRIVER_INTEL_MESA = 6


def run_cxx_cases(cxx, cut_expr):
    stub = (
        ENV_H.read_text(encoding="utf-8")
        + "\n#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n"
        + "enum { VK_DRIVER_ID_MESA_RADV = 3 };\n"
        + "struct { struct { uint32_t vendorID; char deviceName[256]; } props; int driver_id; } dev;\n"
        + "int main(int argc, char** argv) {\n"
        + "    if (argc < 4) return 2;\n"
        + "    dev.props.vendorID = static_cast<uint32_t>(std::strtoul(argv[1], nullptr, 0));\n"
        + "    dev.driver_id = std::atoi(argv[2]);\n"
        + "    std::strncpy(dev.props.deviceName, argv[3], sizeof(dev.props.deviceName) - 1);\n"
        + "    dev.props.deviceName[sizeof(dev.props.deviceName) - 1] = '\\0';\n"
        + cut_expr
        + "\n    const bool disable_opt = (amd && !mesh_opt);\n"
        + "    std::printf(\"%d\\n\", disable_opt ? 1 : 0);\n"
        + "    return 0;\n"
        + "}\n"
    )
    cases = [
        (0x1002, DRIVER_AMD_PROP, "AMD Radeon RX 9060 XT", None, False, "RDNA 4 RX 9060 XT default (optimizer on)"),
        (0x1002, DRIVER_AMD_PROP, "AMD Radeon GFX1201", None, False, "RDNA 4 GFX1201 default (optimizer on)"),
        (0x1002, DRIVER_AMD_PROP, "AMD Radeon RX 6600", None, True, "RDNA 2 RX 6600 default (optimizer off)"),
        (0x1002, DRIVER_AMD_PROP, "AMD Radeon RX 7900 XTX", None, True, "RDNA 3 RX 7900 XTX default (optimizer off)"),
        (0x1002, DRIVER_RADV, "AMD Radeon RX 6800 XT", None, False, "RADV default (optimizer on)"),
        (0x1002, DRIVER_AMD_PROP, "AMD Radeon RX 6600", "1", False, "RX 6600 RX_VK_MESH_OPT=1"),
        (0x1002, DRIVER_AMD_PROP, "AMD Radeon RX 9060 XT", "0", True, "RX 9060 XT RX_VK_MESH_OPT=0"),
        (0x1002, DRIVER_AMD_PROP, "AMD Radeon RX 9060 XT", "", False, "RX 9060 XT RX_VK_MESH_OPT empty"),
        (0x10DE, DRIVER_NVIDIA, "NVIDIA GeForce RTX 4090", None, False, "NVIDIA default (optimizer on)"),
        (0x8086, DRIVER_INTEL_MESA, "Intel(R) Arc(TM) B580", None, False, "Intel default (optimizer on)"),
    ]
    with tempfile.TemporaryDirectory(prefix="radv-mesh-opt-") as folder:
        folder = Path(folder)
        src = folder / "t.cpp"
        exe = folder / "t.exe"
        src.write_text(stub, encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", str(src), "-o", str(exe)], check=True)
        for vendor, driver, name, env_val, expect_disable_opt, desc in cases:
            env = os.environ.copy()
            if env_val is None:
                env.pop("RX_VK_MESH_OPT", None)
            else:
                env["RX_VK_MESH_OPT"] = env_val
            run = subprocess.run([str(exe), hex(vendor), str(driver), name], env=env, capture_output=True, text=True, check=True, timeout=10)
            got = run.stdout.strip() == "1"
            if got != expect_disable_opt:
                raise SystemExit(f"FAIL {desc}: expected disable_opt={expect_disable_opt}, got {got}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    draw = DRAW.read_text(encoding="utf-8")
    start = draw.index("static const bool amd =")
    cut = draw[start:draw.index("if (amd && !mesh_opt)", start)]
    for needle, why in (
        ("dev.props.vendorID == 0x1002", "the rule is no longer limited to AMD"),
        ("dev.driver_id != VK_DRIVER_ID_MESA_RADV", "RADV builds task and mesh programs without the optimizer again"),
        ('"RX_VK_MESH_OPT"', "RX_VK_MESH_OPT=1 no longer builds them with the optimizer"),
        ("env_value_off(", "build_graphics does not check env_value_off"),
        ('"RX 9"', "build_graphics does not check RDNA 4 RX 9"),
        ('"GFX12"', "build_graphics does not check RDNA 4 GFX12"),
        ("if (amd && !mesh_opt)", "the optimizer is not turned off by the AMD rule and its override"),
        ("VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT", "the rule no longer turns the optimizer off"),
    ):
        if needle not in draw[start:draw.index("told++", start)]:
            raise SystemExit(f"vk_draw.cpp: {why}")
    run_cxx_cases(args.cxx, cut)
    print("RADV and RDNA 4 task/mesh optimizer policy ok")


if __name__ == "__main__":
    main()
