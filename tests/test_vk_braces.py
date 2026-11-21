"""The renderer's sources keep their braces and namespaces straight (gpu/vk): every function vk_internal.h declares in
namespace mkwvk is defined inside mkwvk, no `}` closes more than was opened, each file ends with every brace closed, and
the branches of each #if open and close as many braces as each other.

A brace too many between two functions closes the namespace early: what follows falls outside `namespace mkwvk`, where
vk_internal.h declares it, and the build stops at that file (#1105 did that to vk_replay.cpp after present_thread_drain()).
The checks that cut single functions out of a source never see a brace between functions, so this reads each file whole.
Comments, string and character literals (raw strings, prefixes and digit separators too) are taken out first, with
backslash-newline splices as C++ joins lines; then preprocessor lines are left out. Of each #if / #ifdef the first branch
is followed for the namespaces, and every other branch (the other platform's: the Linux arms where the first is
Windows') must change the depth as the first does. Game-free, no compiler. The files read are the repository's own
(`git ls-files`, or the tree without git), never a path that leads outside the checkout.

    python -I -B tests/test_vk_braces.py
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
IDENT = re.compile(r"[A-Za-z0-9_]")
SUFFIXES = (".cpp", ".h", ".hpp")


def separator(src, i):
    """Whether the ' at i is a digit separator (1'000, 0x10'0000): inside a number, not a character literal (L'\\\\')"""
    j = i
    while j > 0 and (IDENT.match(src[j - 1]) or src[j - 1] == "'"):
        j -= 1
    return j < i and src[j].isdigit()


def blank(src):
    """src with comments and literals turned to spaces, its newlines kept (so line numbers hold). A // comment ends at a
    newline not spliced by a backslash before it; a literal at its closing quote (or the line's end)"""
    out, i, n = list(src), 0, len(src)

    def spaces(a, b):
        for k in range(a, b):
            if out[k] != "\n":
                out[k] = " "

    while i < n:
        c = src[i]
        if src.startswith("//", i):
            j = i
            while j < n and not (src[j] == "\n" and not src[j - 1] == "\\"):
                j += 1
            spaces(i, j)
            i = j
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            spaces(i, j)
            i = j
        elif c == '"' and i > 0 and src[i - 1] == "R" and (i < 2 or not IDENT.match(src[i - 2]) or src[i - 2] in "uUL8"):
            m = re.compile(r'"([^()\\\s]{0,16})\(').match(src, i)
            close = ")" + (m.group(1) if m else "") + '"'
            j = src.find(close, i + 1)
            j = n if j < 0 else j + len(close)
            spaces(i, j)
            i = j
        elif c == '"' or (c == "'" and not separator(src, i)):
            j = i + 1
            while j < n and src[j] != c and src[j] != "\n":
                j += 2 if src[j] == "\\" else 1
            j = min(j + 1, n)
            spaces(i, j)
            i = j
        else:
            i += 1
    return "".join(out)


