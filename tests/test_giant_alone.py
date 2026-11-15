"""Heavy compiles run alone, and behind the game the first giant compile starts whatever memory is available unless the pressure is
critical (gpu/vk/precompile_handoff.h heavy_compile, Giants' run alone, memory_lets_first_giant; vk_progcache.cpp
note_local_weight; vk_draw.cpp precompile_run; reports/2026-11-15-giant-compile-2.md).

Run 31's three giant mesh fallbacks (a 9.1-9.3 KB local memory array behind about 8,000 access chains) ended four of Metal's
compiler service instances in a row when three of them shared one: the hardened service keeps every compile of one instance in two
pointer ranges of about 8 GiB together. Each was made alone, or two to an instance, in runs 18, 21, 26 and 31. Run 32 held all
1,302 giants for its whole run: its memory gate asked for 16384 MB available, which a loaded game never leaves. It runs:
- tests/giant_alone_test.cpp against the real header: the measure and its defaults on the modules runs 23-31 noted; a heavy one
  claimed while others run waits, nothing new is taken, it runs alone, the order goes on after it; it waits for play's giant, play's
  wanted compile, the hold and critical memory; sixteen workers over 400 items build every one once with nothing beside a heavy one;
- the source's wiring: each module of more than 100,000 words weighed where the program cache notes it, whatever RX_VK_LMEM_LOG;
  the precompile's heavy table from RX_VK_HEAVY_WEIGHT and RX_VK_HEAVY_WORDS; behind_worker asking Giants with it and letting each
  run go (run_left) when it ends or stops; the deferral, begin and setup lines; the documentation's row.
No GPU or game. python -I -B tests/test_giant_alone.py [--cxx clang++] [--arch x86_64]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def block(text, marker, start=0):
    """From marker to the end of the braces it opens"""
    at = text.index(marker, start)
    end = text.index("{", at) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[at:end]


def check_source(fails):
    handoff = (VK / "precompile_handoff.h").read_text(encoding="utf-8")
    progcache = (VK / "vk_progcache.cpp").read_text(encoding="utf-8")
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    docs = (ROOT / "docs" / "development.md").read_text(encoding="utf-8")
    try:
        lets = block(handoff, "    bool memory_lets(bool limit) {")
        note = block(progcache, "static void note_local_weight(")
        behind = block(draw, "    const auto behind_worker = [pre, total, tag_of, behind_done] {")
    except ValueError as e:
        fails.append("a function not found (%s)" % e)
        return
    if "!memory_lets_giant_start(m, room_mb_) && !memory_lets_first_giant(m, running_)" not in lets:
        fails.append("Giants::memory_lets: the first giant is not let start whatever is available")
    # (weighed whatever RX_VK_LMEM_LOG, giant modules only)
    if "if (k >= p.stages.size() || spirv.size() <= 100000) return;" not in note or \
            "p.stages[k].local_weight = private_memory::local_weight(w.largest_chains, w.largest);" not in note or \
            "private_memory::on()" in note:
        fails.append("note_local_weight: a giant module's local_weight is not noted whatever RX_VK_LMEM_LOG")
    # (macOS only: off it nothing is scanned, as Windows and Linux had it)
    if "#if defined(__APPLE__)\n    if (k >= p.stages.size() || spirv.size() <= 100000) return;" not in note or "#else" not in note:
        fails.append("note_local_weight: a module weighed off macOS, where nothing reads its weight")
    # (beside each of the three places that note a stage's private memory, the stage's weight)
    for site in ("note_private_memory(p, k, spirv[k]);   // (RX_VK_LMEM_LOG)\n            note_local_weight(p, k, spirv[k]);",
                 "note_private_memory(*p, (size_t)k, spirv);   // (RX_VK_LMEM_LOG)\n            note_local_weight(*p, (size_t)k, spirv);",
                 "note_private_memory(p, 0, spirv);   // (RX_VK_LMEM_LOG)\n    note_local_weight(p, 0, spirv);"):
        if site not in progcache:
            fails.append("vk_progcache.cpp: a stage noted without its weight: " + site.split("\n")[0])
    for needle in ('precompile_handoff::heavy_weight(getenv("RX_VK_HEAVY_WEIGHT"))',
                   'precompile_handoff::heavy_words(getenv("RX_VK_HEAVY_WORDS"))',
                   "pre->heavy[item] = precompile_handoff::heavy_compile(pre->weight[item], t.words, heavy_weight, heavy_words);",
                   "for (const Stage& st : p->stages) w = std::max(w, st.local_weight);",
                   "heavy compiles, each run alone: it starts once no other compile of the precompile is in flight"):
        if needle not in draw:
            fails.append("precompile_run lacks: " + needle)
    for needle in ("[pre](size_t at) { return pre->heavy[pre->order[at]] != 0; }, deferred, &i, &n, &giant, &alone);",
                   "if (in_run) pre->giants->run_left(alone), in_run = alone = false;",
                   "if (in_run) pre->giants->run_left(alone);\n                return leave();",
                   "run_end = i + n, in_run = true;", '"compile begins alone, nothing else of the precompile in flight',
                   '"compile runs alone, once no other compile of the precompile is in flight'):
        if needle not in behind:
            fails.append("behind_worker lacks: " + needle)
    # (the run left before a worker past the share stops: else a heavy one would wait for it for ever)
    if behind.find("if (in_run) pre->giants->run_left(alone), in_run = alone = false;") > behind.find("if (!pre->behind->go_on()) return;"):
        fails.append("behind_worker: a worker past the share stops before its run is left")
    if "`RX_VK_HEAVY_WEIGHT=<n>`, `RX_VK_HEAVY_WORDS=<words>`" not in docs:
        fails.append("docs/development.md: no row for RX_VK_HEAVY_WEIGHT and RX_VK_HEAVY_WORDS")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--arch", help="build for this architecture and run under arch(1): x86_64 runs under Rosetta")
    a = p.parse_args()
    fails = []
    check_source(fails)
    arch = ["-arch", a.arch] if a.arch else []
    run = ["/usr/bin/arch", "-" + a.arch] if a.arch else []
    with tempfile.TemporaryDirectory(prefix="giant-alone-") as tmp:
        exe = Path(tmp) / "giant_alone"
        built = subprocess.run([a.cxx, *arch, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", "-I" + str(VK),
                                str(ROOT / "tests/giant_alone_test.cpp"), "-o", str(exe)], capture_output=True, text=True)
        if built.returncode:
            fails.append("the giant alone fixture did not build:\n" + (built.stdout + built.stderr)[-3000:])
        else:
            ran = subprocess.run([*run, str(exe)], capture_output=True, text=True, timeout=180)
            print(ran.stdout.strip())
            if ran.returncode:
                fails.append("the giant alone fixture failed:\n" + (ran.stdout + ran.stderr)[-3000:])
    if fails:
        raise SystemExit("FAIL:\n" + "\n".join(fails))
    print("PASS: heavy compiles run alone, with nothing else of the precompile in flight, none dropped; the first giant behind the "
          "game starts unless the memory pressure is critical")


if __name__ == "__main__":
    main()
