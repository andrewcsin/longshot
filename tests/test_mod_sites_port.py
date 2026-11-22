"""`longshot-mod sites port` (nx2/mod_sites_port.py, assets/modding/packages/mod-tools/lib/sites.js; assets/modding/docs/tools.md): a mod's
own hook sites found again in another build's image, on two images made here from made-up instruction words (no game
data): a site found once and written into its builds, one found several times (and, with --from, the longer signature
that makes it unique), one not there, a guard that differs, and a builds entry that picks among several places. With Node
22 or later on the PATH, the same through the longshot-mod command.

    python -I tests/test_mod_sites_port.py
"""
import json
import random
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import mod_sites_port as port  # noqa: E402

BASE = 0x80000000
TEXT = 0x80004000
OLD = "1" * 40
NEW = "2" * 40

SIG_A = [0xa9bf7bfd, 0x910003fd, 0xf9400008]   # (made up: three words the filler never makes)
SIG_B = [0xb9000001, 0xb9000402]
SIG_C = [0xd503201f, 0xd65f03c0, 0x12345678]
TAIL_B = [0x52800020, 0x52800041, 0x52800062]


def make_image(folder, build_id, placed, words=4096, seed=1):
    """An image folder (image.json, image.bin) whose main's .text is filler words with `placed` ({word index: [words]})"""
    rnd = random.Random(seed)
    code = [rnd.randrange(0x1000_0000, 0x7fff_ffff) | 1 for _ in range(words)]   # (odd, below 0x80000000: none of ours)
    for at, ws in placed.items():
        code[at:at + len(ws)] = ws
    folder.mkdir(parents=True, exist_ok=True)
    blob = bytes(TEXT - BASE) + b"".join(w.to_bytes(4, "little") for w in code)
    (folder / "image.bin").write_bytes(blob)
    (folder / "image.json").write_text(json.dumps({"base": BASE, "modules": [
        {"name": "main", "build_id": build_id.upper(), "segments": [{"name": ".text", "addr": TEXT, "size": 4 * words}]}]}))
    return folder


def sig(words):
    return " ".join("%08x" % w for w in words)


def table(sites):
    out = ["format = 1", ""]
    for s in sites:
        out += ["[[site]]", 'name = "%s"' % s["name"], 'doc = "made up"', 'at = "entry"',
                "signature_offset = %d" % s.get("offset", 0), 'signature = "%s"' % s["signature"], 'shape = "event"',
                'thread = "serial"', 'args = ["x0:ptr:self"]']
        if "guards" in s:
            out.append("guards = [%s]" % ", ".join('{ offset = %d, signature = "%s" }' % g for g in s["guards"]))
        if "builds" in s:
            out.append("builds = { %s }" % ", ".join('%s = "%s"' % kv for kv in s["builds"].items()))
        out.append("")
    return "\n".join(out)


def fn(index, offset=0):
    return "f_%08x" % (TEXT + 4 * index - offset)


