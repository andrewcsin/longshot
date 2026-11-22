"""(longshot) The mods' own hook sites, the unsafe tier (Modding API spec 8.3, plan M11; assets/modding/docs/unsafe.md): a manifest
mod's sites.toml, rows in the format of the game's own table (nx2/hooks.py, docs/dev/reference/hooks.md), resolved by their
signatures when the game is built and hooked by the same compiler. Such a mod changes the game's code, so it is taken only as
the player accepted it: its code hash (host/mods.c code_hash, over its sites.toml) is the one mods-trust.json's "accepted" keeps
for it, as for an ExeFS patch (M0). It also holds the permission hooks.unsafe.

At the build (nx2/make_game.py): collect() finds the folders with mod.json and sites.toml under the mods folder, in the list's
order, and says which are taken; lift_env() hands the taken ones to the lift in a JSON file (OOT_MOD_SITES) whose hash is in
the lift's key (OOT_MOD_SITES_SHA1: their ids, hashes and tables, so a mod accepted, edited or moved in the list lifts again,
and none: no key, no file, the lift as without mods).

In the lift (nx2/lift.py, after the game's own sites: nx2/hooks.py apply): apply() checks each taken mod's table with the
mod's rules (check_mod_site, below), finds each site by its signature in main's code as the lift translates it, gives each a
slot of the host's (host/game/modsites.h: a flag, a value and the one callback hos_modsite_call, told the slot) and places it
with nx2/hooks.py place(). A mod is taken whole or not at all: one site that resolves zero or several times (and `builds`
does not settle it), or does not fit the lift, leaves every site of that mod out, and the mod "is not available for your game
version" (the spec: a hook is never placed by guess). That is the mod's, not the build's, failure: the build goes on. What
happened is written to mod_sites.txt in the image folder (write_list), which make_game.py puts into the game folder with the
rows of the mods it did not take; the game reads it (host/modapi/hooks.c) to know which of a mod's sites it was built with.

The mod's rules, on top of the format's (check_site), so that a mod's script is never called where it cannot be asked in
order (docs/dev/reference/hooks.md, who may change the outcome; the decision of 2026-11-19):

  - one file, format 1, each row both a definition and its place (the game's own tables keep those apart, host/game/sites.toml
    and each build's locations.toml; a mod's site is found by its words in any build, so its row is both);
  - no `function`, `value`, `kind` or `module`: a mod names no host value and no function of one build; no `point`, `in`,
    `fingerprint` or `require` (the game's tables' anchors and fingerprints): found by its signature. `builds` is an optional
    table of build id -> the function's name in that build ("f_80b1e140"): checked against the signature when the player's
    build is listed, and picking among several places when the signature alone is not unique;
  - the forms entry, return, after, before, branch and allow (replace and jump are the engine's: a script cannot do an
    instruction's work, and a jump's edge needs the lift's flags kept);
  - a worker site is an event (recorded, and told at the next frame's serial point) or an inline data rule (mul_f32 or
    scale_f32 over its slot's value, which hooks.setValue sets): never a filter, a branch, an allow or a can_return;
  - a site's arguments are named (they are its listener's fields), at most 8;
  - at most 32 sites a mod, 256 in all.

  python -I nx2/mod_sites.py <mod folder> [--image <work>/sa/image]   (a mod's table checked, and found in an image on this PC)
"""
import hashlib
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import hooks  # noqa: E402

TABLE = "sites.toml"
FORMAT = 1
ENV = "OOT_MOD_SITES"   # (the lift's: the JSON lift_env writes; OOT_MOD_SITES_SHA1, its key, is in the lift's key)
LIST_NAME = "mod_sites.txt"
LIST_HEADER = "# mod_sites.txt "
LIST_FORMAT = 1
MOD_FORMS = ("entry", "return", "after", "before", "branch", "allow")
MOD_RULES = ("mul_f32", "scale_f32")
MOD_ARGS = 8   # (host/game/modsites.h HOS_MODSITE_ARGS)
SITES_A_MOD = 32
TABLE_MAX = 1 << 20   # (a sites.toml of this many bytes or more is not read)
MANIFEST_MAX = 1 << 20   # (host/mod_manifest.h: a mod.json past this is not one)
PERMISSION = "hooks.unsafe"
NOT_MODS = ("function", "value", "kind", "module", "point", "in", "fingerprint", "require")


