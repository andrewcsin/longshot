"""The states of what the game's programs need loaded (gpu/vk/program_life.h, used by gpu/vk/vk_programs.cpp): a load is queued
once when the game first makes a program of prepared stages and never for stages nothing was prepared for (a create never
translates); a first draw waits only for a load under way; a unit is let go by count only, when the game has freed every program
of it and it was drawn, the longest freed first; the next create loads it again. And the census of the table: what the loads hold,
how much of it the game freed, how much the release rule would pick, how long ago and how often it was made again (the unit
test), and that vk_programs.cpp feeds it and only logs it: no release is called there. Compile and run the rule. No game or GPU
is needed.
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def check_census_source():
    """The census's wiring in vk_programs.cpp: what feeds the table, what reads it, and that nothing releases"""
    src = (ROOT / "gpu/vk/vk_programs.cpp").read_text(encoding="utf-8")
    if "release_candidates(" in src or ".released(" in src:
        raise SystemExit("vk_programs.cpp must not release a unit: the census only logs (a release waits for the budget's arbiter)")
    work = block(src, "void load_work(LoadJob& job) {")
    if work.count("job.pipes") != 3 or "job.bytes = bytes;" not in work:
        raise SystemExit("load_work must count the pipelines it makes ahead (graphics kept ready, compute by identifier, compute "
                         "from the caches: job.pipes, three places) and the bytes it read (job.bytes)")
    held = "table.loaded(job.unit, any, program_life::Held{(uint64_t)job.made.size(), job.pipes, (uint64_t)job.bytes});"
    if held not in block(src, "void load_done(LoadJob& job) {"):
        raise SystemExit("load_done must give the table what the job made and read")
    if block(src, "void load_at_create(const nvn_prog& prog, const CreatedProgram& made) {").count("game_presents.load(") != 2:
        raise SystemExit("both create calls of load_at_create must tell the table the game's presents (the census's ages)")
    if "table.free(p->serial, game_presents.load(std::memory_order_relaxed))" not in block(src, "void programs_freed(const nvn_prog* p) {"):
        raise SystemExit("programs_freed must tell the table the game's presents at the free call")
    if "table.use(" not in block(src, "void ProgramUse::end() {"):
        raise SystemExit("a program's first draw or dispatch must reach the table's use(): nothing else ever marks a unit as drawn")
    census = block(src, "void programs_census_log(const char* when) {")
    if "table.stock(0, game_presents.load(" not in census or "program_life::stock_lines(when, stock, programs_life_flag, lists)" not in census:
        raise SystemExit("the census must log the table's stock, with whether first draws are noted")
    if "std::try_to_lock" not in census:
        raise SystemExit("the census must not wait for the programs' lock: a pick or a translation may hold it")
    gate = census.find("if (programs_life_on()) {")
    if gate < 0 or gate > census.find("std::try_to_lock") or gate > census.find("table.stock(0, ") or gate > census.find("program_life::stock_lines("):
        raise SystemExit("the shader stock lines (the walk of the programs' map under shader_mu, the table's stock) must run only "
                         "with RX_VK_LOG_PROGRAM_LIFE=1: they are not paid by every start every 600 presents")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="program-life-") as tmp:
        exe = Path(tmp) / "program-life"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                        str(ROOT / "tests/program_life_test.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    check_census_source()


if __name__ == "__main__":
    main()
