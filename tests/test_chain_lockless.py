"""A scene draw learns that the frame's camera is taken without the temporal chain's lock (RX_VK_CHAIN_LOCKLESS,
gpu/vk/vk_temporal.cpp; on by default, 0: under the lock as before).

Every draw into a target of the scene's size asks the Upscaler's mode and takes the chain's lock in temporal_note_scene_draw,
to learn that this frame's camera, of a target at least as large, was taken already. With the switch on that is read first
from two atomics (State::cam_frame, cam_area) that cam_tell writes, under the lock, where the camera is taken (the draw) or let
go (cam_drop, the only place that lets it go).

Cut from vk_temporal.cpp and compiled with a stand-in State: kNoCamera, chain_lockless, cam_tell, cam_drop, the part of
temporal_note_scene_draw before its lock and its test under the lock. Over a sequence of frames, cameras taken, cameras let
go (by the real cam_drop) and draws of every size, a draw returns before the mode and the lock exactly when the test under
the lock would have returned (s.cam.valid, this frame, no larger), never otherwise; off (0) every draw goes on to the mode
and the lock as before, the frame is not read before it and the atomics are never written. With RX_VK_PROF_FINE=1 each
scene draw is counted once, by the way it went (returned by the lockless test, or on to the lock), and the frame log's
"a frame (fine)" line gives both counts a frame (temporal_scene_draw_report, which fine_report calls); unset or 0, nothing
is counted or logged. The source: no write to the camera but the draw that takes it (which tells the atomics at its end)
and cam_drop. tests/test_psychov35_off.py runs Off's real stretch with a camera told to the atomics and checks it is let
go there too. And the switch's reader, in fresh processes.

python -I -B tests/test_chain_lockless.py [--cxx clang++]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

# (no {cxx}: the runner looks for a compiler on PATH alone; compiler() below also takes the configured llvm-mingw)
RUN_ALL_ARGS = []

ROOT = Path(__file__).resolve().parents[1]

PRELUDE = r'''#include "longshot_env.h"
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
namespace fx {
char said[512];   // (the last line logged)
void logf(const char* f, ...) {
    va_list a;
    va_start(a, f);
    std::vsnprintf(said, sizeof said, f, a);
    va_end(a);
}
struct Camera { bool valid = false; uint64_t frame = 0; uint32_t width = 0, height = 0; };
struct State {
    Camera cam;
@ATOMICS@
};
State state;
State& st() { return state; }
uint64_t frame_now = 1;
int frame_reads = 0;
uint64_t texture_frame_no() { return ++frame_reads, frame_now; }
struct Texture { int format = 1; };
int mode_asks = 0;   // (the Upscaler's mode, asked after the atomics: the draw went on to the lock)
bool temporal_scene_format(int) { return ++mode_asks, true; }
bool temporal_wanted() { return true; }
bool temporal_off() { return false; }
bool temporal_fg_inputs() { return false; }
'''

MAIN = r'''
/// The part of temporal_note_scene_draw before its lock: true when the draw went on to it. Counted (RX_VK_PROF_FINE=1, the
/// run says so): the draw once, by the way it went: returned by the lockless test, or on to the lock; else nothing counted
bool counted = false;
bool reaches_lock(uint32_t w, uint32_t h) {
    const int before = mode_asks;
    const int64_t short0 = scene_draws_lockless.load(), lock0 = scene_draws_locked.load();
    frame_reads = 0;
    Texture t;
    const Texture* color0 = &t;
    reached = false;
    note(color0, w, h);
    if (!chain_lockless()) CHECK(frame_reads == 0);   // (off: the frame is read under the lock alone, as before)
    const bool on = reached && mode_asks > before;
    const int64_t shortcut = scene_draws_lockless.load() - short0, locked = scene_draws_locked.load() - lock0;
    if (counted) CHECK(shortcut == (on ? 0 : 1) && locked == (on ? 1 : 0));
    else CHECK(shortcut == 0 && locked == 0);
    return on;
}
} // namespace fx
int main(int argc, char** argv) {
    using namespace fx;
    counted = argc > 1 && argv[1][0] == '1';
    const bool lockless = chain_lockless();
    State& s = state;
    uint32_t seed = 12345;
    auto next = [&](uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; };
    int returned = 0, locked = 0;
    for (int step = 0; step < 20000; step++) {
        switch (next(6)) {
        case 0: frame_now++; break;                                    // (a present: another frame)
        case 1: cam_drop(s); break;                                    // (an upscale took this frame's camera)
        case 2: {                                                      // (a draw took the camera: the largest of the frame)
            s.cam.valid = true, s.cam.frame = frame_now, s.cam.width = 640 + 320 * next(4), s.cam.height = 360 + 180 * next(4);
            cam_tell(s);
            break;
        }
        default: {                                                     // (a draw into a target of the scene's size)
            const uint32_t w = 640 + 320 * next(4), h = 360 + 180 * next(4);
            const bool kept = under_lock(w, h);
            const bool on = reaches_lock(w, h);
            if (!lockless) CHECK(on);                                  // (=0: the mode and the lock at every draw, as before)
            else CHECK(on == !kept);                                   // (returned without the lock exactly when the lock would say so)
            (on ? locked : returned)++;
        }
        }
        if (!lockless) CHECK(s.cam_frame.load() == kNoCamera && s.cam_area.load() == 0);   // (off: never written)
    }
    if (lockless) CHECK(returned > 0 && locked > 0);
    if (counted) CHECK(scene_draws_lockless.load() == returned && scene_draws_locked.load() == locked);
    // (the frame log's line, "a frame (fine)": the counts since the last line, a frame; then nothing since it)
    said[0] = 0;
    temporal_scene_draw_report(10.0);
    char want[160];
    std::snprintf(want, sizeof want, "%.1f returned without the chain's lock (RX_VK_CHAIN_LOCKLESS), %.1f went on to the lock",
                  returned / 10.0, locked / 10.0);
    if (counted) CHECK(std::strstr(said, "vk: a frame (fine): scene draws at the camera's test: ") == said && std::strstr(said, want));
    else CHECK(said[0] == 0);
    said[0] = 0;
    temporal_scene_draw_report(10.0);
    if (counted) CHECK(std::strstr(said, "0.0 returned without the chain's lock (RX_VK_CHAIN_LOCKLESS), 0.0 went on to the lock"));
    std::printf("PASS: %s: %d draws returned without the lock, %d went on to it; counted %lld and %lld\n", lockless ? "on" : "off",
                returned, locked, (long long)scene_draws_lockless.load(), (long long)scene_draws_locked.load());
}
'''


# (the switch: its reader cut from the source and run in fresh processes, each case twice, the variable set as the case says
# (unset: taken out of the child's environment); then set to the other answer after the first read, the setter's result and
# the value read back checked: read once, the first answer stands, logged once)
SWITCH_FIXTURE = r"""#include "longshot_env.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
namespace t {
int logs = 0;
void logf(const char*, ...) { logs++; }
@READER@
}  // namespace t
int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const bool first = t::@FN@();
#ifdef _WIN32
    if (_putenv_s("@NAME@", argv[1]) != 0) return 3;
