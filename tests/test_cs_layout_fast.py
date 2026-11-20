"""A compute program's c0 layout kept by each thread between the words it reads (RX_VK_CS_LAYOUT_FAST, gpu/vk/vk_bank.cpp).

cs_layout gives the five numbers of a compute program's control section (its uniform, storage, texture and image slots and
its push constants) for every word of c0 read from the bank. It took a mutex and a map lookup at every word; by default each
thread now keeps the last layout it was given, good while the map it came from has not been emptied (cs_layout_epoch).
CsLayout, cs_layout_of, cs_layout_fast, cs_layout_epoch and cs_layout are cut from vk_bank.cpp and run over a fake guest
memory: programs taken in turn get their own layouts, a layout is read from memory once, and a layout kept by one thread
is not given again after another thread emptied the map (the program's control section changed meanwhile: the new one is
read). The same run with RX_VK_CS_LAYOUT_FAST=0 gives the same answers.

python -I -B tests/test_cs_layout_fast.py [--cxx clang++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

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
int main() {
    using namespace fx;
    write_control(1, 1, 2, 3, 4, 5);
    write_control(2, 6, 7, 8, 9, 10);
    const NvnState a = program(1, 1), b = program(2, 2);
    for (int round = 0; round < 3; round++) {   // (two programs in turn: each its own, never the other's kept one)
        const CsLayout la = cs_layout(a), lb = cs_layout(b);
        CHECK(la.ubo == 1 && la.ssbo == 2 && la.tex == 3 && la.img == 4 && la.push == 32);
        CHECK(lb.ubo == 6 && lb.ssbo == 7 && lb.tex == 8 && lb.img == 9 && lb.push == 48);
    }
    const int read_before = reads.load();
    for (int i = 0; i < 100; i++) CHECK(cs_layout(a).ubo == 1);
    CHECK(reads.load() == read_before);   // (a layout read once: from the map or the thread's own)
    // Another thread empties the map (more than 4096 programs) while this one keeps a's layout; then a's control section
    // says another layout: what this thread kept is not given again, the new one is read
    CHECK(cs_layout(a).tex == 3);
    std::thread other([] {
        for (uint64_t serial = 1000; serial < 1000 + 4200; serial++) {
            NvnState s;
            s.prog.serial = serial;   // (no stages: an empty layout, nothing read)
            CHECK(cs_layout(s).ubo == 0);
        }
    });
    other.join();
    write_control(1, 11, 12, 13, 14, 15);
    const CsLayout again = cs_layout(a);
    CHECK(again.ubo == 11 && again.ssbo == 12 && again.tex == 13 && again.img == 14 && again.push == 64);
    CHECK(cs_layout(b).ubo == 6);
    std::printf("PASS: c0 layouts by program, read once, and read again after the map was emptied\n");
}
'''


# (the switch: its reader cut from the source and run in fresh processes, each case twice, the variable set as the case says
# (unset: taken out of the child's environment); then set to the other answer after the first read: read once, the first
# answer stands, logged once)
SWITCH_FIXTURE = r"""#include "longshot_env.h"
#include <cstdio>
#include <cstdlib>
namespace t {
int logs = 0;
void logf(const char*, ...) { logs++; }
@READER@
}  // namespace t
int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const bool first = t::@FN@();
#ifdef _WIN32
    _putenv_s("@NAME@", argv[1]);
#else
    setenv("@NAME@", argv[1], 1);
