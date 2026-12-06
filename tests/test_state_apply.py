"""gpu/vk/vk_state_apply.cpp: the replay's pure state ops (the records that read only their payload and NvnState) as
functions, op_apply_<op> and op_apply for a record. replay()'s cases call them; the engine API and the differential harness
apply records with op_apply, so each must leave the state the replay's cases left.

tests/state_apply_test.cpp, compiled with gpu/vk/vk_state_apply.cpp alone, one case a process:
- each_op_as_replay: each state op alone, then mixed streams, applied by op_apply and by replay()'s cases as main had them
  before the extraction (cut here from `git show 7a014436:gpu/vk/vk_replay.cpp`, their logging stubbed off): byte-equal
  NvnStates after every record, generations included (bind_gen, tex_gen, ssbo_gen, the uniform buffers' beside the state,
  rt_serial). A clone without that commit (a shallow checkout) says so and skips this case;
- generations_move_on_change: a rebind of the same values moves no generation, a change moves bind_gen and its stage's own;
- not_a_state_op: every other op is refused and leaves the state as it was.

python -I -B tests/test_state_apply.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
REFERENCE = "7a014436"   # (main before the extraction: replay()'s state cases as they were)
CASES = ("each_op_as_replay", "generations_move_on_change", "not_a_state_op")


def reference_source():
    """vk_replay.cpp as main had it before the extraction, or None when this clone does not hold that commit"""
    try:
        r = subprocess.run(["git", "-C", str(ROOT), "show", REFERENCE + ":gpu/vk/vk_replay.cpp"], capture_output=True,
                           timeout=60)
    except (OSError, subprocess.SubprocessError):
        return None
    return r.stdout.decode("utf-8") if r.returncode == 0 else None


def before_inc(replay):
    """namespace mkwvk::old: payload, the rebind checks and replay()'s state cases as `before`, cut from replay"""
    where = REFERENCE + ":gpu/vk/vk_replay.cpp"
    helpers = [block(replay, "[[gnu::noinline, gnu::cold]] void payload_short(", where),
               "template <class T>\n" + block(replay, "T payload(const uint8_t* a, uint32_t bytes) {", where),
               block(replay, "bool handles_unchanged(", where),
               block(replay, "bool buf_unchanged(", where)]
    cases = (between(replay, "case NOP_SET_RT:", "case NOP_RENDER_COND:", where) +
             between(replay, "case NOP_SET_TEX_POOL:", "case NOP_BARRIER:", where))
    return ("namespace mkwvk::old {\n" + "\n".join(helpers) +
            "\nvoid before(NvnState& s, nvn_op_hdr h, const uint8_t* a, uint32_t avail) {\n    switch (h.op) {\n        " +
            cases + "default: break;\n    }\n}\n} // namespace mkwvk::old\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"), help="GCC/Clang C++ compiler")
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        sys.exit("C++ compiler not found: " + args.cxx)
    replay = reference_source()
    cases = CASES
    if replay is None:
        print("SKIP: each_op_as_replay: %s (main before the extraction) is not in this clone: fetch it to compare" % REFERENCE)
        cases = CASES[1:]
        inc = "namespace mkwvk::old {\nvoid before(NvnState&, nvn_op_hdr, const uint8_t*, uint32_t) {}\n}\n"
    else:
        inc = before_inc(replay)
    windows = os.name == "nt"
    creation = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if windows else 0
    env = dict(os.environ)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")   # (llvm-mingw's runtime DLLs beside it)
    with tempfile.TemporaryDirectory(prefix="longshot-state-apply-") as folder:
        (Path(folder) / "state_apply_before.inc").write_text(inc, encoding="utf-8")
        exe = Path(folder) / ("state_apply.exe" if windows else "state_apply")
        made = subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "gpu" / "vk"),
                               "-I" + folder, str(ROOT / "tests" / "state_apply_test.cpp"),
                               str(ROOT / "gpu" / "vk" / "vk_state_apply.cpp"), "-o", str(exe)],
                              capture_output=True, text=True, env=env, timeout=600, creationflags=creation)
        if made.returncode:
            print(made.stdout + made.stderr, end="")
            sys.exit("FAIL: state_apply_test.cpp does not compile")
        failed = 0
        for case in cases:
            r = subprocess.run([str(exe), case], capture_output=True, text=True, env=env, timeout=120, creationflags=creation)
            out = (r.stdout + r.stderr).strip()
            print(out or "FAIL: %s: no output (exit %d)" % (case, r.returncode))
            failed += r.returncode != 0 or out != "PASS: " + case
    if failed:
        sys.exit("FAIL: %d of %d cases" % (failed, len(cases)))


if __name__ == "__main__":
    main()