class ModTableError(ValueError):
    """A mod's sites.toml that does not follow the format or the mods' rules: the message names the site"""


def check_mod_site(raw):
    """One [[site]] of a mod's table: (Site, {build id: function name}) or ValueError saying what is wrong"""
    if not isinstance(raw, dict):
        raise ValueError("a site is a table")
    for k in NOT_MODS:
        if k in raw:
            raise ValueError({"function": "function: a mod's site names its function per build, in builds (the signature "
                                          "finds it in any build)",
                              "value": "value: a mod's data rule reads its own slot's value (hooks.setValue), never a host value",
                              "kind": "kind: a mod's site is found by its signature (vslot sites are the engine's)",
                              "module": "module: a mod's site is in the game's main",
                              "point": "point: a mod's site is at an offset from its signature's function (anchors are the "
                                       "game's tables' for now)",
                              "in": "in: a mod's site is found by its own signature (anchors are the game's tables' for now)",
                              "fingerprint": "fingerprint: a mod's site is found by its signature (fingerprints are the "
                                             "game's tables' for now)",
                              "require": "require: a mod's site is always required: one not found leaves its mod out"}[k])
    builds = raw.get("builds", {})
    if not isinstance(builds, dict) or not all(
            isinstance(b, str) and hooks.BUILD.match(b) and isinstance(f, str) and hooks.FUNCTION.match(f)
            for b, f in builds.items()):
        raise ValueError("builds: a table of build ids (40 lower-case hex digits) and the function's name in each "
                         "(\"f_80b1e140\")")
    plain = {k: v for k, v in raw.items() if k != "builds"}
    plain["function"] = "f_00000000"   # (its own, found by the signature: apply())
    if raw.get("rule") is not None:
        plain["value"] = "modsite"
    site = hooks.check_site(plain)
    site.function, site.value = None, None
    if site.at not in MOD_FORMS:
        raise ValueError("at = \"%s\" is the engine's (replace does an instruction's work, a jump needs the lift's flags kept): "
                         "a mod's site is at %s" % (site.at, ", ".join(MOD_FORMS)))
    if site.shape == "data":
        if site.rule not in MOD_RULES:
            raise ValueError("a mod's data rule is one of %s (over its slot's value)" % ", ".join(MOD_RULES))
    elif site.rule is not None:
        raise ValueError("a rule is a data rule (shape = \"data\")")
    if site.thread == "worker" and site.shape != "data" and (site.at in ("branch", "allow") or site.can_return):
        raise ValueError("a worker site's listener is told at the next frame, so it cannot answer: %s is for a serial site "
                         "(or an engine feature's, never a mod's; docs/dev/reference/hooks.md, who may change the outcome)"
                         % ("can_return" if site.can_return else 'at = "%s"' % site.at))
    if site.thread == "worker" and site.shape == "filter":
        raise ValueError("a filter runs only at a site reached on the serial thread")
    if len(site.args) > MOD_ARGS:
        raise ValueError("at most %d arguments" % MOD_ARGS)
    if any(a.count(":") != 2 for a in site.args):
        raise ValueError("each argument is named (<register>:<type>:<name>): the names are its listener's fields")
    return site, dict(builds)


