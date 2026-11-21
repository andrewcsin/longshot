"""The load a create call queues and the first draw that needs it (gpu/vk/vk_programs.cpp, RX_VK_LOAD=create): LoadJob, load_done,
load_publish and programs_load_wait, cut from the source and run on stand-ins. A first use before any worker began the job runs it
itself, one that comes while a worker runs it waits; either way what the job read is in the programs' lists exactly once when the
wait returns, so the pick finds it and translates nothing; a job that read nothing leaves the first-use path. And the source: a
program cache load asks for a queued load first, and a job only ever publishes finished programs. And the job no draw ever asks
for (RX_VK_LOAD_RETIRE, on unless 0): the free call of the last program of its unit notes the job (none for a unit whose
job a pick published, or that had none), and only the replay's part of that same call (its serial) publishes it, as a pick
would; one not done then is kept, every one of a burst, and published once it is done at the next present or release, with
no other free. The release does not wait for the job's own lock. The fixture runs with the switch set and unset (nothing noted,
kept or indexed by unit). No game or GPU is needed.
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


sys.path.insert(0, str(ROOT / "tests"))
from compiler_command import compiler_command, parse_compiler  # noqa: E402
from srccut import block  # noqa: E402


def default_cxx():
    """The C++ compiler with no --cxx, as run_all.py finds it for the suite: CXX (a command, flags allowed), then clang++, g++
    or c++ on PATH"""
    return compiler_command("CXX", "clang++", "g++", "c++")


SWITCH_MAIN = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "gpu/vk/compat/longshot_env.h"
static void logf(const char*, ...) {}
@FN@
int main(int, char** argv) {
    const long long first = (long long)(@CALL@);
#ifdef _WIN32
    _putenv_s(argv[1], argv[2]);
#else
    setenv(argv[1], argv[2], 1);
#endif
    const long long again = (long long)(@CALL@);   // (read once: the variable changed after the first read changes nothing)
    std::printf("%lld %lld\n", first, again);
    return 0;
}
"""
# (unset: on; empty, 0, off, false, no: off; 1, on and any other value (2): on)
KILL_ON = ((None, 1), ("", 0), ("0", 0), ("off", 0), ("false", 0), ("no", 0), ("1", 1), ("on", 1), ("2", 1))


