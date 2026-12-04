"""The PCIe link's rules (gpu/vk/pcie_link.h; no game, no GPU), compiled and run on made-up values, and the source that uses
them: the probe runs once the device is made and before the policy block is logged, it sets the device policy's slow_link
by the one rule, and its two switches are read there.

The rules: Linux's link speed strings and Windows' speed codes to GT/s, a link's GB/s by its line code, a sysfs PCI address,
the narrowest hop now and at most from the GPU up (the GPU's own kept apart), RX_VK_SLOW_LINK_GBPS's threshold and
RX_VK_SLOW_LINK's force, and the slow rule: forced, else the host-to-device GB/s measured under the threshold, never slow
with nothing measured.

    python -I -B tests/test_pcie_link.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

PROGRAM = r"""
#include "pcie_link.h"
#include <cmath>
#include <cstdio>
using namespace mkwvk::pcie_link;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL: %s (line %d)\n", #c, __LINE__); failures++; } } while (0)
static bool near(double a, double b) { return std::fabs(a - b) < 1e-6; }
int main() {
    CHECK(near(parse_gts("16.0 GT/s PCIe\n"), 16));
    CHECK(near(parse_gts("8 GT/s"), 8));
    CHECK(near(parse_gts("2.5 GT/s PCIe"), 2.5));
    CHECK(parse_gts("Unknown") == 0 && parse_gts("") == 0 && parse_gts(nullptr) == 0 && parse_gts("16") == 0 && parse_gts("-8 GT/s") == 0);
    CHECK(code_gts(1) == 2.5 && code_gts(3) == 8 && code_gts(4) == 16 && code_gts(6) == 64);
    CHECK(code_gts(0) == 0 && code_gts(7) == 0 && code_gts(0xffffffffu) == 0);
    CHECK(near(link_gbps(2.5, 16), 4.0));                  // (8b/10b)
    CHECK(near(link_gbps(8, 16), 8.0 * 16 * 128 / 130 / 8));   // (PCIe 3.0 x16: 15.75)
    CHECK(near(link_gbps(16, 4), 16.0 * 4 * 128 / 130 / 8));   // (PCIe 4.0 x4: 7.88)
    CHECK(link_gbps(0, 16) == 0 && link_gbps(16, 0) == 0);
    CHECK(pci_address("0000:01:00.0") && pci_address("0000:c1:00.1") && pci_address("10000:01:00.0") == false);
    CHECK(!pci_address("pci0000:00") && !pci_address("0000:01:00") && !pci_address("0000:0g:00.0") && !pci_address(nullptr));
    {   // (a laptop's GPU at rest: its own link at 2.5 GT/s x8 now, 16 GT/s x8 at most; the root port 16 GT/s x16 at most)
        Negotiated n;
        n.add(2.5, 8, 16, 8, "0000:01:00.0");
        n.add(2.5, 8, 16, 16, "0000:00:01.1");
        n.add(0, 0, 0, 0, "0000:00:00.0");   // (no link: not a hop)
        CHECK(n.hops == 2);
        CHECK(n.now.gts == 2.5 && n.now.width == 8 && !strcmp(n.now.where, "0000:01:00.0"));   // (the first of equals)
        CHECK(n.most.gts == 16 && n.most.width == 8 && !strcmp(n.most.where, "0000:01:00.0"));
        CHECK(n.own_now.gts == 2.5 && n.own_most.width == 8);
    }
    {   // (an eGPU: the card at x16, a Thunderbolt bridge further up at 8 GT/s x4)
        Negotiated n;
        n.add(16, 16, 16, 16, "the GPU");
        n.add(16, 16, 16, 16, "1 up from the GPU");
        n.add(8, 4, 8, 4, "2 up from the GPU");
        CHECK(n.hops == 3 && n.most.gts == 8 && n.most.width == 4 && !strcmp(n.most.where, "2 up from the GPU"));
        CHECK(n.own_most.gts == 16 && n.own_most.width == 16 && !strcmp(n.own_most.where, "the GPU"));
    }
    {   // (a hop with only its maximum known still counts)
        Negotiated n;
        n.add(0, 0, 8, 8, "the GPU");
        CHECK(n.hops == 1 && n.now.gbps() == 0 && n.most.gts == 8);
    }
    CHECK(threshold(nullptr) == kSlowGbps && threshold("") == kSlowGbps && threshold("abc") == kSlowGbps);
    CHECK(threshold("12.5") == 12.5 && threshold("0") == 0 && threshold("6 ") == 6);
    CHECK(threshold("-1") == kSlowGbps && threshold("7x") == kSlowGbps);
    CHECK(forced(nullptr) == -1 && forced("") == -1 && forced("  ") == -1);
    CHECK(forced("0") == 0 && forced("off") == 0 && forced("False") == 0 && forced("NO") == 0 && forced(" 0 ") == 0);
    CHECK(forced("1") == 1 && forced("yes") == 1 && forced("on") == 1 && forced("00") == 1 && forced("offx") == 1);
    CHECK(slow(6.5, kSlowGbps, -1));          // (PCIe 3.0 x8, as measured)
    CHECK(!slow(13.0, kSlowGbps, -1));        // (PCIe 3.0 x16)
    CHECK(!slow(0, kSlowGbps, -1));           // (nothing measured)
    CHECK(slow(0, kSlowGbps, 1) && !slow(6.5, kSlowGbps, 0) && slow(25, kSlowGbps, 1));
    CHECK(!slow(6.5, 0, -1));                 // (RX_VK_SLOW_LINK_GBPS=0: never slow)
    if (failures) return 1;
    std::printf("ok\n");
    return 0;
}
"""


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit("FAIL: %s no longer has: %s" % (where, needle))


def check_source():
    main = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    create = block(main, "bool create_device() {")
    call = "pcie_link_probe(has_extension(exts, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME));"
    need("create_device", create, [call])
    if not create.index("vkCreateDevice(dev.physical, &ci") < create.index("vkGetDeviceQueue(dev.device, dev.queue_family, 0, &dev.queue);") \
            < create.index(call):
        raise SystemExit("FAIL: create_device: the link is probed before the device and its queue are there")
    if not main.index('logf("vk: create_device failed");') < main.index("device_policy_log(dev.policy, dev.facts,"):
        raise SystemExit("FAIL: the policy block (with slow_link) is logged before create_device, so before the probe")
    probe = (VK / "vk_pcie_link.cpp").read_text(encoding="utf-8")
    body = block(probe, "void pcie_link_probe(bool pci_bus_info) {")
    need("pcie_link_probe", body, [
        "VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU",
        'pcie_link::threshold(getenv("RX_VK_SLOW_LINK_GBPS"))',
        'pcie_link::forced(getenv("RX_VK_SLOW_LINK"))',
        "dev.policy.slow_link = pcie_link::slow(m.up, threshold, forced);",
        'logf("vk: pcie link: ',
    ])
    policy = (VK / "device_policy.h").read_text(encoding="utf-8")
    need("device_policy.h", block(policy, "struct DevicePolicy {"), ["bool slow_link = false;"])
    need("device_policy_log", policy, ['l.flag("slow_link", p.slow_link);'])
    rows = (VK / "switches.def").read_text(encoding="utf-8")
    need("switches.def", rows, ["SW(RX_VK_SLOW_LINK, hw, bool,", "SW(RX_VK_SLOW_LINK_GBPS, tune, float,"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "pcie_link_test.cpp"
        exe = Path(tmp) / "pcie_link_test.exe"
        src.write_text(PROGRAM, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(VK), str(src), "-o", str(exe)], check=True)
        out = subprocess.run([str(exe)], capture_output=True, text=True)
        print(out.stdout, end="")
        if out.returncode:
            raise SystemExit("FAIL: pcie_link.h's rules")
    print("ok: pcie_link.h's rules, and the probe once the device is made, setting slow_link before the policy is logged")


if __name__ == "__main__":
    main()
