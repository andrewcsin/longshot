"""The helper of scripts/map_lights_check.ps1 (the in-game check of the map-lights feed): reads the game's lamp list back through the control bridge,
looks in a run's log for what the feed and the game said, and compares the runs. It starts no game and uses no GPU; it only talks to one that is running
(`lamps`) or reads files. Needs numpy and PIL (the launcher's Python has them).

    python -I scripts/map_lights_check.py lamps --run <run folder> --out <json>        (the game running with HOS_CONTROL_MEM=ro)
    python -I scripts/map_lights_check.py log   --run <run folder> --on|--off --out <json>
    python -I scripts/map_lights_check.py build --run <run folder> --head <commit>   (the harness proof: the log's first line names this commit; exit 1 if not)
    python -I scripts/map_lights_check.py pos --run <run folder>                       (Link's position from the bridge's status: x y z)
    python -I scripts/map_lights_check.py add-light --maps <folder> --scene <name> --at x y z   (a point light of ours added to the scene's file: the edit of check b)
    python -I scripts/map_lights_check.py compare --expect <expect.json> --a1 <name> --a2 <name> --b <name> --runs <prefix>

`compare` takes the runs by the names the script gave them (<prefix>-<name>: the run folder, <prefix>-<name>-shots: its pictures, lamps.json and log.json
beside them) and prints one line a check, `PASS` or `FAIL`; it exits 1 when one fails.

The lamp list (docs/development.md; the study's notes): the lit programs read it from a storage block of 98,368 bytes, a header of four words (records in use,
0, capacity 1024, 0) and 1024 records of 96 bytes: word 0 the type (0 point, 1 spot, 2 sphere, 5 skip, 100 the fairy, 102 and 202 other), words 4 to 6 the colour,
7 one over the range, 8 to 10 the position in the world. It is found by that shape in the pools the renderer imported (the log's `imported ... as 0x..0x..`
lines), because the address differs between runs.
"""
import argparse
import base64
import glob
import json
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def lamps(run, out):
    sys.path.insert(0, HERE)
    sys.dont_write_bytecode = True
    import numpy as np
    import longshot_ctl as lc
    log = open(os.path.join(run, "log.txt"), "r", errors="replace").read()
    ranges = sorted({(int(m.group(1), 16), int(m.group(2), 16)) for m in re.finditer(r"imported in [^\r\n]* as (0x[0-9a-f]+)\.\.(0x[0-9a-f]+)", log)})
    merged = []
    for lo, hi in ranges:
        if merged and lo <= merged[-1][1]:
            merged[-1][1] = max(merged[-1][1], hi)
        else:
            merged.append([lo, hi])
    b = lc.Session(run).connect()

    def rd(addr, size):
        return base64.b64decode(lc.check(b.request("mem_read", addr=addr, size=size, format="base64", reply_timeout=30))["data"])

    cands = [int(m.group(1), 16) for m in re.finditer(r"vk: peek \w+ sb\d+ \(c0\+0x520[^)]*\) addr (0x[0-9a-f]+) size 0x18040", log)]   # (not relied on)
    try:
        for lo, hi in merged:
            at = lo
            while at < hi:
                n = min(1 << 20, hi - at)
                try:
                    data = rd(at, n)
                except Exception:
                    at += n
                    continue
                w = np.frombuffer(data[:len(data) & ~3], dtype="<u4")
                if len(w) > 8:
                    ok = (w[:-5] >= 1) & (w[:-5] <= 1024) & (w[1:-4] == 0) & (w[2:-3] == 1024) & (w[3:-2] == 0) & np.isin(w[4:-1], [0, 1, 2, 5, 100, 102, 202])
                    cands += [at + int(k) * 4 for k in np.nonzero(ok)[0][:8]]
                at += n - 64 if n == (1 << 20) else n
        found = []
        for addr in list(dict.fromkeys(cands))[:12]:
            try:
                data = rd(addr, 0x18040)
            except Exception:
                continue
            head = struct.unpack_from("<4I", data, 0)
            if not (head[1] == 0 and head[2] == 1024 and head[3] == 0 and 1 <= head[0] <= 1024):
                continue
            recs = []
            for r in range(head[0]):
                u = struct.unpack_from("<24I", data, 16 + 96 * r)
                f = struct.unpack_from("<24f", data, 16 + 96 * r)
                recs.append({"type": u[0], "colour": list(f[4:7]), "inv_range": f[7], "at": list(f[8:11]), "cos_inner": f[11], "cos_outer": f[15], "direction": list(f[16:19])})
            found.append({"addr": hex(addr), "count": head[0], "records": recs, "at": addr})
    finally:
        b.close()
    # (two buffers 0x18040 apart are the lamp list; other blocks have the same shape: take the pair)
    for x in found:
        x["pair"] = any(abs(x["at"] - y["at"]) == 0x18040 for y in found)
    json.dump({"lists": found}, open(out, "w"), indent=1)
    print("lamp lists found: %d%s" % (len(found), "".join("; %s count %d" % (x["addr"], x["count"]) for x in found)))
    return 0 if found else 1


