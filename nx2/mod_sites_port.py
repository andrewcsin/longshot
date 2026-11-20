"""(longshot) A mod's own hook sites found again in another game build (Modding API spec 8.3, 13: `longshot-mod sites port`;
docs/modding/tools.md). Reads the mod's sites.toml (the unsafe tier's table: rows in the format of the game's own,
nx2/hooks.py, each with an optional `builds` table of build id -> the function's name there), finds each site's signature in
the --to build's image, and says per site:

  - found: its signature is there exactly once (or `builds` names the place among several), its guards hold: the function's
    name in that build, which --write puts into the site's `builds`;
  - needs a person: not there, or there several times. With --from (the image of a build the site is known in), a longer
    signature is offered where one makes it unique: the words that follow the site in the old build, up to the format's 16.

Nothing leaves the PC: the images are the lift's own (<work>/sa/image: image.json and image.bin, made from the player's
dump), read here and nowhere else; only what the table already holds (names, an offset, masked words) is printed or
written.

    python -I nx2/mod_sites_port.py <mod folder> --to <image or work folder> [--from <image or work folder>] [--write]

The table is read by nx2/mod_sites.py's parse_mod_table when that module is here (the unsafe tier's branch, mods/unsafe),
else by the same steps on nx2/hooks.py's check_site (read_table below): a copy of mod_sites.check_mod_site's format part,
without its mods' rules, to be dropped when the two branches join.
"""
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import hooks  # noqa: E402

try:
    import mod_sites  # noqa: E402  (the unsafe tier's reader, when its branch is here)
except ImportError:
    mod_sites = None

TABLE = "sites.toml"


class PortError(ValueError):
    """A table or an image this cannot read: the message says which and why"""


def read_table(text, where=TABLE):
    """[(Site, {build id: function name})] of a mod's sites.toml, in order"""
    if mod_sites is not None:
        try:
            return mod_sites.parse_mod_table(text, where)
        except mod_sites.ModTableError as e:
            raise PortError(str(e)) from None
    if hooks.tomllib is None:
        raise PortError("%s: reading it needs Python 3.11 or newer (tomllib)" % where)
    try:
        doc = hooks.tomllib.loads(text)
    except hooks.tomllib.TOMLDecodeError as e:
        raise PortError("%s: not TOML: %s" % (where, e)) from None
    rows = doc.get("site", [])
    if not isinstance(rows, list) or not rows:
        raise PortError("%s: no [[site]] rows" % where)
    out = []
    for i, raw in enumerate(rows):
        label = raw.get("name") if isinstance(raw, dict) and isinstance(raw.get("name"), str) else "#%d" % (i + 1)
        if not isinstance(raw, dict):
            raise PortError("%s: site %s: a site is a table" % (where, label))
        builds = raw.get("builds", {})
        if not isinstance(builds, dict) or not all(
                isinstance(b, str) and hooks.BUILD.match(b) and isinstance(f, str) and hooks.FUNCTION.match(f)
                for b, f in builds.items()):
            raise PortError("%s: site %s: builds: a table of build ids (40 lower-case hex digits) and the function's name "
                            "in each (\"f_80b1e140\")" % (where, label))
        plain = {k: v for k, v in raw.items() if k != "builds"}
        plain["function"] = "f_00000000"   # (its own: found by the signature)
        if raw.get("rule") is not None:
            plain.setdefault("value", "modsite")
        try:
            site = hooks.check_site(plain)
        except ValueError as e:
            raise PortError("%s: site %s: %s" % (where, label, e)) from None
        site.function = None
        out.append((site, dict(builds)))
    return out


def image_dir(path):
    """The folder with image.json and image.bin: path itself, or <path>/sa/image of a lift's work folder"""
    for p in (path, os.path.join(path, "sa", "image")):
        if os.path.isfile(os.path.join(p, "image.json")) and os.path.isfile(os.path.join(p, "image.bin")):
            return p
    raise PortError("%s: no image here (image.json and image.bin of a lift: <work>/sa/image)" % path)


