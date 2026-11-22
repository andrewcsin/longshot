"""Game-free: host/mod_patch.c reads a patch file's strings strictly and within the block it sized for them. A patch file is
a mod's text, read at every start for every mod that ships one, with no script and no permission asked, so a string it
cannot read must be refused, never decoded past its end. On patch files made here (no game data), checks:

- a \\u escape whose four characters are not all hex digits is refused, wherever the non-hex character is (a quote among
  them was taken as a digit worth 99, and the escape swallowed the string's closing quote);
- such an escape followed by a long text is refused without a write past the string's block (the decoder ran on to the
  next quote, up to the file's 1 MiB, into a block sized to the string alone): built with AddressSanitizer where the
  compiler has it, so a write past the block stops the harness;
- the escapes JSON has still decode: \\u00e9, a surrogate pair, \\n, \\", \\\\.

The harness is tests/test_mod_patch.py's, over host/byml.c and host/mod_patch.c as they are.

    python -I -B tests/test_mod_patch_strings.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_mod_patch  # noqa: E402  (its harness: "parse <patch.json> -" prints "parsed <ops>" or "refused <why>")

WINDOWS = os.name == "nt"


def check(cond, what):
    if not cond:
        raise SystemExit("test_mod_patch_strings: FAIL: " + what)


def build(cc, tmp):
    (tmp / "harness.c").write_text(test_mod_patch.HARNESS, encoding="utf-8")
    exe = tmp / ("harness.exe" if WINDOWS else "harness")
    base = [cc, "-std=c11", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(tmp / "harness.c"),
            str(ROOT / "host/byml.c"), str(ROOT / "host/mod_patch.c"), "-o", str(exe)]
    if not WINDOWS:   # (AddressSanitizer where it links: a write past a block is then a stop, not a chance)
        r = subprocess.run(base[:1] + ["-fsanitize=address", "-fno-omit-frame-pointer"] + base[1:], capture_output=True)
        if r.returncode == 0:
            return exe, True
    subprocess.run(base, check=True)
    return exe, False


def parse(exe, tmp, text, n=[0]):
    n[0] += 1
    f = tmp / ("p%d.json" % n[0])
    f.write_bytes(text.encode("utf-8"))
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=0:exitcode=86")
    r = subprocess.run([str(exe), "parse", str(f), "-"], capture_output=True, text=True, timeout=60, env=env)
    return r.returncode, r.stdout.strip(), r.stderr


def op_file(target):
    return '{"target": "%s", "ops": [{"op": "remove", "path": "x"}]}' % target


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="mod-patch-strings-") as t:
        tmp = Path(t)
        exe, asan = build(a.cc, tmp)
        # a non-hex character in each of the escape's four places, a quote among them
        bad = {
            "a quote first": op_file('\\u"abc'),
            "a quote second": op_file('\\u0"ab'),
            "a quote third": op_file('\\u00"a'),
            "a quote last": op_file('\\u000"'),
            "a letter past f": op_file('\\u00g1'),
            "a space": op_file('\\u0 41'),
        }
        for what, text in bad.items():
            code, out, err = parse(exe, tmp, text)
            check(code == 0, "%s: the harness stopped (%d): %s" % (what, code, err[-1500:]))
            check(out.startswith("refused") and "\\u escape" in out, "%s: %s (a \\u escape that is not four hex digits is "
                                                                     "refused)" % (what, out))
        # the escape that swallows the quote, then a long text up to the next quote: no write past the string's block
        long = '{"target": "\\u0"ab' + "x" * 4000 + '", "ops": [{"op": "remove", "path": "x"}]}'
        code, out, err = parse(exe, tmp, long)
        check(code == 0, "a swallowed quote and 4000 bytes after it: the harness stopped (%d)%s: %s" %
              (code, " (AddressSanitizer)" if asan else "", err[-1500:]))
        check(out.startswith("refused"), "a swallowed quote and 4000 bytes after it: %s" % out)
        # the escapes JSON has, still read
        good = op_file('A/\\u00e9\\ud83d\\ude00\\n\\"\\\\\\/B.bgyml')
        code, out, err = parse(exe, tmp, good)
        check(code == 0 and out.startswith("refused") and "not a path inside the RomFS" in out,
              "good escapes: read to the end (refused only for the target's path): %s %s" % (out, err[-500:]))
        good = op_file('A/\\u00e9\\ud83d\\ude00x.bgyml')
        code, out, err = parse(exe, tmp, good)
        check(code == 0 and out == "parsed 1", "\\u00e9 and a surrogate pair in a target: %s %s" % (out, err[-500:]))
    print("PASS: patch files' strings: %d \\u escapes that are not hex refused, a swallowed quote refused with no write past "
          "its block%s; the escapes JSON has read" % (len(bad), " (AddressSanitizer)" if asan else ""))


if __name__ == "__main__":
    main()