class Scan:
    """One file: its braces with the namespaces they belong to, the #if branches' depths compared, and the functions
    defined (or, for a header, declared) at namespace scope with the namespaces open there"""
    def __init__(self, text):
        self.problems, self.defined, self.declared = [], [], []
        self.stack = []          # ("ns", name) for a namespace's brace, ("{",) for any other
        self.frames = []         # an open #if: [line, the first branch's net, this branch's net, in the first branch]
        self.code = ""           # code since the last ; { or } (to tell what a brace opens or a ; ends)
        cont = False
        for number, line in enumerate(blank(text).split("\n"), 1):
            if cont or line.lstrip().startswith("#"):
                was_directive = not cont
                cont = line.rstrip().endswith("\\")
                if was_directive:
                    self.directive(number, line.strip())
                continue
            for ch in line + "\n":
                self.char(number, ch)
        for frame in self.frames:
            self.problems.append("line %d: an #if with no #endif" % frame[0])
        if self.stack and not self.problems:
            self.problems.append("%d brace(s) left open at the end" % len(self.stack))

    def following(self):
        """Whether the first branch of every open #if is the one being read (the namespaces follow only it)"""
        return all(f[3] for f in self.frames)

    def directive(self, number, text):
        word = re.match(r"#\s*(\w*)", text).group(1)
        if word in ("if", "ifdef", "ifndef"):
            self.frames.append([number, None, 0, True])
        elif word in ("elif", "else") and self.frames:
            f = self.frames[-1]
            if f[1] is None:
                f[1] = f[2]
            elif f[2] != f[1]:
                self.problems.append("line %d: this branch of the #if at line %d changes the depth by %+d, its first by %+d"
                                     % (number, f[0], f[2], f[1]))
            f[2], f[3] = 0, False
        elif word == "endif" and self.frames:
            f = self.frames.pop()
            if f[1] is not None and f[2] != f[1]:
                self.problems.append("line %d: the last branch of the #if at line %d changes the depth by %+d, its first by %+d"
                                     % (number, f[0], f[2], f[1]))
            if self.frames:   # (the group counts in the branch around it as its first branch does)
                self.frames[-1][2] += f[2] if f[1] is None else f[1]

    def char(self, number, ch):
        if ch not in "{};":
            self.code += ch
            return
        step = {"{": 1, "}": -1, ";": 0}[ch]
        if step and self.frames:
            self.frames[-1][2] += step
        if self.following():
            if ch == "{":
                m = re.search(r"\bnamespace\s*([A-Za-z_][\w:]*)?\s*$", self.code)
                if m:
                    self.stack.append(("ns", m.group(1) or ""))
                else:
                    self.function(number, self.defined)
                    self.stack.append(("{",))
            elif ch == "}":
                if not self.stack:
                    self.problems.append("line %d: a '}' with nothing open (one before it closed too much)" % number)
                else:
                    self.stack.pop()
            else:
                self.function(number, self.declared)
        self.code = ""

    def function(self, number, into):
        """A function's name, when the code before this { or ; is one's head at namespace scope"""
        if any(kind[0] != "ns" for kind in self.stack):
            return
        head = " ".join(self.code.split())
        m = re.search(r"(?:^|[\s*&>])((?:\w+::)*)(\w+)\s*\([^()]*(?:\([^()]*\)[^()]*)*\)\s*(?:const\s*)?(?:noexcept\s*)?"
                      r"(?:->\s*[\w:<>*& ]+)?$", head)
        if not m or "=" in head.split("(")[0] or m.group(2) in ("if", "for", "while", "switch", "return", "sizeof"):
            return
        names = [s[1] for s in self.stack] + [q for q in m.group(1).split("::") if q]
        into.append((m.group(2), number, "mkwvk" in names))


def sources():
    """The repository's renderer sources: tracked files when git can say, else the tree; none outside the checkout"""
    try:
        listed = subprocess.run(["git", "ls-files", "-z", "--", "gpu/vk"], cwd=ROOT, capture_output=True, check=True).stdout
        paths = [ROOT / p for p in listed.decode("utf-8").split("\0") if p]
    except (OSError, subprocess.CalledProcessError):
        paths = list((ROOT / "gpu" / "vk").rglob("*"))
    root = ROOT.resolve()
    keep = []
    for p in paths:
        if p.suffix not in SUFFIXES or p.is_symlink() or not p.is_file():
            continue
        if root not in p.resolve().parents:
            continue
        keep.append(p)
    return sorted(keep)


def main():
    files = sources()
    if not files:
        print("FAIL: no sources under gpu/vk")
        return 1
    header = ROOT / "gpu" / "vk" / "vk_internal.h"
    scans = {p: Scan(p.read_text(encoding="utf-8", errors="replace")) for p in files}
    ours = {name for name, _, in_mkwvk in scans[header].declared if in_mkwvk} if header in scans else set()
    if not {"present_thread_drain", "swapchain_made_ready"} <= ours:
        print("FAIL: vk_internal.h's declarations in namespace mkwvk were not read (%d found)" % len(ours))
        return 1
    bad = 0
    for p, scan in scans.items():
        rel = p.relative_to(ROOT).as_posix()
        for why in scan.problems:
            print("FAIL: %s: %s" % (rel, why))
            bad += 1
        if p.suffix == ".cpp":
            for name, number, in_mkwvk in scan.defined:
                if name in ours and not in_mkwvk:
                    print("FAIL: %s: line %d: %s() is defined outside namespace mkwvk, where vk_internal.h declares it"
                          % (rel, number, name))
                    bad += 1
    if bad:
        return 1
    print("OK: %d renderer sources: braces balanced, #if branches alike, the %d functions vk_internal.h declares in mkwvk "
          "defined in it" % (len(files), len(ours)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