def build_line(run, head):
    for line in open(os.path.join(run, "log.txt"), "r", errors="replace"):
        if "longshot v" in line:
            ok = ("-g" + head) in line
            print(("the log names this commit: " if ok else "THE LOG NAMES ANOTHER BUILD: ") + line.strip())
            return 0 if ok else 1
    print("no build line in the log")
    return 1


def link_pos(run):
    sys.path.insert(0, HERE)
    sys.dont_write_bytecode = True
    import subprocess
    r = subprocess.run([sys.executable, "-I", os.path.join(HERE, "longshot_ctl.py"), "--run", run, "--json", "status"], capture_output=True, text=True)

    def find(o):
        if isinstance(o, dict):
            if isinstance(o.get("pos"), list) and len(o["pos"]) == 3:
                return o["pos"]
            for v in o.values():
                got = find(v)
                if got:
                    return got
        return None

    for line in reversed(r.stdout.splitlines()):
        try:
            got = find(json.loads(line))
        except ValueError:
            continue
        if got:
            return [float(x) for x in got]
    return None


def add_light(maps, scene, at):
    path = os.path.join(maps, scene + ".json")
    doc = json.load(open(path))
    n = 1 + max([int(l["id"][1:]) for l in doc["lights"] if l["id"][1:].isdigit()] + [0])
    doc["lights"].append({"id": "u%d" % n, "kind": "point", "label": "added while the game ran", "enabled": True, "fixed": {"to": "world"}, "position": at, "direction": [0, -1, 0],
                          "color": [1, 0.5, 0], "intensity": 200, "range": 3, "radius": 0.22, "inner": 20, "outer": 40, "extent": [1, 1], "roll": 0, "condition": ""})
    json.dump(doc, open(path, "w"), indent=2)
    print("added u%d at %s to %s" % (n, at, path))
    return 0


def log_check(run, on, out):
    text = open(os.path.join(run, "log.txt"), "r", errors="replace").read()
    feed = [l for l in text.splitlines() if "map lights:" in l]
    opened = sorted({m.group(1) for m in re.finditer(r"fs: OpenFile\(content:/([^)]*)\)", text)})
    ours = [o for o in opened if "ML_" in o or "_ML" in o]
    served = [l for l in feed if "bytes" in l and "->" in l]
    res = {"feed_lines": feed, "served_lines": served, "game_opened_ours": ours, "fatal": [l for l in text.splitlines() if re.search(r"fatal|device lost|VK_ERROR_DEVICE_LOST", l, re.I)]}
    json.dump(res, open(out, "w"), indent=1)
    print("feed lines %d, served %d, opened by the game and named by us %d, fatal lines %d" % (len(feed), len(served), len(ours), len(res["fatal"])))
    if not on:
        return 0 if not feed else 1
    summary = [l for l in feed if "scenes of the game" in l]
    print("the feed's start summary line: %s" % ("present" if summary else "MISSING"))
    return 0 if summary and served and not res["fatal"] else 1


