"""A compute program's c0 layout kept by each thread between the words it reads (RX_VK_CS_LAYOUT_FAST, gpu/vk/vk_bank.cpp).

cs_layout gives the five numbers of a compute program's control section (its uniform, storage, texture and image slots and
its push constants) for every word of c0 read from the bank. It took a mutex and a map lookup at every word; with
RX_VK_CS_LAYOUT_FAST on (the default; =0: the lock at every word) each thread keeps the last layout it was given, good while
the map it came from has not been emptied (cs_layout_epoch). CsLayout, cs_layout_of, cs_layout_fast, cs_layout_epoch and
cs_layout are cut from vk_bank.cpp, cs_layout's std::mutex swapped for one that counts its locks, and run over a fake
guest memory with the switch =1, =0 and unset:

- programs taken in turn get their own layouts, each call taking the lock (a thread keeps one);
- the same program again and again takes the lock no more when the switch is on or unset, once a call when it is =0;
- a layout is read from guest memory once;
- another thread's first call takes the lock (it has kept nothing), its next ones none when on;
- after another thread emptied the map and the program's control section changed, the next call takes the lock once and
  reads the new layout, and the ones after it take none again when on.

The switch's reader, cut from the source, runs in fresh processes for each value its rule names (unset, 0, off, false, no,
OFF, a blank value, 1, on, another word), twice each, and is read once: the variable set to the other answer after the first
read (the change checked through getenv) leaves the first answer.

python -I -B tests/test_cs_layout_fast.py [--cxx clang++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))   # (tests/srccut.py: python -I leaves this folder off the path)
sys.path.insert(0, str(ROOT / "third_party" / "a64-kit" / "tools"))
from srccut import between, block, find  # noqa: E402
import toolchain  # noqa: E402

PRELUDE = r'''#include "longshot_env.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
namespace fx {
bool env_on(const char*) { return false; }
void logf(const char*, ...) {}
struct Sd { uint64_t data = 0, control = 0; };
struct Prog { uint64_t serial = 0; uint32_t nstage = 0; Sd sd[6]; };
struct NvnState { Prog prog; uint32_t cs_push_n = 0; };
// guest memory: a control section a program, 0x100 bytes each, from 0x10000
uint8_t mem[0x10000];
std::atomic<int> reads{0};
int read_mem(uint64_t a, void* d, uint64_t n) {
    reads++;
    if (a < 0x10000 || a + n > 0x10000 + sizeof mem) return 0;
    std::memcpy(d, mem + (a - 0x10000), n);
    return 1;
}
struct Host { int (*gpu_read)(uint64_t, void*, uint64_t); } host_object{read_mem};
Host* host = &host_object;
thread_local const uint8_t* seed_cs_control = nullptr;
std::atomic<int> locks{0};
struct CountingMutex {   // (put in for cs_layout's std::mutex: each lock counted)
    std::mutex m;
    void lock() { locks++; m.lock(); }
    void unlock() { m.unlock(); }
};
'''

MAIN = r'''
uint64_t control_of(int k) { return 0x10000 + (uint64_t)k * 0x100; }
void write_control(int k, uint8_t ubo, uint8_t ssbo, uint8_t tex, uint8_t img, uint8_t push_words) {
    uint8_t* c = mem + (control_of(k) - 0x10000);
    const uint32_t magic = 0x98761234;
    const uint16_t stage = 5;
    std::memcpy(c, &magic, 4);
    std::memcpy(c + 0x56, &stage, 2);
    c[0xb1] = ubo, c[0xb2] = ssbo, c[0xb3] = tex, c[0xb6] = img, c[0xa9] = push_words;
}
NvnState program(uint64_t serial, int k) {
    NvnState s;
    s.prog.serial = serial;
    s.prog.nstage = 1;
    s.prog.sd[0].control = control_of(k);
    return s;
}
} // namespace fx
int main(int argc, char** argv) {
    using namespace fx;
    CHECK(argc == 2);
    const bool fast = argv[1][0] == '1';   // (what the run's RX_VK_CS_LAYOUT_FAST is to give)
    CHECK(cs_layout_fast() == fast);
    write_control(1, 1, 2, 3, 4, 5);
    write_control(2, 6, 7, 8, 9, 10);
    const NvnState a = program(1, 1), b = program(2, 2);
    int at = locks.load();
    for (int round = 0; round < 3; round++) {   // (two programs in turn: each its own, never the other's kept one)
        const CsLayout la = cs_layout(a), lb = cs_layout(b);
        CHECK(la.ubo == 1 && la.ssbo == 2 && la.tex == 3 && la.img == 4 && la.push == 32);
        CHECK(lb.ubo == 6 && lb.ssbo == 7 && lb.tex == 8 && lb.img == 9 && lb.push == 48);
    }
    CHECK(locks.load() - at == 6);   // (a thread keeps one: every call of the two in turn takes the lock)
    CHECK(cs_layout(a).ubo == 1);
    const int read_before = reads.load();
    at = locks.load();
    for (int i = 0; i < 100; i++) CHECK(cs_layout(a).ubo == 1);
    CHECK(locks.load() - at == (fast ? 0 : 100));   // (kept: no lock; off: the lock at every call, as before)
    CHECK(reads.load() == read_before);             // (a layout read once: from the map or the thread's own)
    ::std::thread([&] {   // (another thread: nothing of the first one's is seen)
        int at2 = locks.load();
        CHECK(cs_layout(a).tex == 3);
        CHECK(locks.load() - at2 == 1);
        at2 = locks.load();
        for (int i = 0; i < 10; i++) CHECK(cs_layout(a).tex == 3);
        CHECK(locks.load() - at2 == (fast ? 0 : 10));
    }).join();
    // Another thread empties the map (more than 4096 programs) while this one keeps a's layout; then a's control section
    // says another layout: what this thread kept is not given again, the new one is read, and kept again
    ::std::thread([] {
        for (uint64_t serial = 1000; serial < 1000 + 4200; serial++) {
            NvnState s;
            s.prog.serial = serial;   // (no stages: an empty layout, nothing read)
            CHECK(cs_layout(s).ubo == 0);
        }
    }).join();
    write_control(1, 11, 12, 13, 14, 15);
    at = locks.load();
    const CsLayout again = cs_layout(a);
    CHECK(again.ubo == 11 && again.ssbo == 12 && again.tex == 13 && again.img == 14 && again.push == 64);
    CHECK(locks.load() - at == 1);   // (a miss after the map was emptied: the lock once)
    at = locks.load();
    for (int i = 0; i < 100; i++) CHECK(cs_layout(a).ubo == 11);
    CHECK(locks.load() - at == (fast ? 0 : 100));   // (and kept again)
    CHECK(cs_layout(b).ubo == 6);
    ::std::printf("PASS: c0 layouts by program, read once, read again after the map was emptied; %s\n",
                  fast ? "kept: the lock only for a program the thread did not keep" : "the lock at every call");
}
'''


# (the switch: its reader cut from the source and run in fresh processes, each case twice, the variable set as the case says
# (unset: taken out of the child's environment); then set to the other answer after the first read, the change checked
# through getenv: read once, the first answer stands, logged once)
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
    const int set = _putenv_s("@NAME@", argv[1]);
#else
    const int set = setenv("@NAME@", argv[1], 1);
#endif
    const char* now = std::getenv("@NAME@");
    if (set != 0 || !now || std::strcmp(now, argv[1]) != 0) {
        std::printf("FAIL: @NAME@ was not set to %s after the first read (%d, %s)\n", argv[1], set, now ? now : "unset");
        return 3;
    }
    const bool again = t::@FN@();
    std::printf("%d %d %d\n", first, again, t::logs);
    return 0;
}
"""
# (env_on_or's rule, gpu/vk/compat/longshot_env.h: a blank value, and 0, false, off or no in any case with spaces around them
# not counted, are off; any other value is on)
SWITCH_CASES = ((None, None), ("0", 0), ("off", 0), ("false", 0), ("no", 0), ("OFF", 0), (" ", 0), (" 0 ", 0), ("1", 1),
                ("on", 1), ("sometimes", 1))