def load_image(path):
    """(words of main's code, its first address, its build id) of the image at path"""
    d = image_dir(path)
    try:
        with open(os.path.join(d, "image.json"), encoding="utf-8") as f:
            meta = json.load(f)
        main_mod = next(m for m in meta["modules"] if m["name"] == "main")
        text = next(s for s in main_mod["segments"] if s["name"] == ".text")
        with open(os.path.join(d, "image.bin"), "rb") as f:
            f.seek(text["addr"] - meta["base"])
            code = f.read(text["size"])
    except (OSError, ValueError, KeyError, StopIteration) as e:
        raise PortError("%s: not an image this can read (%s)" % (d, e)) from None
    if len(code) != text["size"]:
        raise PortError("%s: image.bin is shorter than its main's code" % d)
    return hooks.words_of(code), text["addr"], str(main_mod.get("build_id", "")).lower()[:40]


def _word(code, base, addr):
    i = (addr - base) // 4
    return int(code[i]) if not isinstance(code, (bytes, bytearray, memoryview)) else \
        int.from_bytes(code[4 * i:4 * i + 4], "little")


def _count(code, base):
    return len(code) if not isinstance(code, (bytes, bytearray, memoryview)) else len(code) // 4


def place_in(site, builds, code, base, build_id):
    """(the signature's address, why not): the one place of the site's signature in code, or the one `builds` names"""
    hits = hooks.find(site.signature, code, base)
    named = builds.get(build_id)
    want = int(named[2:], 16) + site.signature_offset if named else None
    if want is not None and want in hits:
        at = want
    elif len(hits) == 1 and want is None:
        at = hits[0]
    elif len(hits) == 1:
        return None, "its signature finds f_%08x, its builds name %s for this build" % (hits[0] - site.signature_offset, named)
    elif not hits:
        return None, "its signature is not in this build's code"
    else:
        return None, "its signature is in this build's code %s%d times (%s)" % (
            "at least " if len(hits) >= 8 else "", len(hits), ", ".join("f_%08x" % (h - site.signature_offset) for h in hits[:4]))
    entry = at - site.signature_offset
    off = next((off for off, w in (site.guards or ()) if not hooks.matches(w, code, base, entry + off)), None)
    if off is not None:
        return None, "found at f_%08x, but its guard at +%#x of the function differs" % (entry, off)
    return at, ""


def longer_signature(site, at_old, old, old_base, new, new_base):
    """A signature that finds the site once in new: the site's own words, then the words after them in old, exactly, up to
    hooks.MAX_WORDS; None when none does"""
    words = list(site.signature)
    n = _count(old, old_base)
    i = (at_old - old_base) // 4 + len(words)
    while len(words) < hooks.MAX_WORDS and i < n:
        words.append((_word(old, old_base, old_base + 4 * i), 0xffffffff))
        i += 1
        hits = hooks.find(tuple(words), new, new_base)
        if len(hits) == 1:
            return hooks.format_signature(words), hits[0]
        if not hits:
            return None
    return None


def port(sites, to_image, from_image=None):
    """[{name, ok, function, why, suggest}] for each site, found in to_image ((code, base, build id) of load_image)"""
    code, base, build_id = to_image
    out = []
    for s, builds in sites:
        r = {"name": s.name, "ok": False, "function": None, "why": "", "suggest": None}
        at, why = place_in(s, builds, code, base, build_id)
        if at is not None:
            r["ok"], r["function"] = True, "f_%08x" % (at - s.signature_offset)
        else:
            r["why"] = why
            if from_image is not None:
                old, old_base, old_id = from_image
                at_old, why_old = place_in(s, builds, old, old_base, old_id)
                if at_old is None:
                    r["why"] += "; and in the --from build (%s) too: %s" % (old_id or "?", why_old)
                else:
                    longer = longer_signature(s, at_old, old, old_base, code, base)
                    if longer:
                        r["suggest"] = {"signature": longer[0], "function": "f_%08x" % (longer[1] - s.signature_offset)}
        out.append(r)
    return out