def main():
    failures = []

    def need(ok, what):
        if not ok:
            failures.append(what)

    work = Path(tempfile.mkdtemp(prefix="sites-port-"))
    try:
        # the old build: each site once. The new: A moved, B twice (the tail after it in the old tells them apart, at
        # 900), C gone, D's guard changed, E twice with builds naming one
        old = make_image(work / "old" / "sa" / "image", OLD, {
            100: SIG_A, 200: SIG_B + TAIL_B, 300: SIG_C, 400: [0xaa000001, 0xaa000002, 0xaa000003], 500: [0xaa000009, 0xaa00000a]})
        new = make_image(work / "new", NEW, {
            120: SIG_A, 700: SIG_B + [0x52800020, 0x99999999], 900: SIG_B + TAIL_B,
            410: [0xaa000001, 0xaa000002, 0xaa000004], 600: [0xaa000009, 0xaa00000a], 650: [0xaa000009, 0xaa00000a]})
        mod = work / "mod"
        mod.mkdir()
        rows = [
            {"name": "alpha", "signature": sig(SIG_A), "builds": {OLD: fn(100)}},
            {"name": "beta", "signature": sig(SIG_B), "offset": 8},
            {"name": "gamma", "signature": sig(SIG_C)},
            {"name": "delta", "signature": "aa000001 aa000002", "guards": [(8, "aa000003")]},
            {"name": "epsilon", "signature": "aa000009 aa00000a", "builds": {NEW: fn(650)}},
        ]
        (mod / "sites.toml").write_text(table(rows), encoding="utf-8")
        (mod / "mod.json").write_text(json.dumps({"id": "mooki/sites", "permissions": ["hooks.unsafe"]}))

        sites = port.read_table((mod / "sites.toml").read_text(encoding="utf-8"))
        need([s.name for s, _ in sites] == ["alpha", "beta", "gamma", "delta", "epsilon"], "the table's sites are read")
        # (read by nx2/mod_sites.py, as the build reads it: the mods' rules too, not only the format)
        try:
            port.read_table(table([rows[0]]).replace('at = "entry"', 'at = "entry"\nfunction = "f_80000000"'))
            need(False, "a mod's site naming its function (the engine's way) is refused")
        except port.PortError as e:
            need("names its function per build" in str(e), "a mod's site naming its function is refused for the mods' "
                 "rules: %s" % e)
        to_image = port.load_image(str(new))
        need(to_image[2] == NEW, "the build id is read in lower case")
        from_image = port.load_image(str(work / "old"))   # (a work folder: its sa/image)
        res = {r["name"]: r for r in port.port(sites, to_image, from_image)}
        need(res["alpha"]["ok"] and res["alpha"]["function"] == fn(120), "alpha found once, where it moved: %r" % res["alpha"])
        need(not res["beta"]["ok"] and "2 times" in res["beta"]["why"], "beta found twice needs a person: %r" % res["beta"])
        sug = res["beta"]["suggest"]
        need(sug is not None and sug["function"] == fn(900, 8) and sug["signature"].startswith(sig(SIG_B) + " 52800020 52800041"),
             "beta: --from offers the longer signature that finds it once: %r" % sug)
        need(not res["gamma"]["ok"] and "not in this build" in res["gamma"]["why"] and res["gamma"]["suggest"] is None,
             "gamma, gone, needs a person: %r" % res["gamma"])
        need(not res["delta"]["ok"] and "guard" in res["delta"]["why"], "delta's guard differs: %r" % res["delta"])
        need(res["epsilon"]["ok"] and res["epsilon"]["function"] == fn(650), "epsilon: builds picks among two: %r" % res["epsilon"])

        # --write: alpha's builds gets the new build beside the old; nothing else changes
        r = subprocess.run([sys.executable, "-I", str(ROOT / "nx2" / "mod_sites_port.py"), str(mod), "--to", str(new),
                            "--from", str(work / "old"), "--write"], capture_output=True, text=True, encoding="utf-8")
        need(r.returncode == 1, "some sites need a person: exit 1 (%d)\n%s%s" % (r.returncode, r.stdout, r.stderr))
        need("needs a person  beta" in r.stdout and "a longer signature finds it once" in r.stdout, "the report:\n" + r.stdout)
        text = (mod / "sites.toml").read_text(encoding="utf-8")
        again = {s.name: b for s, b in port.read_table(text)}
        need(again["alpha"] == {OLD: fn(100), NEW: fn(120)}, "alpha's builds has both builds: %r" % again["alpha"])
        need(again["epsilon"] == {NEW: fn(650)}, "epsilon's builds as it was: %r" % again["epsilon"])
        need(again["beta"] == {} and again["gamma"] == {}, "the sites not found are not written")
        # a site with no builds gets a line
        new_text, left = port.write_builds(table([{"name": "zeta", "signature": sig(SIG_A)}]),
                                           [{"name": "zeta", "ok": True, "function": fn(120)}], NEW)
        need(not left and 'builds = { %s = "%s" }' % (NEW, fn(120)) in new_text, "a builds line is added:\n" + new_text)

        # the JSON, and everything found: exit 0
        only = work / "only"
        only.mkdir()
        (only / "sites.toml").write_text(table([rows[0]]), encoding="utf-8")
        r = subprocess.run([sys.executable, "-I", str(ROOT / "nx2" / "mod_sites_port.py"), str(only), "--to", str(new), "--json"],
                           capture_output=True, text=True, encoding="utf-8")
        need(r.returncode == 0 and json.loads(r.stdout)["sites"][0]["function"] == fn(120), "--json:\n%s%s" % (r.stdout, r.stderr))
        r = subprocess.run([sys.executable, "-I", str(ROOT / "nx2" / "mod_sites_port.py"), str(only), "--to", str(work / "none")],
                           capture_output=True, text=True, encoding="utf-8")
        need(r.returncode == 2 and "no image here" in r.stderr, "no image: exit 2 and why:\n" + r.stderr)

        # through longshot-mod
        node = shutil.which("node")
        if node:
            v = subprocess.run([node, "--version"], capture_output=True, text=True).stdout.strip()
            if int(v.lstrip("v").split(".")[0] or 0) >= 22:
                tool = str(ROOT / "assets" / "modding" / "packages" / "mod-tools" / "bin" / "longshot-mod.js")
                env = dict(__import__("os").environ, LONGSHOT_PYTHON=sys.executable)
                r = subprocess.run([node, tool, "sites", "port", str(only), "--to", str(new), "--longshot", str(ROOT)],
                                   capture_output=True, text=True, encoding="utf-8", env=env)
                need(r.returncode == 0 and "found  alpha: %s" % fn(120) in r.stdout, "longshot-mod sites port:\n%s%s" % (r.stdout, r.stderr))
                r = subprocess.run([node, tool, "sites", "port", str(only)], capture_output=True, text=True, encoding="utf-8", env=env)
                need(r.returncode == 2 and "--to <image>" in r.stdout + r.stderr, "no --to: exit 2:\n%s%s" % (r.stdout, r.stderr))
            else:
                print("SKIP: node %s is older than 22: longshot-mod sites port not run" % v)
        else:
            print("SKIP: no node: longshot-mod sites port not run")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    if failures:
        print("FAIL:\n  " + "\n  ".join(failures))
        sys.exit(1)
    print("PASS: sites port finds a mod's sites in another build, and says which need a person")


if __name__ == "__main__":
    main()