#else
    if (setenv("@NAME@", argv[1], 1) != 0) return 3;
#endif
    const char* now = std::getenv("@NAME@");
    if (!now || std::strcmp(now, argv[1]) != 0) return 4;
    const bool again = t::@FN@();
    std::printf("%d %d %d\n", first, again, t::logs);
    return 0;
}
"""

SWITCH_CASES = ((None, None), ("0", 0), ("off", 0), ("false", 0), ("no", 0), ("", 0), ("  ", 0), ("1", 1), ("on", 1),
                ("sometimes", 1))


def check_switch(cxx, source, fn, name, default, logs_off, tmp):
    """Unset gives default; 0, off, false, no, empty and spaces give off; 1, on and a value no rule names give on; logged once
    (logs_off: also when off)"""
    c, exe = Path(tmp) / "switch.cpp", Path(tmp) / ("switch.exe" if os.name == "nt" else "switch")
    c.write_text(SWITCH_FIXTURE.replace("@READER@", block(source, "bool %s() {" % fn)).replace("@FN@", fn).replace("@NAME@", name),
                 encoding="utf-8")
    subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk" / "compat"), str(c),
                    "-o", str(exe)], check=True, timeout=120)
    clean = {k: v for k, v in os.environ.items() if k.upper() != name}
    for value, want in SWITCH_CASES:
        want = default if want is None else want
        env = clean if value is None else dict(clean, **{name: value})
        for _ in range(2):
            got = subprocess.run([str(exe), "0" if want else "1"], env=env, capture_output=True, text=True, check=True,
                                 timeout=30).stdout.split()
            logged = 1 if want or logs_off else 0
            if got != [str(want), str(want), str(logged)]:
                raise SystemExit("FAIL: %s %s: read %s, after a flip %s, logged %s; wanted %d, %d, %d"
                                 % (name, "unset" if value is None else "=%r" % value, *got, want, want, logged))
    print("ok: %s unset is %s; 0, off, false, no, empty and spaces are off; 1, on and any other value on; read once"
          % (name, "on" if default else "off"))


def compiler(given):
    """The C++ compiler: --cxx, else CXX, else the configured llvm-mingw's clang++ (LONGSHOT_MINGW), else clang++, g++ or c++
    from the path"""
    for c in (given, os.environ.get("CXX")):
        if c:
            return shutil.which(c) or c
    mingw = os.path.join(os.environ.get("LONGSHOT_MINGW", ""), "bin")
    if os.environ.get("LONGSHOT_MINGW") and os.path.isfile(os.path.join(mingw, "clang++.exe")):
        # (what it builds needs its runtime DLLs (libc++, libunwind): its bin folder on PATH for the programs run here)
        os.environ["PATH"] = mingw + os.pathsep + os.environ.get("PATH", "")
        return os.path.join(mingw, "clang++.exe")
    for name in ("clang++", "g++", "c++"):
        if shutil.which(name):
            return shutil.which(name)
    sys.exit("no C++ compiler: give --cxx or set CXX")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", help="the C++ compiler (else CXX, then llvm-mingw's clang++, then clang++, g++ or c++)")
    a = p.parse_args()
    a.cxx = compiler(a.cxx)
    chain = (ROOT / "gpu" / "vk" / "vk_temporal.cpp").read_text(encoding="utf-8")
    draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    if "temporal_scene_draw_report(frames);" not in block(draw, "void fine_report(double frames) {"):
        raise SystemExit("vk_draw.cpp fine_report: the scene draws' counts are not in the frame log's (fine) lines")
    note = block(chain, "void temporal_note_scene_draw(const Texture*")
    early = between(note, "    State& s = st();", "    std::lock_guard lk(s.mu);")
    if "chain_lockless()" not in early or early.index("chain_lockless()") > early.index("temporal_scene_format("):
        raise SystemExit("temporal_note_scene_draw: the atomics are not read before the Upscaler's mode")
    # (the test under the lock, cut: from the lock to the return it makes)
    lock = "    std::lock_guard lk(s.mu);\n"
    held = between(note, lock, "        return;   // (the largest one of the frame wins)")[len(lock):]
    if "const uint64_t now = texture_frame_no();" not in held:
        raise SystemExit("temporal_note_scene_draw: the frame is not read under the lock")
    if not held.rstrip().splitlines()[-1].lstrip().startswith("if ("):
        raise SystemExit("temporal_note_scene_draw: the test under the lock is no longer one if before its return")
    if not note.rstrip().rstrip("}").rstrip().endswith("cam_tell(s);"):
        raise SystemExit("temporal_note_scene_draw: a camera taken is not told to the atomics")
    # (the camera is written in two places alone: the draw that takes it (through its reference, told at its end) and
    # cam_drop, which tells it; any other write (s.cam = {}, s.cam.valid = false, another reference) would leave the atomics
    # saying a camera this frame no longer has)
    drop = block(chain, "void cam_drop(State& s) {")
    if "cam_tell(s);" not in drop:
        raise SystemExit("cam_drop does not tell the atomics")
    rest = chain.replace(drop, "").replace(note, "")
    for m in re.finditer(r"\b(?:s|st\(\)|state)\.cam\b(?:\.\w+)*\s*(?:=(?!=)|\+=|-=|\+\+|--)|(?<!const )\bCamera\s*[&*]\s*\w+\s*=|"
                         r"[(,=]\s*&\s*(?:s|st\(\)|state)\.cam\b", rest):
        line = rest[:m.start()].count("\n")
        raise SystemExit("vk_temporal.cpp: the camera written outside cam_drop and the draw that takes it: %r"
                         % rest.splitlines()[line].strip())
    if len(re.findall(r"Camera\s*&\s*\w+\s*=\s*s\.cam;", note)) != 1:
        raise SystemExit("temporal_note_scene_draw: the camera is taken through more than its one reference")
    atomics = between(chain, "    std::atomic<uint64_t> cam_frame", "\n")
    cut = "\n".join([
        between(chain, "constexpr uint64_t kNoCamera", "\n"),
        block(chain, "bool chain_lockless() {"),
        block(chain, "void cam_tell(State& s) {"),
        block(chain, "void cam_drop(State& s) {"),
        # (RX_VK_PROF_FINE=1: the scene draws counted by the way they went)
        between(chain, "std::atomic<int64_t> scene_draws_lockless", "\n"),
        block(chain, "bool scene_draw_counts_on() {"),
        block(chain, "void temporal_scene_draw_report(double frames) {"),
        # (the part before the lock, as a function of the draw's target: `reached` set where the lock would be taken)
        "bool reached = false;\nvoid note(const Texture* color0, uint32_t width, uint32_t height) {\n" + early +
        "    reached = true;\n}",
        # (the test under the lock, as the draw has it: true where the draw returns there)
        "bool under_lock(uint32_t width, uint32_t height) {\n    const State& s = state;\n" + held +
        "        return true;\n    return false;\n}",
    ])
    with tempfile.TemporaryDirectory(prefix="chain-lockless-") as tmp:
        src = Path(tmp) / "check.cpp"
        exe = Path(tmp) / ("check.exe" if os.name == "nt" else "check")
        src.write_text(PRELUDE.replace("@ATOMICS@", atomics) + cut + MAIN, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-Wno-unused-parameter", "-I", str(ROOT / "gpu" / "vk" / "compat"), str(src), "-o", str(exe)],
                       check=True, timeout=120)
        clean = {k: v for k, v in os.environ.items() if k.upper() not in ("RX_VK_CHAIN_LOCKLESS", "RX_VK_PROF_FINE")}
        for value, way in ((None, "on"), ("0", "off"), ("1", "on")):
            for fine in (None, "0", "1"):   # (RX_VK_PROF_FINE: the scene draws counted only with it on)
                env = dict(clean)
                if value is not None:
                    env["RX_VK_CHAIN_LOCKLESS"] = value
                if fine is not None:
                    env["RX_VK_PROF_FINE"] = fine
                run = subprocess.run([str(exe), "1" if fine == "1" else "0"], capture_output=True, text=True, timeout=30, env=env)
                case = "RX_VK_CHAIN_LOCKLESS=%s RX_VK_PROF_FINE=%s" % (value, fine)
                if run.returncode or not run.stdout.startswith("PASS: %s:" % way):
                    raise SystemExit("%s: %s" % (case, run.stderr or run.stdout))
                print("%s: %s" % (case, run.stdout.strip()))
        check_switch(a.cxx, chain, "chain_lockless", "RX_VK_CHAIN_LOCKLESS", 1, True, tmp)


if __name__ == "__main__":
    main()