#endif
    const bool again = t::@FN@();
    std::printf("%d %d %d\n", first, again, t::logs);
    return 0;
}
"""


def check_switch(cxx, source, fn, name, default, logs_off, tmp):
    """Unset gives default; 0, off and false give off; 1, on and a value no rule names give on; logged once (logs_off: also
    when off)"""
    c, exe = Path(tmp) / "switch.cpp", Path(tmp) / ("switch.exe" if os.name == "nt" else "switch")
    c.write_text(SWITCH_FIXTURE.replace("@READER@", block(source, "bool %s() {" % fn)).replace("@FN@", fn).replace("@NAME@", name),
                 encoding="utf-8")
    subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk" / "compat"), str(c),
                    "-o", str(exe)], check=True, timeout=120)
    clean = {k: v for k, v in os.environ.items() if k.upper() != name}
    for value, want in ((None, default), ("0", 0), ("off", 0), ("false", 0), ("1", 1), ("on", 1), ("sometimes", 1)):
        env = clean if value is None else dict(clean, **{name: value})
        for _ in range(2):
            got = subprocess.run([str(exe), "0" if want else "1"], env=env, capture_output=True, text=True, check=True,
                                 timeout=30).stdout.split()
            logged = 1 if want or logs_off else 0
            if got != [str(want), str(want), str(logged)]:
                raise SystemExit("FAIL: %s %s: read %s, after a flip %s, logged %s; wanted %d, %d, %d"
                                 % (name, "unset" if value is None else "=" + value, *got, want, want, logged))
    print("ok: %s unset is %s; 0, off and false are off; 1, on and any other value on; read once"
          % (name, "on" if default else "off"))


def compiler(given):
    """The C++ compiler: --cxx, else CXX, else the configured llvm-mingw's clang++ (LONGSHOT_MINGW), else clang++, g++ or c++
    from the path"""
    for c in (given, os.environ.get("CXX")):
        if c:
            return shutil.which(c) or c
    mingw = os.path.join(os.environ.get("LONGSHOT_MINGW", ""), "bin", "clang++.exe")
    if os.environ.get("LONGSHOT_MINGW") and os.path.isfile(mingw):
        return mingw
    for name in ("clang++", "g++", "c++"):
        if shutil.which(name):
            return shutil.which(name)
    sys.exit("no C++ compiler: give --cxx or set CXX")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", help="the C++ compiler (else CXX, then llvm-mingw's clang++, then clang++, g++ or c++)")
    a = p.parse_args()
    a.cxx = compiler(a.cxx)
    bank = (ROOT / "gpu" / "vk" / "vk_bank.cpp").read_text(encoding="utf-8")
    layout = block(bank, "CsLayout cs_layout(const NvnState& s) {")
    # (the thread's own is asked before the mutex, and kept by the epoch it was given at)
    if layout.index("return last.l;") > layout.index("std::lock_guard lk(mu);") or \
            "last.epoch == cs_layout_epoch.load(" not in layout or "cs_layout_epoch.fetch_add(" not in layout:
        raise SystemExit("vk_bank.cpp cs_layout: the thread's kept layout is asked after the lock, or not by the map's epoch")
    cut = "\n".join([
        block(bank, "struct CsLayout {") + ";",
        block(bank, "CsLayout cs_layout_of("),
        block(bank, "bool cs_layout_fast() {"),
        between(bank, "std::atomic<uint64_t> cs_layout_epoch", "\n"),
        layout,
    ])
    with tempfile.TemporaryDirectory(prefix="cs-layout-fast-") as tmp:
        src = Path(tmp) / "check.cpp"
        exe = Path(tmp) / ("check.exe" if os.name == "nt" else "check")
        src.write_text(PRELUDE + cut + MAIN, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", *([] if os.name == "nt" else ["-pthread"]), "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-function", "-Wno-unused-parameter", "-I", str(ROOT / "gpu" / "vk" / "compat"), str(src),
                        "-o", str(exe)], check=True, timeout=120)
        for fast in ("1", "0"):
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30,
                                 env=dict(os.environ, RX_VK_CS_LAYOUT_FAST=fast))
            if run.returncode:
                raise SystemExit("RX_VK_CS_LAYOUT_FAST=%s: %s" % (fast, run.stderr or run.stdout))
            print("RX_VK_CS_LAYOUT_FAST=%s: %s" % (fast, run.stdout.strip()))
        check_switch(a.cxx, bank, "cs_layout_fast", "RX_VK_CS_LAYOUT_FAST", 1, True, tmp)


if __name__ == "__main__":
    main()
