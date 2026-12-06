"""The shader preparation tells the builder its real counts, for RecompLauncher's text ("Preparing shaders · 5,000 of 65,000 programs").

`longshot --prepare-shaders` says `@@progress` (the weighted bar) and, beside it, `@@counts programs|predicted|noted <done> <total>`
(shader programs finished, the predicted pipelines built, the noted ones built) and `@@phase <words>` (a phase with no total yet),
which build-driver's shaders.rs reads (gpu/vk/vk_progress.h PrepareCountsLine, gpu/vk/vk_main.cpp started_up). The programs' count is
prepare_run's own (a program is done when its third translation is), not the bar's work, which counts a compute program's driver
compiles at the cost of fifteen graphics programs.

Checks, with vk_progress.h compiled on its own:
- a count is said when its part changes, when it is complete, and otherwise at most every 0.25 s and only if it moved
- the line is `@@counts <part> <done> <total>`, the count never past its total
And in the source: prepare_run publishes its real count, and --prepare-shaders says the counts of each part and a phase for each
step without a total. No game or GPU.

python -I -B tests/test_prepare_counts.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include "vk_progress.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace mkwvk;
int main() {
    PrepareCountsLine c;
    CHECK(!c.due(0, 0, 0, 0.0));                         // (no total: nothing to count yet)
    CHECK(c.due(0, 0, 65000, 0.0));                      // (the first of a part)
    CHECK(!c.due(0, 100, 65000, 0.1));                   // (moved, but not for 0.25 s)
    CHECK(!c.due(0, 0, 65000, 0.5));                     // (0.25 s on, but it has not moved from what was said)
    CHECK(c.due(0, 5000, 65000, 0.5));                   // (moved and 0.25 s on)
    CHECK(!c.due(0, 5000, 65000, 5.0));                  // (not moved)
    CHECK(c.due(0, 65000, 65000, 5.1));                  // (complete: at once)
    CHECK(!c.due(0, 65000, 65000, 6.0));                 // (and once)
    CHECK(c.due(1, 0, 40000, 6.0));                      // (the next part: at once)
    CHECK(c.due(1, 99999, 40000, 6.1) && c.done == 40000);   // (never past its total)
    char line[96];
    prepare_counts_text(line, sizeof line, 0, 5000, 65000);
    CHECK(!std::strcmp(line, "@@counts programs 5000 65000"));
    prepare_counts_text(line, sizeof line, 1, 3, 40);
    CHECK(!std::strcmp(line, "@@counts predicted 3 40"));
    prepare_counts_text(line, sizeof line, 2, 40, 40);
    CHECK(!std::strcmp(line, "@@counts noted 40 40"));
    std::printf("PASS\n");
}
'''


def check_source():
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    run = block(draw, "bool prepare_run(void (*progress)(size_t done, size_t total), bool background, bool refresh_states) {")
    for need, why in (("prepare_programs_done().done.store(std::min(done.load() / 3, programs))",
                       "prepare_run does not publish the programs it has finished"),
                      ("prepare_programs_done().done.store(programs)", "prepare_run does not publish the last count")):
        if need not in run:
            raise SystemExit("FAIL: " + why)
    main = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    only = between(block(main, "bool started_up() {"), "if (prepare_only()) {", "if (FILE* f = fopen(skipped_path()")
    for need, why in (("say_counts(done, total, false);", "the progress callback does not say the counts"),
                      ("say_counts(0, 0, true);", "the last count of the programs is not said"),
                      ('say_phase("Reading the game\'s shaders");', "no phase before the programs' total is known"),
                      ('say_phase("Reading the pipeline notes");', "no phase while the pipeline notes are read"),
                      ('say_phase("Loading the shader cache");', "no phase while the shader cache is loaded"),
                      ('say_phase("Saving the pipeline cache");', "no phase while the pipeline cache is saved"),
                      ("prepare_counts_text(line, sizeof line, part, counts.done, counts.total)", "the counts line is not made by its helper")):
        if need not in only:
            raise SystemExit("FAIL: " + why)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="prepare-counts-") as tmp:
        cpp, exe = Path(tmp) / "counts.cpp", Path(tmp) / "counts.exe"
        cpp.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu/vk"), str(cpp), "-o", str(exe)],
                       check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: the preparation's counts:\n" + r.stdout + r.stderr)
    print("PASS: the shader preparation says its real counts and its phases to the builder")


if __name__ == "__main__":
    main()
