"""Two translations of the game compared byte for byte: the parity gate of a change to the lift that must not change what it
writes (the Modding API Plan's gate 1: the hook compiler with a site table present and empty, a refactor of nx2/emit.py), and,
for one that changes a few functions on purpose (a text patch turned into a hook site), the list of the functions that changed.

    python -I scripts/lift_parity.py lift [--out DIR] [--exefs DIR] [--checkout DIR]
        A checkout's translation (this one, or --checkout's), written as nx2/make_game.py writes it, with the Python and tools
        scripts/dev_build.py builds with: nx2/lift.py with make_game's environment
        (RX_RELEASE=1, A64_HOT_CHUNK=1, the hot list make_game would give it: hot_list_for), then nx2/split_hot.py's pieces.
        Through the PC's job queue, as a build. DIR: <LONGSHOT_DEV_HOME>/lifts/<commit>, "-dirty" after it when the checkout
        has changes; the game's ExeFS: --exefs, else LONGSHOT_DEV_EXEFS (dev_build.py's). Takes ~3 minutes on 24 threads.
    python -I scripts/lift_parity.py compare A B
        Two such folders: every file under sa/ and image/ byte for byte (the keys, timings and logs left out); a lifted C file
        that differs is compared function by function, and the functions are named. Exit 0: the same; 1: not.

Both sides must be lifted from the same game files with the same tools and settings: `lift` writes the settings it used into
the folder (lift_parity.txt), and `compare` says when the two differ. What it prints names files and functions, never their
code: the translated C is made from the game and stays on the PC."""
import argparse
import hashlib
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "nx2"))
import lifted_c  # noqa: E402

SETTINGS = "lift_parity.txt"   # (in the folder `lift` wrote: the commit and the lift's settings)
SKIP = re.compile(r"(^|/)(\.lift_key[^/]*|lift_parity\.txt|[^/]*\.log|[^/]*times[^/]*\.txt|__pycache__/.*)$")   # (not the lift's output)
LIFT_VARS = re.compile(r"^(OOT_|RX_|A64_|LONGSHOT_HOT_LIST$|LONGSHOT_LIFT)")   # (the settings a lift reads: make_game.py lift_key's)


def git(src, *args):
    return subprocess.run(["git", "-C", src] + list(args), capture_output=True, text=True, check=True).stdout.strip()


def checkout_name(src):
    """the commit, "-dirty" when tracked files have changes"""
    name = git(src, "rev-parse", "--short=12", "HEAD")
    return name + ("-dirty" if git(src, "status", "--porcelain", "--untracked-files=no") else "")


def build_environment():
    """(python, environment) of the PC's builds: scripts/dev_build.py's (the Builder's Python and compilers on Windows: what a
    base or a pack lifts with), else this Python and the environment as it is"""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    try:
        import dev_build
        py, env = dev_build.environment(quiet=True)
        return py, env
    except (Exception, SystemExit) as e:   # (dev_build stops with SystemExit when it cannot set the build up)
        print("lift_parity: dev_build.py gave no build environment (%s): this Python, the environment as it is" % e)
        return sys.executable, dict(os.environ)


def lift_env(out, exefs, src, base=None):
    """nx2/make_game.py's environment for the lift (translate), in out, over base (the build's environment)"""
    import make_game
    env = dict(os.environ if base is None else base)
    env.update({"OOT_WORK": out, "OOT_EXEFS": exefs, "RX_RELEASE": "1", "A64_HOT_CHUNK": "1"})
    hot = make_game.hot_list_for(out, os.environ, root=src)
    if hot is not None:
        env["A64_HOT_FUNCS"] = hot
    return env


def setting(value):
    """a setting as compared: a file by its contents (the hot list is copied into each lift's own folder), else the text"""
    if value and os.path.isfile(value):
        with open(value, "rb") as f:
            return "file sha256 " + hashlib.sha256(f.read()).hexdigest()[:16]
    return value