def parse_mod_table(text, where=TABLE):
    """A mod's table checked whole: [(Site, builds)] in order. ModTableError naming where and the site for the first fault"""
    if hooks.tomllib is None:
        raise ModTableError("%s: reading it needs Python 3.11 or newer (tomllib)" % where)
    try:
        doc = hooks.tomllib.loads(text)
    except hooks.tomllib.TOMLDecodeError as e:
        raise ModTableError("%s: not TOML: %s" % (where, e)) from None
    unknown = set(doc) - {"format", "site"}
    if unknown:
        raise ModTableError("%s: unknown key%s %s (a mod's table has format and [[site]] rows)" % (
            where, "s" * (len(unknown) > 1), ", ".join(sorted(unknown))))
    if doc.get("format") != FORMAT:
        raise ModTableError("%s: format = %d expected, found %r" % (where, FORMAT, doc.get("format")))
    raw = doc.get("site", [])
    if not isinstance(raw, list) or not raw:
        raise ModTableError("%s: no [[site]] rows" % where)
    if len(raw) > SITES_A_MOD:
        raise ModTableError("%s: %d sites, at most %d a mod" % (where, len(raw), SITES_A_MOD))
    out, seen = [], set()
    for i, r in enumerate(raw):
        label = r.get("name") if isinstance(r, dict) and isinstance(r.get("name"), str) else "#%d" % (i + 1)
        try:
            s, builds = check_mod_site(r)
        except ValueError as e:
            raise ModTableError("%s: site %s: %s" % (where, label, e)) from None
        if s.name in seen:
            raise ModTableError("%s: site %s: its name is taken" % (where, s.name))
        seen.add(s.name)
        out.append((s, builds))
    return out


# ---- a mod's code, as host/mods.c code_hash makes it (its sites.toml is its code) ----

NATIVE = "native"   # (a native source mod's folder: nx2/native_mods.py; its files are the mod's code with its sites.toml)
NATIVE_DEPTH = 8     # (host/mods.c NATIVE_DEPTH, NATIVE_FILES)
NATIVE_FILES = 1024
CODE_FILE_MAX = 64 << 20   # (host/mods.c CODE_FILE_MAX: a native file past it is not hashed)


def listable(name):
    """host/mods.c listable: a name exefs_patches.txt can hold as it is, no tab, carriage return or line feed, and UTF-8 text
    (os.listdir gives a name that is not as surrogates, which do not encode)"""
    if any(c in name for c in "\t\r\n"):
        return False
    try:
        name.encode("utf-8")
    except UnicodeEncodeError:
        return False
    return True


def _code_list(mod_path):
    """(names, why) of a manifest mod's code files, as host/mods.c native_files and manifest_code_hash walk them: why is None,
    "unnamed" (a name under native/ is not listable: the game reads no file then, and that comes first) or "unreadable" (more
    than NATIVE_FILES, folders deeper than NATIVE_DEPTH, or a native/ folder with no file in it). A folder that cannot be
    listed is one with nothing in it there, as FindFirstFile failing is"""
    names = []
    named = [True]
    root = os.path.join(mod_path, NATIVE)

    def walk(d, rel, depth):
        try:
            entries = os.listdir(d)
        except OSError:
            return True
        for n in entries:
            if n.startswith("."):
                continue
            full, sub = os.path.join(d, n), rel + "/" + n
            named[0] = named[0] and listable(n)
            if os.path.isdir(full):
                if depth + 1 >= NATIVE_DEPTH or not walk(full, sub, depth + 1):
                    return False
                continue
            if len(names) >= NATIVE_FILES:
                return False
            names.append(sub)
        return True

    native = os.path.isdir(root)
    ok = walk(root, NATIVE, 0) if native else True
    if not named[0]:
        return names, "unnamed"
    if not ok:
        return names, "unreadable"
    if os.path.isfile(os.path.join(mod_path, TABLE)):
        names.append(TABLE)
    if native and not names:   # (a native/ folder with no file: host/mods.c has no code file to hash, so no hash)
        return names, "unreadable"
    return sorted(names, key=lambda n: n.encode("utf-8")), None


def code_files(mod_path):
    """A manifest mod's code files, as host/mods.c manifest_code_hash lists them: its sites.toml and every file of its native/
    folder, '/'-separated names under the mod's folder in the order of their bytes; a name with a leading '.' left out at every
    depth. None when there is no hash of them (code_hash's "unnamed" and "unreadable" before a file is read: a name that is
    not listable, more than NATIVE_FILES, folders deeper than NATIVE_DEPTH, an empty native/); [] for no code"""
    names, why = _code_list(mod_path)
    return None if why else names


