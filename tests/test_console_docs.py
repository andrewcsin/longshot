"""docs/dev/reference/console.md's table of commands is the registry's own table (gpu/vk/console_schema.h), not a copy that can drift.

The core program (tests/console_registry_test.c) prints the table as JSON (help --json); this check renders the rows as the page's
Markdown table and compares it with what stands between the page's `commands: begin` and `commands: end` marks. A row added to the
registry, a summary reworded or a class changed fails until `python -I -B tests/test_console_docs.py --write` has made the page again.

python -I -B tests/test_console_docs.py [--cc gcc] [--write]
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
BEGIN = "<!-- commands: begin"
END = "<!-- commands: end -->"
NEEDS = {"play": "Link in control", "save": "a save loaded"}


def esc(text):
    return text.replace("|", "\\|")


def render(rows):
    out = ["| Command | Does | Class | Needs | Refused | The live file's line |", "|---|---|---|---|---|---|"]
    for hidden in (False, True):
        for r in rows:
            if r["hidden"] != hidden:
                continue
            refused = []
            if r["class"] == "world":
                refused.append("in a co-op room")
            if r["journey"]:
                refused.append("during a Go to friend journey")
            name = "`%s`" % esc(r["usage"]) + (" (`%s`)" % r["alias"] if r["alias"] else "")
            out.append("| %s | %s | %s | %s | %s | %s |" % (
                name + (" *(legacy)*" if hidden else ""), esc(r["summary"]), r["class"], ", ".join(NEEDS[n] for n in r["needs"]) or "",
                ", ".join(refused), "`%s`" % esc(r["legacy"]) if r["legacy"] else ""))
    return "\n".join(out)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--write", action="store_true")
    a = p.parse_args()
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    with tempfile.TemporaryDirectory(prefix="console-docs-") as tmp:
        exe = Path(tmp) / "core"
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(ROOT),
                        str(ROOT / "tests/console_registry_test.c"), "-o", str(exe)], check=True, creationflags=flags)
        rows = json.loads(subprocess.run([str(exe), "json"], capture_output=True, text=True, check=True, creationflags=flags).stdout)["commands"]
    page = ROOT / "docs/dev/reference/console.md"
    text = page.read_text(encoding="utf-8")
    start = text.index(BEGIN)
    start = text.index("\n", start) + 1
    end = text.index(END)
    want = render(rows) + "\n"
    if text[start:end] != want:
        if a.write:
            page.write_text(text[:start] + want + text[end:], encoding="utf-8")
            print("wrote docs/dev/reference/console.md: %d rows" % len(rows))
            return
        sys.stderr.write("FAIL: docs/dev/reference/console.md's table is not the registry's: run python -I -B tests/test_console_docs.py --write\n")
        sys.exit(1)
    print("PASS: docs/dev/reference/console.md lists the registry's %d rows as they are" % len(rows))


if __name__ == "__main__":
    main()
