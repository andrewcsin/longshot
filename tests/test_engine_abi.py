"""The engine API's ABI (gpu/vk/engine_api.h, MkwVkEngine) and the abstract effect's encoding (gpu/vk/draw_tuple.h).

- The ABI: tests/engine_abi_test.c prints engine_api.h's constants, every struct's size and every member's offset as the
  C compiler lays them out; game/crates/host-sys/src/gfx_engine.rs holds the same names as constants (its compile-time
  size_of/offset_of checks hold the Rust mirror to them), and every line must equal one of them, with none left over.
  Then a planted difference (one constant off by one, one missing) must fail the comparison: a check that passes
  everything is no check.
- The encoding: tests/engine_tuple_test.cpp, compiled with gpu/vk/draw_tuple.cpp and the replay's own bind case bodies
  (cut from gpu/vk/vk_replay.cpp), checks state_lines, op_line, op_hash and store_lines against
  tests/data/effect_golden.txt byte for byte, one case a process: golden_state_lines, golden_dispatch_line,
  hash_is_xxh64_of_line, golden_store_lines.

python -I -B tests/test_engine_abi.py [--cc clang] [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
MIRROR = ROOT / "game" / "crates" / "host-sys" / "src" / "gfx_engine.rs"
GOLDEN = ROOT / "tests" / "data" / "effect_golden.txt"
TUPLE_CASES = ("golden_state_lines", "golden_dispatch_line", "hash_is_xxh64_of_line", "golden_store_lines")
RUST_CONST = re.compile(r"^\s*pub const ([A-Z][A-Z0-9_]*): (?:u32|usize) = (\d+);", re.M)
WINDOWS = os.name == "nt"
CREATION = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if WINDOWS else 0


def tool(name):
    path = shutil.which(name)
    if not path:
        sys.exit("compiler not found: " + name)
    return path


def run(cmd, env, what):
    r = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=180, creationflags=CREATION)
    if r.returncode:
        print(r.stdout + r.stderr, end="")
        sys.exit("FAIL: " + what)
    return r.stdout


def differences(c_layout, rust):
    """What differs between the C program's lines and the Rust constants, one string each"""
    out = []
    for name, value in sorted(c_layout.items()):
        if name not in rust:
            out.append("%s %d: no such constant in gfx_engine.rs" % (name, value))
        elif rust[name] != value:
            out.append("%s: C %d, gfx_engine.rs %d" % (name, value, rust[name]))
    out += ["%s: in gfx_engine.rs, not in the C layout" % name for name in sorted(set(rust) - set(c_layout))]
    return out


def check_abi(cc, env, folder):
    exe = folder / ("engine_abi.exe" if WINDOWS else "engine_abi")
    run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I" + str(VK), str(ROOT / "tests" / "engine_abi_test.c"),
         "-o", str(exe)], env, "engine_abi_test.c does not compile")
    c_layout = {}
    for line in run([str(exe)], env, "engine_abi_test does not run").splitlines():
        name, value = line.split()
        c_layout[name] = int(value)
    rust = {m.group(1): int(m.group(2)) for m in RUST_CONST.finditer(MIRROR.read_text(encoding="utf-8"))}
    wrong = differences(c_layout, rust)
    if wrong:
        sys.exit("FAIL: gfx_engine.rs does not mirror engine_api.h:\n  " + "\n  ".join(wrong))
    # (planted: one constant off, one gone)
    some = sorted(rust)[0]
    if not differences(c_layout, dict(rust, **{some: rust[some] + 1})) or not differences(
            c_layout, {k: v for k, v in rust.items() if k != some}):
        sys.exit("FAIL: the comparison passes a planted difference")
    print("PASS: abi_layout (%d constants)" % len(c_layout))


def check_tuple(cxx, env, folder):
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    helpers = [block(replay, "[[gnu::noinline, gnu::cold]] void payload_short("),
               block(replay, "template <class T>\nT payload(const uint8_t* a, uint32_t bytes) {"),
               block(replay, "bool handles_unchanged("), block(replay, "bool buf_unchanged(")]
    (folder / "replay_helpers.inc").write_text("\n".join(helpers) + "\n", encoding="utf-8")
    cases = between(replay, "case NOP_BIND_UBO: case NOP_BIND_SSBO: {", "case NOP_STENCIL:")
    if "case NOP_BIND_TEX: case NOP_BIND_SAMP: case NOP_BIND_IMG: {" not in cases:
        sys.exit("FAIL: vk_replay.cpp's handle binds no longer follow its buffer binds")
    (folder / "replay_binds.inc").write_text(cases, encoding="utf-8")
    exe = folder / ("engine_tuple.exe" if WINDOWS else "engine_tuple")
    run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(folder), "-I" + str(VK),
         str(ROOT / "tests" / "engine_tuple_test.cpp"), str(VK / "draw_tuple.cpp"), "-o", str(exe)], env,
        "engine_tuple_test.cpp does not compile")
    failed = 0
    for case in TUPLE_CASES:
        r = subprocess.run([str(exe), case, str(GOLDEN)], capture_output=True, text=True, env=env, timeout=60,
                           creationflags=CREATION)
        out = (r.stdout + r.stderr).strip()
        print(out or "FAIL: %s: no output (exit %d)" % (case, r.returncode))
        failed += r.returncode != 0 or not out.endswith("PASS: " + case)
    if failed:
        sys.exit("FAIL: %d of %d tuple cases" % (failed, len(TUPLE_CASES)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "clang"), help="GCC/Clang C compiler")
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"), help="GCC/Clang C++ compiler")
    args = parser.parse_args()
    cc, cxx = tool(args.cc), tool(args.cxx)
    env = dict(os.environ)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")   # (llvm-mingw's runtime DLLs beside it)
    with tempfile.TemporaryDirectory(prefix="longshot-engine-abi-") as tmp:
        check_abi(cc, env, Path(tmp))
        check_tuple(cxx, env, Path(tmp))


if __name__ == "__main__":
    main()