def code_hash(mod_path):
    """mods-trust.json's "accepted" of a manifest mod with code of its own (sites.toml, native/), as host/mods.c manifest_code_hash
    makes it: SHA-256 over each code file (code_files) as its name's bytes, a 0 byte, its size (8 bytes,
    little-endian) and its bytes, as nx2/exefs_patches.py code_hash over an ExeFS folder (a mod with only a sites.toml: that
    one file). None without code (no native/ folder and no sites.toml); "unnamed" when a name under native/ is not listable
    (no file is read); "unreadable" when a file cannot be read or is too large (sites.toml TABLE_MAX, a native file
    CODE_FILE_MAX), or the files cannot be listed, or native/ has none"""
    files, why = _code_list(mod_path)
    if why:
        return why
    if not files:
        return None
    h = hashlib.sha256()
    for name in files:
        path = os.path.join(mod_path, *name.split("/"))
        cap = TABLE_MAX if name == TABLE else CODE_FILE_MAX + 1
        try:
            if os.path.getsize(path) >= cap:
                return "unreadable"
            with open(path, "rb") as f:
                raw = f.read(cap)
        except OSError:
            return "unreadable"
        h.update(name.encode("utf-8") + b"\0" + len(raw).to_bytes(8, "little") + raw)
    return "sha256:" + h.hexdigest()


MOD_ID_PART = 64   # (host/mod_manifest.h: bytes of an owner or a name)
_ID_PART = re.compile(r"[a-z0-9](?:[-_.]?[a-z0-9])*", re.ASCII)


def mod_id_valid(mod_id):
    """host/mod_manifest.c mod_id_valid: owner/name, each 1 to 64 of a-z and 0-9 with one of - _ . between them. The game
    refuses a manifest whose id is not one, and the build's lists hold only such ids (audit N13: one with a line break or a
    tab would write rows of its own into native_mods.txt or mod_sites.txt)"""
    if not isinstance(mod_id, str):
        return False
    owner, slash, name = mod_id.partition("/")
    return bool(slash) and all(0 < len(p) <= MOD_ID_PART and _ID_PART.fullmatch(p) for p in (owner, name))


def row_ok(mod_id, mod_hash):
    """Whether a list's row may name this mod: its id is one (mod_id_valid) and its hash holds no tab or line break"""
    return mod_id_valid(mod_id) and not re.search(r"[\t\r\n]", mod_hash or "")


def _manifest(path):
    """(id, permissions) of the mod.json at path, or None when it is not one this can read"""
    try:
        if os.path.getsize(path) >= MANIFEST_MAX:
            return None
        with open(path, "rb") as f:
            doc = json.loads(f.read().decode("utf-8"))
    except (OSError, ValueError, UnicodeDecodeError):
        return None
    if not isinstance(doc, dict) or not mod_id_valid(doc.get("id")):   # (an id the game refuses: no mod it loads)
        return None
    perms = doc.get("permissions", [])
    return doc["id"], [p for p in perms if isinstance(p, str)] if isinstance(perms, list) else []


def _placed(rel, mod_id):
    """host/modapi/loader.c folder_matches: a folder in a folder sits at <owner>/<name> of its id"""
    if "/" not in rel:
        return True
    return rel == mod_id or rel.endswith("/" + mod_id)


def find(root, has=None):
    """[(rel, path, id, permissions)] of the manifest mod folders under root with a sites.toml (or for which has(path) is
    true: nx2/native_mods.py's native/ folder), up to four deep, '.', '-' and '_' left out, as host/mods.c walks them (a
    folder with mod.json is a mod: nothing below it is looked at)"""
    out = []
    has = has or (lambda d: os.path.isfile(os.path.join(d, TABLE)))

    def walk(d, rel, depth):
        if depth > 0 and os.path.isfile(os.path.join(d, "mod.json")):
            m = _manifest(os.path.join(d, "mod.json"))
            if m and has(d) and _placed(rel, m[0]):
                out.append((rel, d, m[0], m[1]))
            return
        if depth >= 4:
            return
        try:
            names = sorted(os.listdir(d))
        except OSError:
            return
        for n in names:
            if n.startswith((".", "-", "_")) or not os.path.isdir(os.path.join(d, n)):
                continue
            walk(os.path.join(d, n), rel + "/" + n if rel else n, depth + 1)

    if os.path.isdir(root):
        walk(root, "", 0)
    return out


