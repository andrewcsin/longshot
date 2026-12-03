"""The all-thread samplers (HOS_SAMPLE_ALL: host/hos_glue.c on Windows, host/posix/prof.c on Linux) take the renderer's
threads by their names' prefix, host/hos.h HOS_IS_RENDERER_THREAD. Compiled with every name gpu/vk gives a thread: each
one is taken, and a guest thread's or a near miss is not.

    python -I -B tests/test_renderer_thread_names.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]


def c_string(text):
    return '"%s"' % text.replace("\\", "\\\\").replace('"', '\\"')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    hos = (ROOT / "host" / "hos.h").read_text(encoding="utf-8")
    macros = "\n".join(m.group(0) for m in re.finditer(r"^#define HOS_(?:IS_)?RENDERER_THREAD\b.*$", hos, re.M))
    assert macros.count("#define") == 2, macros
    names = set()
    for path in sorted((ROOT / "gpu" / "vk").rglob("*.cpp")):
        text = path.read_text(encoding="utf-8", errors="replace")
        names.update(re.findall(r'SetThreadDescription\([^;]*?L"([^"]+)"', text))
        names.update(re.findall(r'HT_THREAD_NAME\("([^"]+)"', text))
    # (the mod system's threads in gpu/vk are named lsmod-*, docs/dev/reference/parity-gates.md: not the renderer's)
    mods = {n for n in names if n.startswith("lsmod-")}
    names -= mods
    assert len(names) >= 10 and "ls_vk replay" in names and "ls_vk recorder" in names, sorted(names)
    others = ["sead::MainThread", "BaseProcExecutor5", "ls_v", "lsvk replay", "LS_VK replay", ""] + sorted(mods)
    fixture = "#include <string.h>\n#include <stdio.h>\n%s\n" % macros
    fixture += "static const char *const renderer[] = {%s};\n" % ", ".join(c_string(n) for n in sorted(names))
    fixture += "static const char *const other[] = {%s};\n" % ", ".join(c_string(n) for n in others)
    fixture += r"""
int main(void) {
    int bad = 0;
    for (unsigned i = 0; i < sizeof renderer / sizeof *renderer; i++)
        if (!HOS_IS_RENDERER_THREAD(renderer[i])) { printf("FAIL: the renderer's \"%s\" is left out\n", renderer[i]); bad = 1; }
    for (unsigned i = 0; i < sizeof other / sizeof *other; i++)
        if (HOS_IS_RENDERER_THREAD(other[i])) { printf("FAIL: \"%s\" is taken for the renderer's\n", other[i]); bad = 1; }
    return bad;
}
"""
    with tempfile.TemporaryDirectory() as directory:
        c = Path(directory) / "names.c"
        c.write_text(fixture, encoding="utf-8")
        exe = Path(directory) / ("names.exe" if os.name == "nt" else "names")
        subprocess.run([args.cc, "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the samplers take all %d renderer thread names and none of %d others" % (len(names), len(others)))


if __name__ == "__main__":
    main()