def compare(expect, a1, a2, b, prefix):
    import numpy as np
    from PIL import Image
    ex = json.load(open(expect))
    bad = []

    def say(ok, what):
        print(("PASS " if ok else "FAIL ") + what)
        if not ok:
            bad.append(what)

    def lamp_lists(name):
        return json.load(open(prefix + "-" + name + "-shots/lamps.json"))["lists"]

    def only_pairs(ls):   # (the pair of buffers 0x18040 apart: from the addresses, for a list file made before the flag)
        addr = lambda x: x.get("at") or int(x["addr"], 16)
        return [x for x in ls if any(abs(addr(x) - addr(y)) == 0x18040 for y in ls)] or ls
    la1, la2, lb = only_pairs(lamp_lists(a1)), only_pairs(lamp_lists(a2)), only_pairs(lamp_lists(b))
    base = max(max(x["count"] for x in la1), max(x["count"] for x in la2))
    want = len(ex["lights"])
    say(max(x["count"] for x in lb) == base + want, "the lamp list has %d records more with the feed on: %d records against %d" % (want, max(x["count"] for x in lb), base))
    for lt in ex["lights"]:
        best = None
        for lst in lb:
            for r in lst["records"]:
                if r["type"] not in lt["types"]:
                    continue
                d = max(abs(r["at"][i] - lt["position"][i]) for i in range(3))
                if best is None or d < best[0]:
                    best = (d, r)
        say(best is not None and best[0] <= lt["tolerance_m"], "%s: a record of type %s within %.0f cm of its place: %s" % (
            lt["name"], "/".join(str(t) for t in lt["types"]), lt["tolerance_m"] * 100, "none" if best is None else "%.1f cm away, type %d, at %s" % (best[0] * 100, best[1]["type"], [round(x, 3) for x in best[1]["at"]])))
        if best is not None:
            c = best[1]["colour"]
            dom = c[lt["dominant_channel"]]
            others = max(abs(c[i]) for i in range(3) if i != lt["dominant_channel"])
            say(dom > 0 and dom >= lt["dominance"] * max(others, 1e-9), "%s: its colour is dominated by channel %d (%.3f against %.3f): %s" % (lt["name"], lt["dominant_channel"], dom, others, [round(x, 4) for x in c]))
            if best[1]["type"] == 1:
                say(best[1]["cos_outer"] > 0 and best[1]["cos_inner"] > best[1]["cos_outer"], "%s: its cone's cosines are %.3f (inner) and %.3f (outer)" % (lt["name"], best[1]["cos_inner"], best[1]["cos_outer"]))
    # the pictures: each run's six, averaged
    def pictures(name):
        fs = sorted(glob.glob(prefix + "-" + name + "-shots/a_*.png"))
        ims = [np.asarray(Image.open(f).convert("RGB"), dtype=np.float64) for f in fs]
        return np.mean(ims, axis=0) if ims else None

    ia1, ia2, ib = pictures(a1), pictures(a2), pictures(b)
    if ia1 is None or ia2 is None or ib is None:
        say(False, "the pictures are there (six a_*.png for each of the three runs)")
    else:
        def metric(img, box, kind):
            x0, y0, x1, y1 = box
            m = img[y0:y1, x0:x1].reshape(-1, 3).mean(axis=0)
            return m[0] - m[1] if kind == "red_minus_green" else m[2] - m[0]

        for key, reg in ex["regions"].items():
            m1, m2, mb = (metric(i, reg["box"], reg["channels"]) for i in (ia1, ia2, ib))
            floor, shift = abs(m1 - m2), mb - (m1 + m2) / 2
            say(shift >= reg["min_shift"] and shift >= ex["floor_factor"] * max(floor, 0.5),
                "%s (%s, %s): the shift with the feed on %+.2f, the A/A floor %.2f (%.2f and %.2f)" % (key, reg["name"], reg["channels"], shift, floor, m1, m2))
    rel = ex.get("reload")
    if rel:
        before = only_pairs(json.load(open(prefix + "-" + b + "-shots/lamps_back1.json"))["lists"])
        after = only_pairs(json.load(open(prefix + "-" + b + "-shots/lamps_back2.json"))["lists"])
        arrival = json.load(open(prefix + "-" + b + "-shots/arrival.json"))
        want = [arrival[0], arrival[1] + 1.5, arrival[2]]   # (the light the edit added: 1.5 m over the arrival point)

        def near(lists, pos):
            best = None
            for lst in lists:
                for r in lst["records"]:
                    if r["type"] in (0, 2):
                        d = max(abs(r["at"][i] - pos[i]) for i in range(3))
                        best = r if best is None or d < max(abs(best["at"][i] - pos[i]) for i in range(3)) else best
            return best, (None if best is None else max(abs(best["at"][i] - pos[i]) for i in range(3)))

        r0, d0 = near(before, want)
        say(r0 is None or d0 > 0.05, "after the first return to the map (before the edit) there is no record at the place of the light to come (%s)" % ("none near" if r0 is None else "%.2f m" % d0))
        r1, d1 = near(after, want)
        say(r1 is not None and d1 <= 0.05, "after the file was edited and the map loaded again a record is at the new light's place (%s)" % ("none" if r1 is None else "%.1f cm away, colour %s" % (d1 * 100, [round(x, 3) for x in r1["colour"]])))
        if r1 is not None:
            c = r1["colour"]
            say(c[0] > 0 and c[0] >= 1.3 * c[1] and c[1] >= 1.3 * c[2], "its colour is the orange of the edit: %s" % [round(x, 3) for x in c])
        lg2 = json.load(open(prefix + "-" + b + "-shots/log.json"))
        say(any("the scene file changed" in l for l in lg2["feed_lines"]), "the feed's log says the scene file changed and the files were made again")
    for name in (a1, a2):
        lg = json.load(open(prefix + "-" + name + "-shots/log.json"))
        say(not lg["feed_lines"], "the run %s (switch off) has no line of the feed" % name)
    lg = json.load(open(prefix + "-" + b + "-shots/log.json"))
    say(bool(lg["served_lines"]) and not lg["fatal"], "the run %s has a line for each file served (%d) and no fatal line" % (b, len(lg["served_lines"])))
    say(bool(lg["game_opened_ours"]), "the game opened a file under a new name of ours (the run's HOS_FS_TRACE lines): %s" % (lg["game_opened_ours"][:3],))
    print("%d checks failed" % len(bad))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    q = sub.add_parser("lamps")
    q.add_argument("--run", required=True)
    q.add_argument("--out", required=True)
    q = sub.add_parser("log")
    q.add_argument("--run", required=True)
    q.add_argument("--out", required=True)
    g = q.add_mutually_exclusive_group(required=True)
    g.add_argument("--on", action="store_true")
    g.add_argument("--off", action="store_true")
    q = sub.add_parser("build")
    q.add_argument("--run", required=True)
    q.add_argument("--head", required=True)
    q = sub.add_parser("pos")
    q.add_argument("--run", required=True)
    q = sub.add_parser("add-light")
    q.add_argument("--maps", required=True)
    q.add_argument("--scene", required=True)
    q.add_argument("--at", nargs=3, type=float, required=True)
    q = sub.add_parser("compare")
    for n in ("expect", "a1", "a2", "b", "runs"):
        q.add_argument("--" + n, required=True)
    a = ap.parse_args()
    if a.cmd == "lamps":
        return lamps(a.run, a.out)
    if a.cmd == "build":
        return build_line(a.run, a.head)
    if a.cmd == "pos":
        pos = link_pos(a.run)
        print(" ".join("%.3f" % x for x in pos) if pos else "none")
        return 0 if pos else 1
    if a.cmd == "add-light":
        return add_light(a.maps, a.scene, a.at)
    if a.cmd == "log":
        return log_check(a.run, a.on, a.out)
    return compare(a.expect, a.a1, a.a2, a.b, a.runs)


if __name__ == "__main__":
    sys.exit(main())