def collect(game, user=None, mods=None, log=print):
    """The mods with sites.toml, in mods.json's order (those it does not name after, by their ids): [{id, path, hash, on, take,
    why, text}]. take: accepted as it is now (its hash is its "accepted" in the trust file, exefs_patches.read_trust: never
    mods.json's) and holds hooks.unsafe; its table's text then. On or off, as for code mods (the build takes every accepted mod: a site nobody listens to is one byte load)"""
    import exefs_patches
    found = find(exefs_patches.mods_root(game))
    if not found:
        return []
    said = []
    listed = exefs_patches.list_file(game, user, None, said.append, mods)
    try:
        entries = exefs_patches.read_entries(listed) if listed and os.path.isfile(listed) else []
    except (OSError, ValueError) as e:
        log("mod sites: %s cannot be read (%s): no mod's sites are taken" % (listed, e))
        entries = None
    order = {}
    for i, (ident, on, _) in enumerate(entries or []):   # (mods.json's "accepted" is no acceptance: the trust file's is)
        order.setdefault(ident, (i, on))
    trusted, bad = exefs_patches.read_trust(listed, log, game) if entries is not None else ({}, False)
    out = []
    for rel, path, ident, perms in sorted(found, key=lambda f: (order.get(f[2], (len(order),))[0], f[2])):
        at, on = order.get(ident, (None, True))
        acc = trusted.get(ident)
        h = code_hash(path)
        m = {"id": ident, "path": path, "hash": h or "", "on": bool(on), "take": False, "why": "", "text": None}
        if entries is None:
            m["why"] = "mods.json cannot be read"
        elif bad:
            m["why"] = "mods-trust.json is not a list"
        elif PERMISSION not in perms:
            m["why"] = "its mod.json does not ask for hooks.unsafe, which a mod's own sites need"
        elif h == "unnamed":   # (host/mods.c: never accepted)
            m["why"] = "a name in its native/ folder is not UTF-8 text or holds a tab or a line break"
        elif not h or not h.startswith("sha256:"):
            m["why"] = "its sites.toml cannot be read, or is over %d KB" % (TABLE_MAX >> 10)
        elif acc != h:
            m["why"] = ("not accepted yet: its sites changed since it was accepted, and the Mods tab asks again" if acc else
                        "not accepted yet: the Mods tab asks first")
        else:
            with open(os.path.join(path, TABLE), "rb") as f:
                raw = f.read(TABLE_MAX)
            try:
                m["text"] = raw.decode("utf-8")
                m["take"] = True
            except UnicodeDecodeError:
                m["why"] = "its sites.toml is not UTF-8 text"
        out.append(m)
        log("mod sites: %s: %s" % (ident, "taken (%s)" % h if m["take"] else "left out: " + m["why"]))
    return out


def lift_key(mods):
    """The SHA-1 of what the lift is given: each taken mod's id, hash and table, in order ("mod-sites-1" first)"""
    h = hashlib.sha1(b"mod-sites-1\0", usedforsecurity=False)
    for m in mods:
        if m["take"]:
            for part in (m["id"], m["hash"], m["text"]):
                b = part.encode("utf-8")
                h.update(len(b).to_bytes(8, "little") + b)
    return h.hexdigest()


def lift_env(mods, path):
    """(nx2/make_game.py) the lift's environment: the JSON at path (the taken mods: id, hash, table) and its key; {} and no file
    when no mod's sites are taken, so the lift and its key are as without them"""
    taken = [{"id": m["id"], "hash": m["hash"], "text": m["text"]} for m in mods if m["take"]]
    if not taken:
        if os.path.exists(path):
            os.remove(path)
        return {}
    with open(path, "w", encoding="utf-8") as o:
        json.dump(taken, o)
    return {ENV: path, ENV + "_SHA1": lift_key(mods)}


