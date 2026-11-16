"""The Radeon 860M decodes ASTC on the CPU by default on Windows (gpu/vk/vk_texture.cpp astc_on_cpu; no game or GPU).

PCI 1002:1114 is the 860M in #1040. The same Kokiri Forest arrays lose the device on the GPU decoder. The desktop
iGPUs 1002:164E and 1002:13C0 already default to the CPU. Another AMD id, and the same id on another vendor, stay on the
GPU. RX_VK_ASTC_CPU=0 forces the GPU, and =1 forces the CPU. Off Windows the default stays the GPU.

The Windows branch is compiled with -D_WIN32 on this PC too: the decision is inside #ifdef _WIN32, and this machine
is Linux. Each case is a fresh process, because astc_on_cpu() caches its first answer.

python -I -B tests/test_astc_cpu_860m.py [--cxx g++]
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
AMD = "0x1002"
NVIDIA = "0x10DE"


def source(win):
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    fn = block(tex, "bool astc_on_cpu()")
    define = "#define _WIN32\n" if win else ""
    return define + """
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "%s/gpu/vk/compat/longshot_env.h"

struct Props { uint32_t vendorID; uint32_t deviceID; };
struct Dev { Props props; };
Dev dev;
void logf(const char*) {}

%s

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    dev.props.vendorID = (uint32_t)strtoul(argv[1], 0, 0);
    dev.props.deviceID = (uint32_t)strtoul(argv[2], 0, 0);
    printf("%%d\\n", astc_on_cpu() ? 1 : 0);
    return 0;
}
""" % (ROOT.as_posix(), fn)


def build(cxx, src, out):
    r = subprocess.run(
        [cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-o", out, src],
        capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(r.stderr or r.stdout)


def run(bin, vendor, device, env_value):
    env = os.environ.copy()
    env.pop("RX_VK_ASTC_CPU", None)
    if env_value is not None:
        env["RX_VK_ASTC_CPU"] = env_value
    r = subprocess.run([bin, vendor, device], capture_output=True, text=True, env=env)
    if r.returncode:
        raise SystemExit(r.stderr or "astc_on_cpu probe exited %d" % r.returncode)
    return r.stdout.strip()


def expect(bin, vendor, device, env_value, want, why):
    got = run(bin, vendor, device, env_value)
    if got != want:
        raise SystemExit("%s: vendor %s device %s env %s got %s, want %s" % (
            why, vendor, device, env_value, got, want))


def main():
    cxx = "g++"
    args = sys.argv[1:]
    if len(args) >= 2 and args[0] == "--cxx":
        cxx = args[1]
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        win_src, lin_src = d / "win.cpp", d / "lin.cpp"
        win_bin, lin_bin = d / "win", d / "lin"
        win_src.write_text(source(True), encoding="utf-8")
        lin_src.write_text(source(False), encoding="utf-8")
        build(cxx, str(win_src), str(win_bin))
        build(cxx, str(lin_src), str(lin_bin))
        expect(str(win_bin), AMD, "0x1114", None, "1",
               "860M (PCI 1002:1114) still decodes ASTC on the GPU by default")
        expect(str(win_bin), AMD, "0x164E", None, "1", "Ryzen 7000 desktop iGPU")
        expect(str(win_bin), AMD, "0x13C0", None, "1", "Ryzen 9000 desktop iGPU")
        expect(str(win_bin), AMD, "0x164F", None, "0", "another AMD id stays on the GPU decoder")
        expect(str(win_bin), NVIDIA, "0x1114", None, "0", "the 860M's id on another vendor")
        expect(str(win_bin), AMD, "0x1114", "0", "0", "RX_VK_ASTC_CPU=0 forces the GPU decoder")
        expect(str(win_bin), AMD, "0x9999", "1", "1", "RX_VK_ASTC_CPU=1 forces the CPU")
        expect(str(lin_bin), AMD, "0x1114", None, "0", "off Windows the default stays the GPU")
        expect(str(lin_bin), AMD, "0x1114", "1", "1", "the switch still forces the CPU off Windows")
    print("ok")


if __name__ == "__main__":
    main()
