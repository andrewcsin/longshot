"""Production profiler TLS (vk_internal.h's ProfThread prof_t) across translation units, natively and with ThinLTO.

Compiles the real profiler scopes, not a model of them (the recorder's arena, this check's other half, went with the
recorder thread, #1763). No game, GPU, Vulkan headers or Vulkan library required.
--source-ref runs this same harness against a git revision, including pre-accessor
main, so a COFF link regression can be compared without changing the checkout.
python -I -B tests/test_thinlto_tls.py [--cxx clang++] [--source-ref <commit>]
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def source(path, ref):
    if ref:
        return subprocess.check_output(["git", "-C", str(ROOT), "show", f"{ref}:{path}"], encoding="utf-8")
    return (ROOT / path).read_text(encoding="utf-8")


def state_header(prof):
    # Keep the production profiler scopes and their thread's state (ProfThread prof_t); only the clock is a stand-in.
    # (The recorder thread's arena was the other half of this check: the recorder is gone, #1763)
    scopes = prof[prof.index("// (longshot) The per-draw phases (PROF_HOT)"):prof.index("} // namespace mkwvk", prof.index("struct ProfThread {"))]
    return "#pragma once\n#include <algorithm>\n#include <atomic>\n#include <cassert>\n#include <cstdint>\n#include <cstring>\n" + \
        '#include "longshot_env.h"\n#include "vk_new.h"\nnamespace mkwvk {\nvoid logf(const char*, ...);\n' + \
        "inline std::atomic<int64_t> clock_ticks{0}, prof_ns[2]{};\ninline int64_t prof_now() { return clock_ticks.fetch_add(10); }\n" + \
        scopes + "}\nusing namespace mkwvk;\nProfThread* from_a();\nProfThread* from_b();\n"


A = r'''#include "state.h"
[[gnu::noinline]] ProfThread* from_a() {
    ProfScope exact(0);
    return &prof_t;
}
'''

B = r'''#include "state.h"
[[gnu::noinline]] ProfThread* from_b() {
    ProfScopeHot hot(1);
    ProfScope exact(0);
    return &prof_t;
}
'''

DRIVER = r'''#include "state.h"
#include <thread>
namespace mkwvk {
void logf(const char*, ...) {}
}
int main() {
    prof_full.store(1);
    assert(prof_t.rng == 0 && prof_t.open == 0 && prof_t.k == 0 && prof_t.exact == 0);
    ProfThread* const owner = from_a();
    ProfThread* const other = from_b();
    assert(owner == other && owner == &prof_t && prof_t.exact == 20 && prof_t.open == 0);
    std::thread worker([owner] {
        assert(prof_t.rng == 0 && prof_t.open == 0 && prof_t.k == 0 && prof_t.exact == 0);
        ProfThread* const mine = from_a();
        assert(mine == from_b() && mine != owner && prof_t.exact == 20 && prof_t.open == 0);
    });
    worker.join();
    assert(prof_t.exact == 20 && prof_t.open == 0);
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++", help="native Clang with LLD and ThinLTO support")
    parser.add_argument("--source-ref", help="read production sources from this git revision instead of the working tree")
    args = parser.parse_args()
    header = state_header(source("gpu/vk/vk_internal.h", args.source_ref))
    with tempfile.TemporaryDirectory(prefix="longshot-thinlto-tls-") as directory:
        path = Path(directory)
        (path / "state.h").write_text(header, encoding="utf-8")
        (path / "longshot_env.h").write_text(source("gpu/vk/compat/longshot_env.h", args.source_ref), encoding="utf-8")
        (path / "vk_new.h").write_text(source("gpu/vk/vk_new.h", args.source_ref), encoding="utf-8")
        for name, text in (("a.cpp", A), ("b.cpp", B), ("main.cpp", DRIVER)):
            (path / name).write_text(text, encoding="utf-8")
        for mode, flags in (("native", []), ("thin", ["-flto=thin", "-fuse-ld=lld"])):
            print(f"---- {mode}: {args.source_ref or 'working tree'}", flush=True)
            common = [args.cxx, "-std=c++20", "-O2", "-pthread", *flags]
            objects = []
            for name in ("a", "b", "main"):
                obj = path / f"{mode}-{name}.o"
                subprocess.run([*common, "-c", str(path / f"{name}.cpp"), "-o", str(obj)], check=True)
                objects.append(str(obj))
            exe = path / (mode + ".exe")
            subprocess.run([*common, *(["-static"] if os.name == "nt" else []), *objects, "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=15)
    print("PASS: native/ThinLTO production cross-TU TLS identity and thread isolation of the profiler's state")


if __name__ == "__main__":
    main()