# ---- the lift ----

def resolve_mod(sites, code, base, build_id):
    """{site name: its signature's address} for each site of one mod, or (None, why) for the first that does not resolve:
    exactly one place, or the place `builds` names for this build among several, and its guards where they should be"""
    found = {}
    words = hooks.words_of(code)
    for s, builds in sites:
        hits = hooks.find(s.signature, words, base)
        named = builds.get(build_id)
        want = int(named[2:], 16) + s.signature_offset if named else None
        if len(hits) == 1 and (want is None or hits[0] == want):
            at = hits[0]
        elif want is not None and want in hits:
            at = want
        elif len(hits) == 1:
            return None, "%s: its signature finds f_%08x, its builds name %s for this build" % (
                s.name, hits[0] - s.signature_offset, named)
        else:
            return None, "%s: %s" % (s.name, "not found in this game's code" if not hits else
                                     "found %s%d times, and its builds do not name this build's" % (
                                         "at least " if len(hits) >= 8 else "", len(hits)))
        entry = at - s.signature_offset
        off = next((off for off, w in (s.guards or ()) if not hooks.matches(w, words, base, entry + off)), None)
        if off is not None:
            return None, "%s: found at %#x, but its guard at +%#x of the function differs" % (s.name, at, off)
        found[s.name] = at
        s.function = "f_%08x" % entry
    return found, ""


SNAPSHOT = ("site_entry", "site_return", "site_before", "site_branch", "site_allow")


def _snapshot(lifter):
    return ({k: dict(getattr(lifter, k, None) or {}) for k in SNAPSHOT}, dict(lifter.after), set(lifter.no_local))


def _restore(lifter, snap):
    tables, after, no_local = snap
    for k, v in tables.items():
        setattr(lifter, k, v)
    lifter.after.clear()
    lifter.after.update(after)
    lifter.no_local.clear()
    lifter.no_local.update(no_local)


def apply(lifter, img, build_id, list_path=None, log=print, path=None):
    """(nx2/hooks.py apply, in the lift) The taken mods' sites placed, each mod whole or not at all; mod_sites.txt written at
    list_path (removed when no mod's sites were given). Returns how many sites were placed"""
    path = path or os.environ.get(ENV)
    if not path:
        if list_path and os.path.exists(list_path):
            os.remove(list_path)
        return 0
    with open(path, encoding="utf-8") as f:
        taken = json.load(f)
    build_id = (build_id or "").lower()[:40]
    code, base = hooks.code_of(img, "main")
    rows, slot, placed = [], 0, 0
    for m in taken:
        try:
            sites = parse_mod_table(m["text"], "%s's %s" % (m["id"], TABLE))
        except ModTableError as e:
            rows.append((m, None, None, str(e)))
            log("mod sites: %s: left out: %s" % (m["id"], e))
            continue
        found, why = resolve_mod(sites, code, base, build_id)
        if found is not None and slot + len(sites) > hooks.MOD_SLOTS:
            found, why = None, "the game has room for %d mod sites, and the mods above it in the list took them" % hooks.MOD_SLOTS
        if found is not None:
            for i, (s, _) in enumerate(sites):
                s.mod_slot = slot + i
            snap = _snapshot(lifter)
            try:
                hooks.place([s for s, _ in sites], lifter, found, log)
            except hooks.ResolveError as e:
                _restore(lifter, snap)
                found, why = None, str(e).replace("\n", " ")
        if found is None:
            for s, _ in sites:
                s.mod_slot = None
            log("mod sites: %s: not available for this game version: %s" % (m["id"], why))
        else:
            slot += len(sites)
            placed += len(sites)
        for s, _ in sites:
            rows.append((m, s, s.mod_slot, "" if found is not None else why))
    if list_path:
        write_list(rows, list_path)
    return placed


def _arg_spec(a):
    reg, typ, name = a.split(":")
    return "%s:%s:%s" % (reg, typ, name)


