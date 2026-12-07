"""Two draw-tuple censuses compared (RX_VK_CENSUS, gpu/vk/census.h): per recording site path, the distinct tuple hashes
each run drew (Jaccard, missing from B, extra in B) and the draws per window (B's over A's), judged against a floor pair's
spread: two runs of one build, which are never frame-identical.

    python scripts/profiling/draw_census.py A B [--floor C D] [--slack 0.05] [--names FILE] [--all]

A run is a census file, or a run folder holding census.txt. A folder with marks.json ({scene: {"from": present, "to":
present}}, as the route drivers write it) is split into its scenes: a scene takes the windows (300 presents each) wholly
inside its presents; otherwise the whole run is one scene. Per scene it prints the paths (outermost site first, their
draws per window in A) and then `equal within floor`, or the first divergent path (outermost first) and why. A path
diverges when its Jaccard falls below the floor pair's by more than the slack, or its count ratio's distance from 1 passes
the floor pair's by more than the slack; a path drawn in one run only diverges unless the floor pair also has it in one
only. With no floor the slack alone is the spread. --names: a TSV of <hex site> <name> lines, to name the sites (game
knowledge: keep it out of the repo). Exit status 1 when a scene diverges.
"""
import argparse
import json
import math
import os
import sys

WINDOW = 300


_loaded = {}


def load(run):
    """{scene: {path: {hash: draws per window}}} (a run read once however often it is named)"""
    path = os.path.join(run, "census.txt") if os.path.isdir(run) else run
    key = os.path.abspath(path)
    if key in _loaded:
        return _loaded[key]
    spans = None
    marks = os.path.join(os.path.dirname(path), "marks.json")
    if os.path.isfile(marks):
        with open(marks, encoding="utf-8") as f:
            spans = json.load(f) or None

    def scene_of(w):
        if spans is None:
            return "run"
        for name, s in spans.items():
            if (w - 1) * WINDOW >= s["from"] and w * WINDOW <= s["to"]:
                return name
        return None
    sums, windows = {}, {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            parts = line.split()
            if len(parts) != 4:
                continue
            w = int(parts[0])
            scene = scene_of(w)
            if scene is None:
                continue
            windows.setdefault(scene, set()).add(w)
            into = sums.setdefault(scene, {}).setdefault(parts[1], {})
            h = int(parts[2], 16)
            into[h] = into.get(h, 0) + int(parts[3])
    out = {}
    for scene, paths in sums.items():
        k = len(windows[scene])
        out[scene] = {p: {h: n / k for h, n in hashes.items()} for p, hashes in paths.items()}
    for name in spans or ():
        out.setdefault(name, {})
    _loaded[key] = out
    return out


def compare(a, b):
    """{path: (jaccard, missing from b, extra in b, b's draws over a's, a's draws, in a, in b)}"""
    out = {}
    for p in set(a) | set(b):
        ha, hb = a.get(p, {}), b.get(p, {})
        sa, sb = set(ha), set(hb)
        union = sa | sb
        na, nb = sum(ha.values()), sum(hb.values())
        jac = len(sa & sb) / len(union) if union else 1.0
        ratio = nb / na if na else (1.0 if not nb else math.inf)
        out[p] = (jac, len(sa - sb), len(sb - sa), ratio, na, bool(ha), bool(hb))
    return out


def path_key(p):
    return (0, ()) if p == "-" else (p.count("<") + 1, tuple(int(s, 16) for s in p.split("<")))


def named(p, names):
    return "-" if p == "-" else "<".join(names.get(s, s) for s in p.split("<"))


def verdict(ab, floor, slack):
    """(path, why) of the first divergent path, outermost first; None when every path is within the floor"""
    for p in sorted(ab, key=path_key):
        jac, _, _, ratio, _, in_a, in_b = ab[p]
        f = floor.get(p) if floor is not None else None
        if in_a != in_b:
            if f is None or f[5] == f[6]:
                return p, "drawn in %s only" % ("A" if in_a else "B")
            continue
        f_jac = f[0] if f else 1.0
        f_dev = abs(f[3] - 1) if f and f[5] and f[6] else 0.0
        if jac < f_jac - slack:
            return p, "Jaccard %.3f, the floor's %.3f" % (jac, f_jac)
        if abs(ratio - 1) > f_dev + slack:
            return p, "draws B/A %.3f, the floor's %.3f" % (ratio, f[3] if f else 1.0)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--floor", nargs=2, metavar=("C", "D"), help="two runs of one build: the spread allowed")
    ap.add_argument("--slack", type=float, default=0.05, help="allowed beyond the floor's spread (default 0.05)")
    ap.add_argument("--names", help="TSV of <hex site> <name>")
    ap.add_argument("--all", action="store_true", help="every path, not only the 25 most drawn")
    args = ap.parse_args()
    names = {}
    if args.names:
        with open(args.names, encoding="utf-8") as f:
            for line in f:
                parts = line.rstrip("\n").split("\t")
                if len(parts) >= 2 and not line.startswith("#"):
                    names[parts[0].lower().removeprefix("0x")] = parts[1]
    a, b = load(args.a), load(args.b)
    c, d = (load(args.floor[0]), load(args.floor[1])) if args.floor else (None, None)
    diverged = False
    for scene in sorted(set(a) | set(b)):
        if scene not in a or scene not in b:
            print("%s: in one run only" % scene)
            diverged = True
            continue
        ab = compare(a[scene], b[scene])
        floor = compare(c.get(scene, {}), d.get(scene, {})) if c is not None else None
        print("== %s: %d paths" % (scene, len(ab)))
        print("  %-48s %10s %7s %7s %6s %8s %7s %8s" % ("path", "draws/win", "jaccard", "missing", "extra", "B/A",
                                                       "floor J", "floor B/A"))
        shown = sorted(ab, key=lambda p: -ab[p][4])
        for p in shown if args.all else shown[:25]:
            jac, miss, extra, ratio, na, _, _ = ab[p]
            f = floor.get(p) if floor is not None else None
            print("  %-48s %10.1f %7.3f %7d %6d %8.3f %7s %8s" % (
                named(p, names)[:48], na, jac, miss, extra, ratio, "%.3f" % f[0] if f else "-", "%.3f" % f[3] if f else "-"))
        v = verdict(ab, floor, args.slack)
        if v is None:
            print("%s: equal within floor" % scene)
        else:
            diverged = True
            print("%s: first divergent path %s: %s" % (scene, named(v[0], names), v[1]))
    sys.exit(1 if diverged else 0)


if __name__ == "__main__":
    main()
