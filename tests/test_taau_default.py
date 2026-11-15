"""Which gameplay networks the FXAA stand-in takes (gpu/vk/taau_default.h), GPU by GPU: with RX_VK_TAAU_FULL_SIZE off,
exactly what it took before on every GPU (the full-size pass, 9dc98871eb7fc101, runs); on, it adds the full-size pass where
the matrix multiplies run in software, and nowhere else (not with RX_VK_NO_F16). PsychoV35 and RX_VK_TAAU_KEYS, which
taau_key decides, are tests/test_taau_env_lookup.py's. No game or GPU required.

python -I -B tests/test_taau_default.py [--cxx g++]
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

SOURCE = r'''
#include <cstdio>
#include <cstring>
#include "taau_default.h"
using namespace mkwvk::taau_default;
static int failures;
static void check(bool ok, const char* what) { if (!ok) ++failures, fprintf(stderr, "FAIL: %s\n", what); }
// (the default before taau_default.h: vk_draw.cpp taau_key's own)
static const char* before(const Gpu& g) { return g.mma_software || g.no_f16 ? "fd029a317a9a4b94" : "-"; }
int main() {
    constexpr const char* both = "fd029a317a9a4b94,9dc98871eb7fc101";
    constexpr const char* taau = "fd029a317a9a4b94";
    struct Case { const char* name; Gpu gpu; const char* on; };
    const Case cases[] = {
        // name                                          software no_f16   RX_VK_TAAU_FULL_SIZE on
        {"Steam Deck (VanGogh, RADV)",                   {true,  false},  both},
        {"Ryzen 780M APU (RADV: no 16x8x16 matrices)",   {true,  false},  both},
        {"RX 6600 (discrete, software)",                 {true,  false},  both},
        {"Intel integrated or Arc (software)",           {true,  false},  both},
        {"GTX 1650 (NVIDIA, software)",                  {true,  false},  both},
        {"RTX 4070 (cooperative matrices)",              {false, false},  "-"},
        {"Steam Deck with RX_VK_NO_F16",                 {true,  true},   taau},
        {"NVIDIA with RX_VK_NO_F16",                     {false, true},   taau},
    };
    for (const auto& c : cases) {
        char what[160];
        snprintf(what, sizeof what, "%s: RX_VK_TAAU_FULL_SIZE off is the default from before", c.name);
        check(!strcmp(keys(c.gpu, false), before(c.gpu)) && !full_size(c.gpu, false), what);
        snprintf(what, sizeof what, "%s: RX_VK_TAAU_FULL_SIZE on", c.name);
        check(!strcmp(keys(c.gpu, true), c.on) && full_size(c.gpu, true) == (c.on == both), what);
    }
    check(kTaau == 0xfd029a317a9a4b94ull && kFullSize == 0x9dc98871eb7fc101ull, "the networks' keys");
    printf("%s: %zu GPUs\n", failures ? "FAIL" : "ok", sizeof cases / sizeof cases[0]);
    return failures ? 1 : 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="taau-default-") as temp:
        folder = Path(temp)
        source, exe = folder / "taau_default_test.cpp", folder / "taau_default_test.exe"
        source.write_text(SOURCE, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk"), str(source),
                        "-o", str(exe)], check=True)
        if subprocess.run([str(exe)]).returncode:
            raise SystemExit(1)
    print("PASS: with the switch off every GPU takes the networks it took before; RX_VK_TAAU_FULL_SIZE=1 adds the full-size pass "
          "where the multiplies run in software")


if __name__ == "__main__":
    main()