def list_line(mod_id, mod_hash, site, slot, note):
    """One line of mod_sites.txt: mod, hash, site (or * for the whole mod), slot (- none), thread, shape, at, can_return,
    rule, args, note. Tabs and line breaks in a note are spaces"""
    if site is None:
        fields = [mod_id, mod_hash, "*", "-", "-", "-", "-", "-", "-", "-"]
    else:
        fields = [mod_id, mod_hash, site.name, "-" if slot is None else str(slot), site.thread, site.shape, site.at,
                  "1" if site.can_return else "0", site.rule or "-", ",".join(_arg_spec(a) for a in site.args) or "-"]
    return "\t".join(fields + [re.sub(r"[\t\r\n]", " ", note or "")])


def write_list(rows, path, left=()):
    """mod_sites.txt: the first line names the format; then a line a site of each mod the lift was given (rows: (mod, site,
    slot, note)), and a whole-mod line (site *) for each mod left out before the lift (left: collect()'s that were not
    taken) or whose table could not be read"""
    lines = ["%s%d: the mods' own hook sites this game was built with (nx2/mod_sites.py): mod, hash, site, slot, thread, shape, "
             "at, can_return, rule, args, note" % (LIST_HEADER, LIST_FORMAT)]
    for m, s, slot, note in rows:   # (a row that would break the list's lines is left out: row_ok)
        if row_ok(m["id"], m["hash"]):
            lines.append(list_line(m["id"], m["hash"], s, slot, note))
    for m in left:
        if row_ok(m["id"], m["hash"]):
            lines.append(list_line(m["id"], m["hash"], None, None, m["why"]))
    with open(path, "w", encoding="utf-8", newline="\n") as o:
        o.write("\n".join(lines) + "\n")


def add_left(path, mods):
    """(nx2/make_game.py, after the lift) the rows of the mods collect() did not take, added to the lift's list at path (made
    when the lift wrote none)"""
    left = [m for m in mods if not m["take"]]
    if not left and not os.path.exists(path):
        return
    lines = []
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
    if not lines:
        lines = ["%s%d: the mods' own hook sites this game was built with (nx2/mod_sites.py): mod, hash, site, slot, thread, "
                 "shape, at, can_return, rule, args, note" % (LIST_HEADER, LIST_FORMAT)]
    lines += [list_line(m["id"], m["hash"], None, None, m["why"]) for m in left if row_ok(m["id"], m["hash"])]
    with open(path, "w", encoding="utf-8", newline="\n") as o:
        o.write("\n".join(lines) + "\n")


def main(argv=None):
    """python -I nx2/mod_sites.py <mod folder> [--image <work>/sa/image]: the mod's sites.toml checked, and each site found in
    the image an earlier lift wrote (on this PC: nothing is sent anywhere)"""
    import argparse
    p = argparse.ArgumentParser(description=main.__doc__)
    p.add_argument("mod")
    p.add_argument("--image", default=os.path.join(hooks.ROOT, "work", "sa", "image"))
    a = p.parse_args(argv)
    with open(os.path.join(a.mod, TABLE), encoding="utf-8") as f:
        sites = parse_mod_table(f.read(), os.path.join(a.mod, TABLE))
    print("%s: %d site(s), the format and the mods' rules kept; its hash %s" % (TABLE, len(sites), code_hash(a.mod)))
    meta_path = os.path.join(a.image, "image.json")
    if not os.path.isfile(meta_path):
        return 0
    with open(meta_path, encoding="utf-8") as f:
        meta = json.load(f)
    main_mod = next(m for m in meta["modules"] if m["name"] == "main")
    text = next(s for s in main_mod["segments"] if s["name"] == ".text")
    with open(os.path.join(a.image, "image.bin"), "rb") as f:
        f.seek(text["addr"] - meta["base"])
        code = f.read(text["size"])
    found, why = resolve_mod(sites, code, text["addr"], main_mod["build_id"].lower()[:40])
    if found is None:
        print("not available for build %s: %s" % (main_mod["build_id"], why))
        return 1
    for s, _ in sites:
        print("%s: %s %s%s" % (s.name, s.function, s.at, " +%#x" % s.offset if s.at in hooks.AT_OFFSET else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
