"""The load a create call queues and the first draw that needs it (gpu/vk/vk_programs.cpp, RX_VK_LOAD=create): LoadJob, load_done,
load_publish and programs_load_wait, cut from the source and run on stand-ins. A first use before any worker began the job runs it
itself, one that comes while a worker runs it waits; either way what the job read is in the programs' lists exactly once when the
wait returns, so the pick finds it and translates nothing; a job that read nothing leaves the first-use path. And the source: a
program cache load asks for a queued load first, and a job only ever publishes finished programs. And the job no draw ever asks
for (RX_VK_LOAD_RETIRE): when the game frees the last program of its unit, the replay's part of that call publishes it if it is
done, as a pick would, and it leaves the lists a pick looks in; one not done stays for a pick or the next free call. No game or
GPU is needed.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


sys.path.insert(0, str(ROOT / "tests"))
from srccut import block
import srccut


def default_cxx():
    """The C++ compiler with no --cxx: CXX, then the configured llvm-mingw (LONGSHOT_MINGW), then clang++, g++ or c++"""
    if os.environ.get("CXX"):
        return os.environ["CXX"]
    mingw = os.environ.get("LONGSHOT_MINGW")
    for name in ("clang++.exe", "clang++"):
        if mingw and os.path.isfile(os.path.join(mingw, "bin", name)):
            return os.path.join(mingw, "bin", name)
    return next(filter(None, map(shutil.which, ("clang++", "g++", "c++"))), "c++")


SWITCH_MAIN = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "gpu/vk/compat/longshot_env.h"
static void logf(const char*, ...) {}
@STUBS@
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
KILL_ON = ((None, 1), ("0", 0), ("1", 1), ("2", 1), ("off", 0))      # (unset: on; 0 or off: off; any other value: on)
ATTEMPT_OFF = ((None, 0), ("0", 0), ("1", 1), ("2", 1), ("off", 0))   # (unset: off)


def check_switch_read(cxx, source, marker, call, name, cases, stubs=""):
    """The switch as the source reads it (cut with srccut), each case in a fresh process with the variable unset or set in
    the child's environment, twice (a repeat); the variable flipped after the first read must not change the answer"""
    root = Path(__file__).resolve().parents[1]
    fn = srccut.block((root / source).read_text(encoding="utf-8"), marker)
    with tempfile.TemporaryDirectory(prefix="switch-") as tmp:
        cpp, exe = Path(tmp) / "switch.cpp", Path(tmp) / "switch.exe"
        cpp.write_text(SWITCH_MAIN.replace("@STUBS@", stubs).replace("@FN@", fn).replace("@CALL@", call), encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-I", str(root), str(cpp), "-o", str(exe)], check=True)
        for value, want in cases:
            env = {k: v for k, v in os.environ.items() if k.upper() != name}
            if value is not None:
                env[name] = value
            for _ in range(2):
                out = subprocess.run([str(exe), name, "0" if want else "1"], env=env, capture_output=True, text=True,
                                     check=True).stdout.split()
                if out != [str(want), str(want)]:
                    raise SystemExit("%s=%r: read %s, want %d at both reads (fresh process, read once)" % (name, value, out, want))
    print("PASS: %s read once: %s" % (name, ", ".join("unset" if v is None else v for v, _ in cases)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=None)
    args = parser.parse_args()
    args.cxx = args.cxx or default_cxx()
    check_switch_read(args.cxx, "gpu/vk/vk_programs.cpp", "bool load_retire_on() {", "load_retire_on()", "RX_VK_LOAD_RETIRE", KILL_ON)
    src = (ROOT / "gpu/vk/vk_programs.cpp").read_text(encoding="utf-8")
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
    # (the job nobody asks for: the game's free call only notes the unit, under no lock a pick holds; the replay's part of the
    # call publishes a job that is done and no other, under shader_mu, which it takes only when a unit was noted)
    retire = block(src, "void programs_retire_freed() {")
    if "life_mu" in retire or "std::lock_guard sk(shader_mu);" not in retire or \
            retire.index("if (!retire_pending.load(std::memory_order_acquire)) return;") > retire.index("std::lock_guard sk(shader_mu);"):
        raise SystemExit("programs_retire_freed does not publish under the picks' lock, takes it for every free call, or takes the programs' life's")
    if "load_publish(job);" not in retire or \
            retire.index("if (job->state.load(std::memory_order_acquire) != 2) {") > retire.index("load_publish(job);"):
        raise SystemExit("a job still queued or running could be published at its programs' free call")
    freed = block(src, "void programs_freed(const nvn_prog* p) {")
    if "shader_mu" in freed or "jobs_mu" in freed or "load_publish" in freed:
        raise SystemExit("the game's free call takes a lock a pick holds: it only notes the unit left with no program")
    if "if (unit && load_retire_on())" not in freed or "u && !u->live" not in freed or \
            freed.index("table.unit_of(p->serial)") > freed.index("table.free(p->serial)"):
        raise SystemExit("a unit is noted for retirement while the game still has a program of its stages, or whatever RX_VK_LOAD_RETIRE says")
    if 'env_on_or("RX_VK_LOAD_RETIRE", 1)' not in block(src, "bool load_retire_on() {"):
        raise SystemExit("RX_VK_LOAD_RETIRE is not on by default with 0 for the jobs left as before")
    released = block((ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8"), "void do_program_released(const nvn_prog* p) {")
    if "programs_retire_freed();" not in released or \
            released.index("program_released(p);") > released.index("programs_retire_freed();"):
        raise SystemExit("the replay's part of a free call does not retire the freed programs' jobs after the program goes")
    retire_at = src.index("std::mutex retire_mu;")
    types = block(src, "struct LoadJob {") + ";\n" + src[src.index("std::mutex jobs_mu;"):src.index("bool workers_started")] + \
        src[retire_at:src.index("} // namespace", retire_at)]
    functions = "\n".join(block(src, m) for m in ("void load_done(LoadJob& job) {", "void load_publish(const std::shared_ptr<LoadJob>& job) {",
                                                  "void programs_load_wait(uint64_t key) {", "void programs_retire_freed() {"))
    with tempfile.TemporaryDirectory(prefix="program-load-wait-") as tmp:
        tmp = Path(tmp)
        (tmp / "load_types.inc").write_text(types, encoding="utf-8")
        (tmp / "load_functions.inc").write_text(functions, encoding="utf-8")
        notes_loop = block(work, "for (const NoteAt& n : notes->second) {")
        (tmp / "load_graphics_notes.inc").write_text(notes_loop, encoding="utf-8")
        exe = tmp / "program-load-wait"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-pthread", "-I" + str(tmp),
                        str(ROOT / "tests/program_load_wait_test.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=60)


if __name__ == "__main__":
    main()