def check_switch(cxx, flags, source, fn, name, default, logs_off, tmp):
    """Unset gives default; a blank value, 0, off, false and no give off; 1, on and a value no rule names give on; logged
    once (logs_off: also when off)"""
    c, exe = Path(tmp) / "switch.cpp", Path(tmp) / ("switch.exe" if os.name == "nt" else "switch")
    c.write_text(SWITCH_FIXTURE.replace("@READER@", block(source, "bool %s() {" % fn)).replace("@FN@", fn).replace("@NAME@", name),
                 encoding="utf-8")
    subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", *flags, "-I", str(ROOT / "gpu" / "vk" / "compat"),
                    str(c), "-o", str(exe)], check=True, timeout=120)
    clean = {k: v for k, v in os.environ.items() if k.upper() != name}
    for value, want in SWITCH_CASES:
        want = default if want is None else want
        env = clean if value is None else dict(clean, **{name: value})
        for _ in range(2):
            r = subprocess.run([str(exe), "0" if want else "1"], env=env, capture_output=True, text=True, timeout=30)
            if r.returncode:
                raise SystemExit("FAIL: %s %s: exit %d: %s" % (name, "unset" if value is None else "=%r" % value,
                                                                 r.returncode, r.stdout.strip()))
            got, logged = r.stdout.split(), 1 if want or logs_off else 0
            if got != [str(want), str(want), str(logged)]:
                raise SystemExit("FAIL: %s %s: read %s, after a flip %s, logged %s; wanted %d, %d, %d"
                                 % (name, "unset" if value is None else "=%r" % value, *got, want, want, logged))
    print("ok: %s unset is %s; a blank value, 0, off, false and no are off; 1, on and any other value on; read once"
          % (name, "on" if default else "off"))


