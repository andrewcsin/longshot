"""Compile and run daurosk's block recolour of Link's textures (gpu/vk/coop_look_paint.{h,cpp}; no game, no GPU), and check that his two files are still as
we took them: his SPDX line first, and the text of commit 39b98de2 of https://github.com/daurosk/oot-remake-multiplayer (an edit of them is a decision: change
the pin here with it, and say so in the commit)."""
import argparse
import hashlib
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]

# (sha256 of hookshot/src/coop_look_paint.h and .cpp at his origin/main 39b98de2)
TAKEN = {
    "gpu/vk/coop_look_paint.h": "cbefa191f46fd1c4966dea7de6adc6643e418acb29713b2895da955527c5ae33",
    "gpu/vk/coop_look_paint.cpp": "9aaf5f629369722795a72e5ae5c7a30b42edba6ad652bb86c0a95a63a7a32065",
}


def check_source():
    for name, want in TAKEN.items():
        data = (ROOT / name).read_bytes()
        if not data.startswith(b"// SPDX-License-Identifier: GPL-3.0-or-later\n"):
            raise SystemExit(name + " has lost daurosk's SPDX line")
        got = hashlib.sha256(data).hexdigest()
        if got != want:
            raise SystemExit("%s is not the text of daurosk's commit 39b98de2 any more (sha256 %s): change TAKEN in this test with the edit, and say so" % (name, got))
    test = (ROOT / "tests/test_link_look_paint.cpp").read_text(encoding="utf-8")
    if not test.startswith("// SPDX-License-Identifier: GPL-3.0-or-later\n"):
        raise SystemExit("tests/test_link_look_paint.cpp has lost daurosk's SPDX line")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="link-look-paint-") as tmp:
        exe = Path(tmp) / "link-look-paint"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-D_CRT_SECURE_NO_WARNINGS", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests/test_link_look_paint.cpp"),
                        str(ROOT / "gpu/vk/coop_look_paint.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
