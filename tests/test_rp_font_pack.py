"""The renderer's fonts come from the builder, never the game (the renderer process plan's section 9, fonts): the builder
reads the menu's font files from its own index of the .nup and passes them to the renderer's process with the start
message, as a pack in a sealed memfd (builder/crates/build-core/src/render_proc.rs font_pack, its unit test checking the
layout byte by byte); the renderer reads it with gpu/proc/rp_font_pack.h. Builds tests/rp_font_pack_test.c (that layout
read back; every cut, malformed and 200,000 random packs refused without a read past them) with clang under ASan and
UBSan, else the plain C compiler, and runs it. tests/test_rp_marshal.py checks romfs_read answering from the pack and
asking the game nothing.

    python -I -B tests/test_rp_font_pack.py [--cc clang]
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "{cc}"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="clang")
    args = parser.parse_args()
    cc = shutil.which(args.cc) or shutil.which("cc")
    if not cc:
        raise SystemExit("FAIL: no C compiler")
    with tempfile.TemporaryDirectory(prefix="rp-font-pack-") as tmp:
        exe = Path(tmp) / "t"
        base = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "gpu/proc"),
                str(ROOT / "tests/rp_font_pack_test.c"), "-o", str(exe)]
        r = subprocess.run([cc, "-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base, capture_output=True,
                           text=True, timeout=300)
        if r.returncode:
            r = subprocess.run([cc] + base, capture_output=True, text=True, timeout=300)
            if r.returncode:
                raise SystemExit("FAIL: the compile:\n" + r.stdout + r.stderr)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print((r.stdout + r.stderr).strip())
        if r.returncode:
            raise SystemExit("FAIL: the check exited %d" % r.returncode)
    print("PASS: the builder's fonts' pack read back, and refused in bounds when malformed")


if __name__ == "__main__":
    main()
