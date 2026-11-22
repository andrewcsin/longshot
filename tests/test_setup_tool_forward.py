"""Game-free: a Windows game folder's longshot.exe (builder/setup/setup.c, copied there by nx2/make_game.py) hands the
game's command-line tools to the game, bin\\longshot.exe: `longshot.exe mod <command>`, `--version` and `--help` are run by
it with the same arguments, in the caller's folder, its console and its standard handles (a pipe or a file), and the stub
waits and gives back its exit code. Before (2026-11-22) `.\\longshot.exe mod new x`, which the modding docs tell authors to
type, started the game, and `--version` showed the Builder's message box.

tool_command, cut from setup.c (tests/srccut.py), is compiled with the C library's wide functions and asked about command
lines; the folder branch of wWinMain must forward a tool command before it starts the game.

    python -I -B tests/test_setup_tool_forward.py [--cc gcc]
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import srccut  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]
CASES = [("mod new first-mod", 1), ("mod", 1), ("  mod check", 1), ("--version", 1), ("--version --json", 1),
         ("--help", 1), ("-h", 1), ("", 0), ("--play C:\\x", 0), ("--cli", 0), ("model", 0), ("--versions", 0),
         ("mods", 0), ("--portable --cli", 0)]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source = (ROOT / "builder/setup/setup.c").read_text(encoding="utf-8")
    bad = []
    try:
        fn = srccut.block(source, "static int tool_command(const wchar_t *c)")
    except Exception as e:   # (no such function: the stub forwards nothing)
        print("FAIL: builder/setup/setup.c has no tool_command: the game folder's longshot.exe hands no tool command to "
              "the game (%s)" % e)
        return 1
    if not shutil.which(a.cc):
        print("not run: no C compiler %s" % a.cc)
        return 2
    main_c = ("#include <wchar.h>\n#include <stdio.h>\n#include <string.h>\n" + fn + "\n"
              "int main(int argc, char **argv) {\n"
              "    for (int i = 1; i < argc; i++) {\n"
              "        wchar_t w[512];\n"
              "        mbstowcs(w, argv[i], 511), w[511] = 0;\n"
              "        printf(\"%d\\n\", tool_command(w));\n"
              "    }\n"
              "    return 0;\n}\n").replace("#include <string.h>", "#include <string.h>\n#include <stdlib.h>")
    with tempfile.TemporaryDirectory(prefix="setup-forward-") as d:
        c = Path(d) / "t.c"
        c.write_text(main_c, encoding="utf-8")
        exe = Path(d) / "t"
        subprocess.run([a.cc, "-std=gnu11", "-Wall", "-Werror", str(c), "-o", str(exe)], check=True)
        out = subprocess.run([str(exe)] + [x for x, _ in CASES], capture_output=True, text=True, check=True).stdout.split()
    for (line, want), got in zip(CASES, out):
        if int(got) != want:
            bad.append("tool_command(%r) is %s, want %d" % (line, got, want))
    branch = srccut.between(source, "if (!_wcsicmp(name, L\"longshot.exe\")", "if (!g_headless)")
    if "return forward_tool(self, cmdline);" not in branch or \
            branch.index("return forward_tool(self, cmdline);") > branch.index("CreateProcessW"):
        bad.append("wWinMain's game-folder branch does not forward a tool command before it starts the game")
    fwd = srccut.block(source, "static int forward_tool(")
    for need, why in (("AttachConsole(ATTACH_PARENT_PROCESS)", "the caller's console, for the game to attach to"),
                      ("STARTF_USESTDHANDLES", "the caller's standard handles (a pipe or a file) handed on"),
                      ("WaitForSingleObject", "the game waited for"), ("GetExitCodeProcess", "its exit code given back")):
        if need not in fwd:
            bad.append("forward_tool: no %s (%s)" % (need, why))
    if bad:
        print("FAIL:\n  " + "\n  ".join(bad))
        return 1
    print("PASS: the game folder's longshot.exe hands mod, --version and --help to bin\\longshot.exe (%d command lines)"
          % len(CASES))
    return 0


if __name__ == "__main__":
    sys.exit(main())