def compiler(given):
    """The C++ compiler, found the same way for a direct run and the suite's (tests/run_all.py runs this check with no
    --cxx, so a compiler outside PATH does not make it skip): --cxx, else CXX, else the configured llvm-mingw's clang++
    (LONGSHOT_MINGW, which run_all.py sets to the clone's llvm-mingw folder), else clang++, g++ or c++ from PATH"""
    for c in (given, os.environ.get("CXX")):
        if c:
            return shutil.which(c) or c
    if toolchain.mingw(host=True):
        c = toolchain.find("clang++", host=True)
        if os.path.isfile(c):
            return c
    for name in ("clang++", "g++", "c++"):
        if shutil.which(name):
            return shutil.which(name)
    sys.exit("FAIL: no C++ compiler: give --cxx, or set CXX or LONGSHOT_MINGW")


def target_flags(cxx):
    """llvm-mingw's clang (LONGSHOT_MINGW): its target, lld and a static C++ runtime, so the fixtures run without the
    toolchain's DLLs on PATH"""
    if toolchain.mingw(host=True) and "clang" in os.path.basename(cxx).lower():
        return toolchain.native_target(host=True) + toolchain.native_link(host=True)
    return []


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cxx", help="the C++ compiler (else CXX, then LONGSHOT_MINGW's clang++, then clang++, g++ or c++)")
    a = p.parse_args()
    cxx = compiler(a.cxx)
    flags = target_flags(cxx)
    bank = (ROOT / "gpu" / "vk" / "vk_bank.cpp").read_text(encoding="utf-8")
    layout = block(bank, "CsLayout cs_layout(const NvnState& s) {")
    find(layout, "static std::mutex mu;", "vk_bank.cpp cs_layout")   # (the one mutex, its locks counted)
    layout = layout.replace("static std::mutex mu;", "static CountingMutex mu;")
    cut = "\n".join([
        block(bank, "struct CsLayout {") + ";",
        block(bank, "CsLayout cs_layout_of("),
        block(bank, "bool cs_layout_fast() {"),
        between(bank, "std::atomic<uint64_t> cs_layout_epoch", "\n"),
        layout,
    ])
    clean = {k: v for k, v in os.environ.items() if k.upper() != "RX_VK_CS_LAYOUT_FAST"}
    with tempfile.TemporaryDirectory(prefix="cs-layout-fast-") as tmp:
        src = Path(tmp) / "check.cpp"
        exe = Path(tmp) / ("check.exe" if os.name == "nt" else "check")
        src.write_text(PRELUDE + cut + MAIN, encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-O1", *([] if os.name == "nt" else ["-pthread"]), "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-function", "-Wno-unused-parameter", *flags, "-I", str(ROOT / "gpu" / "vk" / "compat"),
                        str(src), "-o", str(exe)], check=True, timeout=120)
        for value, fast in (("1", "1"), ("0", "0"), (None, "1")):   # (unset: on, the switch's default)
            env = clean if value is None else dict(clean, RX_VK_CS_LAYOUT_FAST=value)
            run = subprocess.run([str(exe), fast], capture_output=True, text=True, timeout=30, env=env)
            said = "unset" if value is None else "=" + value
            if run.returncode:
                raise SystemExit("FAIL: RX_VK_CS_LAYOUT_FAST %s: %s" % (said, run.stderr or run.stdout))
            print("RX_VK_CS_LAYOUT_FAST %s: %s" % (said, run.stdout.strip()))
        check_switch(cxx, flags, bank, "cs_layout_fast", "RX_VK_CS_LAYOUT_FAST", 1, True, tmp)


if __name__ == "__main__":
    main()