def check_switch_read(cxx, source, marker, call, name, cases):
    """The switch as the source reads it (cut with srccut), each case in a fresh process with the variable unset or set in
    the child's environment, twice (a repeat); the variable flipped after the first read must not change the answer"""
    root = Path(__file__).resolve().parents[1]
    fn = block((root / source).read_text(encoding="utf-8"), marker)
    with tempfile.TemporaryDirectory(prefix="switch-") as tmp:
        cpp, exe = Path(tmp) / "switch.cpp", Path(tmp) / "switch.exe"
        cpp.write_text(SWITCH_MAIN.replace("@FN@", fn).replace("@CALL@", call), encoding="utf-8")
        subprocess.run([*cxx, "-std=c++20", "-I", str(root), str(cpp), "-o", str(exe)], check=True)
        for value, want in cases:
            env = {k: v for k, v in os.environ.items() if k.upper() != name}
            if value is not None:
                env[name] = value
            for _ in range(2):
                out = subprocess.run([str(exe), name, "0" if want else "1"], env=env, capture_output=True, text=True,
                                     check=True).stdout.split()
                if out != [str(want), str(want)]:
                    raise SystemExit("%s=%r: read %s, want %d at both reads (fresh process, read once)" % (name, value, out, want))
    print("PASS: %s read once: %s" % (name, ", ".join("unset" if v is None else repr(v) for v, _ in cases)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=None)
    args = parser.parse_args()
    cxx = parse_compiler(args.cxx) if args.cxx else default_cxx()
    if not cxx or not cxx[0]:
        raise SystemExit("no C++ compiler: give --cxx, set CXX or put clang++, g++ or c++ on PATH")
    failed = []   # (every part runs, and each failure is named)

    def part(name, run):
        try:
            run()
        except (SystemExit, subprocess.CalledProcessError, subprocess.TimeoutExpired) as e:
            print("FAIL %s: %s" % (name, e), file=sys.stderr)
            failed.append(name)

    part("switch", lambda: check_switch_read(cxx, "gpu/vk/vk_programs.cpp", "bool load_retire_on() {", "load_retire_on()",
                                             "RX_VK_LOAD_RETIRE", KILL_ON))
    src = (ROOT / "gpu/vk/vk_programs.cpp").read_text(encoding="utf-8")

    def source():
        cache = (ROOT / "gpu/vk/vk_progcache.cpp").read_text(encoding="utf-8")
        load = block(cache, "void program_cache_load(uint64_t key, std::vector<std::unique_ptr<Program>>& variants, bool keep) {")
        if "if (!keep) programs_load_wait(key);" not in load or load.index("programs_load_wait(key)") > load.index("disk_records.find(key)"):
            raise SystemExit("program_cache_load does not ask for a load queued at the program's create call before it looks for records")
        work = block(src, "void load_work(LoadJob& job) {")
        for bad in ("translate", "seed_", "shader_mu", "programs["):
            if bad in work:
                raise SystemExit("load_work must only read prepared data, with no lock a draw holds: found `%s`" % bad)
        worker = block(src, "void load_worker(int index) {")
        if "shader_mu" in worker or "load_publish" in worker or "shader_mu" in block(src, "void load_done(LoadJob& job) {"):
            raise SystemExit("a load worker takes the picks' lock: a pick could wait for it behind a low-priority thread")
        if "p->ready" in work or "ready.store(false" in src:
            raise SystemExit("a load job must publish only finished programs: a draw uses a program it waited for as it is")
        # (the game's free call only notes the job, under no lock a pick holds while it translates; the publishing is the replay's)
        freed = block(src, "void programs_freed(const nvn_prog* p) {")
        if "shader_mu" in freed or "load_publish" in freed:
            raise SystemExit("the game's free call takes the picks' lock or publishes: it only notes the job of a unit left with no program")
        if "load_queue(unit, made.compute, std::move(keys));" not in block(src, "void load_at_create(const nvn_prog& prog, const CreatedProgram& made) {"):
            raise SystemExit("load_at_create no longer queues its job with load_queue (the fixture queues with it)")
        released = block((ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8"), "void do_program_released(const nvn_prog* p) {")
        if "programs_retire_freed(p->serial);" not in released or \
                released.index("program_released(p);") > released.index("programs_retire_freed(p->serial);"):
            raise SystemExit("the replay's part of a free call does not retire its own call's job after the program goes")
        print("PASS: the source's loads, picks and free calls keep their locks apart")

    part("source", source)

    def fixture():
        types = block(src, "struct LoadJob {") + ";\n" + src[src.index("std::mutex jobs_mu;"):src.index("bool workers_started")]
        retire_at = src.index("std::mutex retire_mu;")
        functions = "\n".join([block(src, m) for m in ("void load_done(LoadJob& job) {",
                                                        "void load_publish(const std::shared_ptr<LoadJob>& job) {",
                                                        "void programs_load_wait(uint64_t key) {",
                                                        "void load_queue(uint64_t unit, bool compute, std::vector<uint64_t> keys) {")]
                              + [src[retire_at:src.index("} // namespace", retire_at)]]
                              + [block(src, m) for m in ("void programs_freed(const nvn_prog* p) {",
                                                         "void programs_retire_freed(uint64_t serial) {",
                                                         "void programs_retire_ready() {")])
        work = block(src, "void load_work(LoadJob& job) {")
        with tempfile.TemporaryDirectory(prefix="program-load-wait-") as tmp:
            tmp = Path(tmp)
            (tmp / "load_types.inc").write_text(types, encoding="utf-8")
            (tmp / "load_functions.inc").write_text(functions, encoding="utf-8")
            (tmp / "load_graphics_notes.inc").write_text(block(work, "for (const NoteAt& n : notes->second) {"), encoding="utf-8")
            exe = tmp / "program-load-wait"
            subprocess.run([*cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-pthread", "-I" + str(tmp),
                            str(ROOT / "tests/program_load_wait_test.cpp"), "-o", str(exe)], check=True)
            for value in ("1", None, "0"):   # (1 and unset: on; 0: off)
                env = {k: v for k, v in os.environ.items() if k.upper() != "RX_VK_LOAD_RETIRE"}
                if value is not None:
                    env["RX_VK_LOAD_RETIRE"] = value
                subprocess.run([str(exe)], env=env, check=True, timeout=60)

    part("fixture", fixture)
    if failed:
        raise SystemExit("FAIL: " + ", ".join(failed))
    print("PASS")


if __name__ == "__main__":
    main()