def lift(args):
    exefs = args.exefs or os.environ.get("LONGSHOT_DEV_EXEFS")
    if not exefs or not os.path.isdir(exefs):
        sys.exit("lift_parity: no game ExeFS: give --exefs, or set LONGSHOT_DEV_EXEFS (the folder of main, rtld, sdk ...)")
    src = os.path.abspath(args.checkout or ROOT)
    name = checkout_name(src)
    out = args.out
    if not out:
        home = os.environ.get("LONGSHOT_DEV_HOME")
        if not home:
            sys.exit("lift_parity: give --out, or set LONGSHOT_DEV_HOME (the lift goes to <it>/lifts/<commit>)")
        out = os.path.join(home, "lifts", name)
    out = os.path.abspath(out)
    if not os.environ.get("LONGSHOT_JOB"):   # (the queue runs this again as its job)
        cmd = [sys.executable, "-I", os.path.abspath(__file__), "lift", "--out", out, "--exefs", exefs, "--checkout", src]
        return subprocess.call([sys.executable, "-I", os.path.join(ROOT, "scripts", "job_queue.py"), "run", "lift-parity-" + name,
                                "--mode", "build", "--"] + cmd)
    os.makedirs(out, exist_ok=True)
    python, base = build_environment()
    env = lift_env(out, exefs, src, base)
    with open(os.path.join(out, SETTINGS), "w", encoding="utf-8", newline="\n") as f:
        f.write("commit %s\n" % name)
        f.write("python=%s\n" % python)
        for k in sorted(k for k in env if LIFT_VARS.match(k) and k != "OOT_WORK"):
            f.write("%s=%s\n" % (k, setting(env[k])))
    py = [python, "-I"]
    status = subprocess.call(py + ["nx2/lift.py", "--standalone", "--write", "--exefs", exefs, "--work", out], cwd=src, env=env)
    gen = os.path.join(out, "sa", "gen")
    if status == 0 and os.path.isfile(os.path.join(gen, "code_hot.c")):
        status = subprocess.call(py + ["nx2/split_hot.py", gen], cwd=src, env=env)
    print("lift_parity: %s's translation in %s%s" % (name, out, "" if status == 0 else " (failed: %d)" % status))
    return status


def files(root):
    """{path under root, with /: its full path} of what the lift wrote under sa/ and image/"""
    out = {}
    for sub in ("sa", "image"):
        for d, _, names in os.walk(os.path.join(root, sub)):
            for n in names:
                p = os.path.join(d, n)
                out[os.path.relpath(p, root).replace("\\", "/")] = p
    return out


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.digest()


def functions(path):
    """{name: its text} of a lifted C file's functions (nx2/lifted_c.py's definitions)"""
    with open(path, "rb") as f:
        text = f.read()
    marks = list(lifted_c.definitions(text))
    return {m.group(1).decode(): text[m.start():(marks[i + 1].start() if i + 1 < len(marks) else len(text))]
            for i, m in enumerate(marks)}


def settings(root):
    """the lines of the settings `lift` wrote but the commit, or None"""
    try:
        with open(os.path.join(root, SETTINGS), encoding="utf-8") as f:
            return [ln.rstrip("\n") for ln in f if not ln.startswith("commit ")]
    except OSError:
        return None


def compare(a, b, show=10):
    """(the same?, the lines saying how they differ)"""
    lines = []
    sa, sb = settings(a), settings(b)
    if sa is not None and sb is not None and sa != sb:
        lines.append("the two were lifted with different settings: %s" % ", ".join(sorted(set(sa) ^ set(sb))))
    fa, fb = files(a), files(b)
    only_a, only_b = sorted(set(fa) - set(fb)), sorted(set(fb) - set(fa))
    same, differ, skipped, size = 0, [], 0, 0
    for name in sorted(set(fa) & set(fb)):
        if SKIP.search(name):
            skipped += 1
            continue
        size += os.path.getsize(fa[name])
        if os.path.getsize(fa[name]) == os.path.getsize(fb[name]) and digest(fa[name]) == digest(fb[name]):
            same += 1
        else:
            differ.append(name)
    only_a = [n for n in only_a if not SKIP.search(n)]
    only_b = [n for n in only_b if not SKIP.search(n)]
    lines.insert(0, "%d files the same (%.2f GB), %d differ, %d only in A, %d only in B (%d keys, timings and logs not compared)"
                 % (same, size / 1e9, len(differ), len(only_a), len(only_b), skipped))
    lines += ["  only in A: " + n for n in only_a[:show]] + ["  only in B: " + n for n in only_b[:show]]
    changed = []
    for n in differ:
        if n.endswith(".c"):
            ga, gb = functions(fa[n]), functions(fb[n])
            names = sorted(k for k in set(ga) | set(gb) if ga.get(k) != gb.get(k))
            changed += names
            lines.append("  differs: %s: %d of %d functions (%s%s)" % (n, len(names), len(set(ga) | set(gb)),
                                                                     ", ".join(names[:show]), " ..." if len(names) > show else ""))
        else:
            lines.append("  differs: " + n)
    if changed:
        lines.append("functions that differ: %d" % len(set(changed)))
    return not (differ or only_a or only_b), lines


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="what", required=True)
    pl = sub.add_parser("lift", help="this checkout's translation of the game")
    pl.add_argument("--out")
    pl.add_argument("--exefs")
    pl.add_argument("--checkout", help="the checkout lifted (default: this one)")
    pc = sub.add_parser("compare", help="two translations, byte for byte")
    pc.add_argument("a")
    pc.add_argument("b")
    args = p.parse_args(argv)
    if args.what == "lift":
        return lift(args)
    for d in (args.a, args.b):
        if not os.path.isdir(os.path.join(d, "sa")):
            sys.exit("lift_parity: %s holds no translation (no sa/ folder)" % d)
    same, lines = compare(args.a, args.b)
    print("\n".join(lines))
    print("the same" if same else "not the same")
    return 0 if same else 1


if __name__ == "__main__":
    sys.exit(main())
