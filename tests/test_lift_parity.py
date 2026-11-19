"""scripts/lift_parity.py compare, game-free: two made-up translations (lifted C files of made-up functions, an image file,
a key, a log). The same folders compare the same; a changed function is named and only it; a file only on one side, a
changed non-C file and different settings are said; keys, timings and logs are not compared; nothing of a function's code
is printed.

    python -I -B tests/test_lift_parity.py
"""
import contextlib
import io
import os
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import lift_parity  # noqa: E402

SECRET = "c->x[0] = 0x1234ULL;"   # (stands for the game's code: never printed)


def fn(addr, body=SECRET):
    return "void f_%08x(Ctx *__restrict A64_NOESC c) {\n    %s\n}\n" % (addr, body)


def make(root, code, image=b"table", settings="RX_RELEASE=1\n"):
    gen = Path(root, "sa", "gen")
    gen.mkdir(parents=True)
    for name, text in code.items():
        (gen / name).write_text('#include "a64.h"\n' + text, encoding="utf-8", newline="\n")
    (gen / ".lift_key").write_text(str(root), encoding="utf-8")   # (differs on every side: not compared)
    (gen / "lift.log").write_text(str(root), encoding="utf-8")
    Path(root, "image").mkdir()
    Path(root, "image", "chunks.txt").write_bytes(image)
    Path(root, lift_parity.SETTINGS).write_text("commit %s\n%s" % (os.path.basename(root), settings), encoding="utf-8")


def run(a, b):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        status = lift_parity.main(["compare", str(a), str(b)])
    return status, out.getvalue()


def fail(message, output=""):
    print("FAIL: " + message + ("\n" + output if output else ""))
    sys.exit(1)


def main():
    base = {"code_000.c": fn(0x80000000) + fn(0x80000010), "code_001.c": fn(0x80000020)}
    tmp = tempfile.mkdtemp(prefix="lift-parity-")
    try:
        a, b = Path(tmp, "a"), Path(tmp, "b")
        make(a, base)
        make(b, base)
        status, out = run(a, b)
        if status != 0 or "not the same" in out or "5 files" in out:
            fail("two equal translations do not compare the same (or keys and logs were compared)", out)
        if "3 files the same" not in out:
            fail("the count of compared files is not 3 (two C files and the image's)", out)

        shutil.rmtree(b)
        changed = dict(base, **{"code_000.c": fn(0x80000000) + fn(0x80000010, "c->x[0] = 0x5678ULL;")})
        make(b, changed)
        status, out = run(a, b)
        if status != 1 or "not the same" not in out:
            fail("a changed function compares the same", out)
        if "f_80000010" not in out or "f_80000000" in out.replace("f_80000010", "") or "1 of 2 functions" not in out:
            fail("the changed function is not the only one named", out)
        if SECRET in out or "0x5678" in out:
            fail("a function's code was printed", out)

        shutil.rmtree(b)
        make(b, dict(base, **{"code_002.c": fn(0x80000030)}), image=b"other", settings="RX_RELEASE=1\nA64_LOCAL_REGS=4\n")
        status, out = run(a, b)
        if status != 1 or "only in B: sa/gen/code_002.c" not in out or "differs: image/chunks.txt" not in out:
            fail("a file only in B or a changed image file is not said", out)
        if "different settings: A64_LOCAL_REGS=4" not in out:
            fail("different lift settings are not said", out)

        status, out = run(b, a)
        if "only in A: sa/gen/code_002.c" not in out:
            fail("a file only in A is not said", out)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("PASS: lift_parity compare: equal translations the same, the changed function named alone, no code printed")


if __name__ == "__main__":
    main()
