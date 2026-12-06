# SPDX-License-Identifier: GPL-3.0-or-later
"""Which variants of a compute program the shader preparation and the warm build (gpu/vk/vk_draw.cpp,
RX_VK_PRECOMPILE_COMPUTE_VARIANTS): where programs load at the game's create calls, a program's first kept variant and those
this install's play dispatched (longshot_compute_variants.bin), not every kept one (up to 64); "all" and a start that loads the
programs before the title build every one, as before.

The rule (compute_variants_first_only, compute_variant_learned, compute_variant_wanted) is cut out of the source and run
with stand-ins for the load mode and the learned file, once per setting:
- unset, loaded at create calls: the first variant, and a later one play dispatched here; not another;
- unset, loaded before the title: every one (that start keeps every kept variant ready and would compile them there);
- "all": every one.
And the source: the preparation's warm_compute asks it for each variant seed_compute hands its thread, counted from 0 for
each program, outside the warm apart from the translation (Mesa's Intel driver, which builds every one); precompile_warm asks
it for each variant it borrows. No game or GPU is needed.

python -I -B tests/test_compute_variants_first.py [--cxx g++]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_set>
#include <utility>
#include <vector>

struct Program { uint64_t key = 0, variant = 0; };
static bool at_create = true;
static bool programs_load_at_create() { return at_create; }
static uint64_t mix(uint64_t a, uint64_t b) { return a * 0x9E3779B97F4A7C15ull ^ (b + 0x632BE59BD9B4E019ull + (a << 6) + (a >> 2)); }
static std::vector<std::pair<uint64_t, uint64_t>> compute_variants_read() { return {{7, 72}}; }   // (play dispatched 7's 72)

@FIRST_ONLY@
@LEARNED@
std::atomic<int64_t> st_cv_first{0}, st_cv_learned{0}, st_cv_left{0};
@WANTED@

int main(int argc, char** argv) {
    at_create = argc > 1 && !std::strcmp(argv[1], "create");
    const Program first{7, 70}, other{7, 71}, learned{7, 72}, elsewhere{8, 72};
    // (the answer for the 0th, 1st, 2nd and 3rd kept variants: printed as four digits)
    std::printf("%d%d%d%d\n", compute_variant_wanted(first, 0), compute_variant_wanted(other, 1), compute_variant_wanted(learned, 2),
                compute_variant_wanted(elsewhere, 1));
    return 0;
}
'''


def check_source(draw):
    prep = block(draw, "bool prepare_run(")
    if "if (!warming_apart && !compute_variant_wanted(p, seed_variant_i++)) return;" not in prep:
        raise SystemExit("the preparation's warm_compute builds every variant, or asks the rule in the warm apart from the translation")
    if "warm_credited = 0, warm_seen = false, seed_variant_i = 0;" not in prep:
        raise SystemExit("the preparation does not count each compute program's variants from 0")
    apart = block(draw, "size_t warm_computes_apart(")
    if "compute_variant_wanted" in apart:
        raise SystemExit("the warm apart from the translation (Mesa's Intel driver) leaves variants out: not measured there")
    warm = block(draw, "void precompile_warm(void (*progress)(size_t done, size_t total)) {")
    if "if (!compute_variant_wanted(p, variant_i++)) return;" not in warm or "unsigned variant_i = 0;" not in warm:
        raise SystemExit("precompile_warm builds every variant of a compute program")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    check_source(draw)
    fixture = (FIXTURE.replace("@FIRST_ONLY@", block(draw, "bool compute_variants_first_only() {"))
               .replace("@LEARNED@", block(draw, "bool compute_variant_learned(uint64_t key, uint64_t variant) {"))
               .replace("@WANTED@", block(draw, "bool compute_variant_wanted(const Program& p, unsigned i) {")))
    with tempfile.TemporaryDirectory(prefix="compute-variants-first-") as tmp:
        src, exe = Path(tmp) / "variants.cpp", Path(tmp) / "variants"
        src.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", str(src), "-o",
                        str(exe)], check=True)
        cases = [
            ("unset, loaded at create calls", None, "create", "1010"),
            ("first, loaded at create calls", "first", "create", "1010"),
            ("unset, loaded before the title", None, "start", "1111"),
            ("all, loaded at create calls", "all", "create", "1111"),
        ]
        failed = []
        for what, value, mode, want in cases:
            env = {k: v for k, v in os.environ.items() if k != "RX_VK_PRECOMPILE_COMPUTE_VARIANTS"}
            if value is not None:
                env["RX_VK_PRECOMPILE_COMPUTE_VARIANTS"] = value
            got = subprocess.run([str(exe), mode], env=env, capture_output=True, text=True, check=True, timeout=60).stdout.strip()
            if got != want:
                failed.append(f"{what}: built {got} (first, another, one play dispatched, another program's), wanted {want}")
        if failed:
            raise SystemExit("\n".join(failed))
    print("PASS: a compute program's first variant and those play dispatched, where programs load at create calls; every one "
          "otherwise")


if __name__ == "__main__":
    main()