def write_builds(text, results, build_id):
    """sites.toml's text with each found site's builds holding build_id; (text, [names not written: no inline builds])"""
    blocks = re.split(r"(?m)^(?=\[\[site\]\])", text)
    found = {r["name"]: r["function"] for r in results if r["ok"]}
    left = []
    for k, b in enumerate(blocks):
        m = re.search(r'(?m)^name\s*=\s*"([^"]+)"', b)
        if not m or m.group(1) not in found:
            continue
        name = m.group(1)
        fn = found[name]
        entry = '%s = "%s"' % (build_id, fn)
        bm = re.search(r"(?m)^builds\s*=\s*\{([^}\n]*)\}", b)
        if bm:
            inner = bm.group(1)
            key = re.compile(r"((?:^|[\s,])\"?%s\"?\s*=\s*)\"[^\"]*\"" % build_id)
            if key.search(inner):
                inner = key.sub(lambda mm: mm.group(1) + '"%s"' % fn, inner)
            else:
                inner = " %s%s " % (inner.strip() + ", " if inner.strip() else "", entry)
            b = b[:bm.start(1)] + inner + b[bm.end(1):]
        elif re.search(r"(?m)^\[site\.builds\]", b) or re.search(r"(?m)^builds\s*=", b):
            left.append(name)
            continue
        else:
            sm = re.search(r"(?m)^signature\s*=.*$", b)
            if not sm:
                left.append(name)
                continue
            b = b[:sm.end()] + "\nbuilds = { %s }" % entry + b[sm.end():]
        blocks[k] = b
    return "".join(blocks), left


def main(argv=None):
    import argparse
    p = argparse.ArgumentParser(description="A mod's hook sites found again in another game build (spec 8.3)")
    p.add_argument("mod", help="the mod's folder, with sites.toml")
    p.add_argument("--to", required=True, help="the image of the build to port to (a lift's <work>/sa/image, or <work>)")
    p.add_argument("--from", dest="frm", help="the image of a build the sites are known in: offers longer signatures")
    p.add_argument("--write", action="store_true", help="put each found site's function into its builds in sites.toml")
    p.add_argument("--json", action="store_true", help="the results as JSON")
    a = p.parse_args(argv)
    table = os.path.join(a.mod, TABLE)
    try:
        with open(table, encoding="utf-8") as f:
            text = f.read()
        sites = read_table(text, table)
        to_image = load_image(a.to)
        from_image = load_image(a.frm) if a.frm else None
    except OSError as e:
        print("sites port: %s" % e, file=sys.stderr)
        return 2
    except PortError as e:
        print("sites port: %s" % e, file=sys.stderr)
        return 2
    results = port(sites, to_image, from_image)
    to_id = to_image[2]
    if a.json:
        print(json.dumps({"build": to_id, "sites": results}, indent=2))
    else:
        print("sites port: %d site(s) of %s in build %s" % (len(results), table, to_id or "(no build id)"))
        for r in results:
            if r["ok"]:
                print("  found  %s: %s" % (r["name"], r["function"]))
            else:
                print("  needs a person  %s: %s" % (r["name"], r["why"]))
                if r["suggest"]:
                    print("    a longer signature finds it once (%s): signature = \"%s\"" % (
                        r["suggest"]["function"], r["suggest"]["signature"]))
    if a.write and to_id and hooks.BUILD.match(to_id):
        new, left = write_builds(text, results, to_id)
        if new != text:
            with open(table, "w", encoding="utf-8", newline="\n") as f:
                f.write(new)
            print("sites port: %s: builds has %s for each site found" % (table, to_id))
        for name in left:
            print("sites port: %s: its builds is not an inline table: add %s = \"...\" by hand" % (name, to_id))
    elif a.write:
        print("sites port: the --to image has no build id: nothing written", file=sys.stderr)
    return 0 if all(r["ok"] for r in results) else 1


if __name__ == "__main__":
    sys.exit(main())
