"""The control bridge's command line (host/control.c, docs/dev/reference/control-bridge.md): start the game with the bridge
on, then steer it and read its state from a shell, a test or a coding agent. The client itself, which tools import, is
scripts/longshot_bridge.py. Standard library only.

    python -I scripts/longshot_ctl.py [--sock S] [--json] COMMAND ...
    --run DIR COMMAND ...                       re-attach using the run's manifest instead of a socket
    runs [ROOT] / --run DIR show / finish       list runs, show one, mark an orphaned dead run finished
    --run DIR stop [--timeout 10] [--terminate] quit, wait for its owner to reap it; force only when requested
    --run DIR log [--lines 100|--since CURSOR] [--expect TEXT [--regex]]  bounded run log reads

    launch GAME_DIR [--data DIR] [--headless]   start the game with the bridge on; prints the socket's path
           [--save FOLDER [--slot NN]]          a copy of a save folder (one slot of it) as the run's saves
           [--repo-save NAME [--repo DIR]]      its slot_00 from the repository (assets/saves/NAME) instead
    status                                      frame, fps, draws, state, window, version, OoT snapshot
    press A+B [--frames 8] [--exclusive]        buttons held for some frames (the reply once they are let go)
    stick L 0 1 [--frames 60]                   a stick at x, y (-1 to 1)
    sequence '0:A/8,60:A/8' [--hos]             steps, <at>:<buttons>[/<frames held>] (--hos: HOS_INPUT_SCRIPT's s and ms)
    release [--all]                             this client's queued inputs let go (and those of clients gone)
    shot [out.png] [--after FRAME]              a PNG of the next present; prints its path
    wait in_play [--timeout 120]                also: present --frames N, frame --frame N, state --state S,
                                                loading_start, loading_end, change, map [--map NAME]
    teleport [INDEX|MAP] [--arrive SECS]        (OoT) the debug teleport: sent or refused; none: the destinations
    caption [--test T] [--expect E] [--result R]  an on-screen panel for scripted tests; --clear takes it down
    debug [on|off]                              (OoT) a text overlay: Link's place, life, magic, the enemies within 25 m
    warp X Y Z                                  (OoT) move Link to X Y Z in this map: sent or refused
    give [ITEM [COUNT]]                         (OoT) an item, COUNT of a quantity, Magic [full|double|N], "Bottle: Fairy", a bag; none lists all
    take ITEM [N]  /  setcount ITEM N           (OoT) remove an item (all, or N) / set a pouch content's count
    rupees N | health N | time H                (OoT) rupee count, hearts now, the world clock (an hour, a word, hh:mm[:ss])
    magic [full|double|N] | bottle NAME         (OoT) same as give Magic ... / give "Bottle: NAME"
    equip get|set AGE [ITEM] [--refresh] | list (OoT) the X-slot item of the child or the adult
    flag get|set NAME [VALUE] [--names FILE]    (OoT) a saved flag: bool, int, or an Enum by value name / #hash; written the
                                                way the game's own setter writes (it reaches the save)
    flag64 get|set KEY [VALUE]                  (OoT) a 64-bit-key Bool (pots, Gold Skulltulas, placed objects)
    flags dump|diff|set                         (OoT) every saved Bool, Int and 64-bit Bool; compare two dumps; write several
    save here [ARG] [--wait S] | save info      (OoT) the game's own save request made again now, until a save file changes
    spawn NAME [--dist D | --at X Y Z [--yaw R]] [--again] [--quick]
                                                (OoT) create an actor by its pack name in front of Link, or at a place
    enemies [--no-scan]                         (OoT) every live enemy: name, id, x y z, hp, max_hp, anim, brain, state, hash
    kill|damage|enemyhp TARGET [N]              (OoT) an enemy's life set to 0 (no death path), lowered by N, or set to N
    actorkill ID [--name N --at X Y Z]          (OoT) take a listed actor away (a display model gets the game's own delete request)
    props [NAME]  /  actors [--name S] [--prefix P] [--near X Y Z R]
                                                (OoT) actors by name from the heap / from the game's own actor list (cheap):
                                                name, id, pos, dist, state, placement hash (hex and decimal hash_id), anim
    labels [on|off|get|names] [--prefix P] [--range M] [--max N] [--format hex|dec|both] [--colors kind|off] [--named-only]
                                                (OoT) floating labels over the actors in view: name and placement hash, or a
                                                names file's text per hash (labels names --file F)
    radar [get|set|clear|options|fit] [...]     (OoT) a radar with markers (and wire boxes) drawn while `debug on`
    aim [cast|marker|place|remove|nudge|undo|events] [--uv U V | --line ...] [--since N] [--wait S]
                                                (OoT) where the camera aims, in the game's own collision; marker on: a crosshair,
                                                B taps to place, holds to remove (place and remove events for a client)
    placeholders [on|off|set|options|clear|get|check|sweep] [--map M --spots FILE | --spot KIND,X,Y,Z[,YAW]]
                                                (OoT) a <Kind>_Dictionary display model at each spot near Link
    clock [log on|off | watch [--secs N]]       (OoT) the game's world clock: hh:mm:ss, days, flag word, rate, events
    camera off|aim|look|at|follow ...  /  event (OoT) point the picture's camera / whether an event plays
    age [child|adult] [--arrive SECS]           (OoT) the Debug tab's Switch age (none: the other age), reloading the map
    option get [NAME]  /  option set NAME VALUE the Insert menu's settings
    saves  /  slots [--thumbs DIR]              the save folder the game uses; its slots, newest first
    saves --repo [DIR]                          the saves in the repository (no game): names, README first lines
    watch [--events present,state,log,map,oot] [--every 60] [--log TEXT] [--count N]
          [--flags NAME,0xHASH,...] [--changes]    oot: watched values and changed flags
    mem read ADDR SIZE [--format hex|u8|u16|u32|u64|f32]   read guest memory (HOS_CONTROL_MEM=ro or rw)
    mem write ADDR HEX                          write guest memory (HOS_CONTROL_MEM=rw); aliases: ro->r/read, rw->readwrite
    quit                                        the game exits
    relaunch [--timeout 120]                    the game starts again (the Insert menu's Restart now), with the same
                                                command and environment; back when its bridge answers again
    raw '{"cmd": "status"}'                     any request

(--json and --json-out FILE may go before or after the command.) The socket defaults to $HOS_CONTROL. Plain lines by default, --json for the replies as they come. Exit status: 0 done,
1 an error reply, 2 no game or bad usage, 3 a timeout.
"""
import argparse
import json
import math
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from longshot_bridge import (Bridge, Failed, Session, check, list_runs, relaunch, repo_save_names,  # noqa: E402
                             repo_saves_dir, start_session)


def plain_text(text):
    """Text from the game for a terminal: its control characters (an escape sequence in a log line) shown as '?'"""
    return "".join("?" if ord(ch) < 0x20 or 0x7f <= ord(ch) < 0xa0 else ch for ch in str(text))


def when(t):
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(t)) if t else "-"


def saves_text(r):
    lines = ["%s  (account.sav %s, option.sav %s)" % (plain_text(r["path"]), "yes" if r["account"] else "no",
                                                        "yes" if r["option"] else "no")]
    for sl in r["slots"]:
        lines.append("slot_%s  %s%s" % (plain_text(sl["slot"]), when(sl["mtime"]), "  (newest)" if sl["newest"] else ""))
        for f in sorted(sl["files"], key=lambda f: f["name"]):
            lines.append("    %-14s %9d  %s" % (plain_text(f["name"]), f["size"], when(f["mtime"])))
    return "\n".join(lines)


def slots_text(r):
    rows = ["   slot  last written          progress   caption  scene"]
    for sl in r["slots"]:
        size = {f["name"]: f["size"] for f in sl["files"]}
        rows.append("%s  %-4s  %-19s %9s %9s  %s" % ("*" if sl["newest"] else " ", plain_text(sl["slot"]), when(sl["mtime"]),
                                                   size.get("progress.sav", "-"), size.get("caption.sav", "-"),
                                                   plain_text(sl.get("caption", {}).get("scene", ""))))
    rows.append("(* the newest: the one Continue loads)")
    return "\n".join(rows)


def write_thumbs(r, folder):
    """Each slot's file-select picture, as the JPEG caption.sav holds, read from the save folder (this PC's). What the game
    says is checked first: this client may run outside a sandbox the game is in, so a slot's name is only digits, the
    picture a bounded slice of that slot's caption.sav, and nothing is written outside folder"""
    os.makedirs(folder, exist_ok=True)
    for sl in r["slots"]:
        th = sl.get("caption", {}).get("thumbnail")
        if not th:
            continue
        slot, off, size = sl.get("slot"), th.get("offset"), th.get("size")
        if not (isinstance(slot, str) and re.fullmatch(r"[0-9]{1,3}", slot) and isinstance(off, int) and
                isinstance(size, int) and 0 <= off < (1 << 24) and 0 < size <= (4 << 20)):
            raise Failed("slots --thumbs: the game's reply does not look like a save listing: %r" % (sl,), 1)
        with open(os.path.join(r["path"], "slot_" + slot, "caption.sav"), "rb") as f:
            f.seek(off)
            data = f.read(size)
        if data[:2] == b"\xff\xd8":
            with open(os.path.join(folder, "slot_%s.jpg" % sl["slot"]), "wb") as out:
                out.write(data)


def addr_of(text):
    try:
        return int(text, 0)
    except ValueError:
        raise Failed("ADDR: a number, or 0x...", 2)


def format_bytes(data, fmt):
    import struct
    if fmt in (None, "hex"):
        return data.hex()
    if fmt == "base64":
        import base64
        return base64.b64encode(data).decode()
    sizes = {"u8": ("B", 1), "u16": ("<H", 2), "u32": ("<I", 4), "u64": ("<Q", 8), "f32": ("<f", 4)}
    code, n = sizes[fmt]
    out = []
    for i in range(0, len(data) - n + 1, n):
        out.append(struct.unpack(code, data[i:i + n])[0])
    return " ".join(("%g" if fmt == "f32" else "%d") % v for v in out)


def repo_saves_list(repo=None):
    """[{name, title (its README's first line), path}] of the repo saves"""
    out = []
    for n in repo_save_names(repo):
        path = os.path.join(repo_saves_dir(repo), n)
        title = ""
        try:
            with open(os.path.join(path, "README.md"), encoding="utf-8", errors="replace") as f:
                title = f.readline(512).strip()
        except OSError:
            pass
        out.append({"name": n, "title": title, "path": path})
    return out


def connect(a, timeout=10.0):
    if getattr(a, "run", None):
        if a.sock:
            raise Failed("--run and --sock are alternatives", 2)
        return Session.attach(a.run).connect(timeout)
    path = a.sock or os.environ.get("HOS_CONTROL")
    if not path:
        raise Failed("no socket: give --sock PATH or set HOS_CONTROL (longshot_ctl.py launch GAME_DIR starts a game "
                     "with the bridge on and prints its socket)", 2)
    return Bridge(path, timeout)


def show(a, reply, plain):
    """print a reply (JSON with --json, else its text); with --json-out FILE the JSON goes to that file as plain UTF-8 with no BOM
    (Windows PowerShell 5 puts a BOM on what it pipes or redirects, which json.loads then refuses), and the text is still printed"""
    if getattr(a, "json_out", None):
        with open(a.json_out, "w", encoding="utf-8", newline="\n") as f:
            f.write(json.dumps(reply) + "\n")
    if a.json:
        print(json.dumps(reply))
    else:
        print(plain(reply))


def murmur3_32(text):
    data = text.encode()
    c1, c2, m = 0xCC9E2D51, 0x1B873593, 0xFFFFFFFF
    h = 0
    n = len(data) // 4 * 4
    for i in range(0, n, 4):
        k = int.from_bytes(data[i:i + 4], "little")
        k = (k * c1) & m
        k = ((k << 15) | (k >> 17)) & m
        k = (k * c2) & m
        h ^= k
        h = ((h << 13) | (h >> 19)) & m
        h = (h * 5 + 0xE6546B64) & m
    t = data[n:]
    k = 0
    if len(t) >= 3:
        k ^= t[2] << 16
    if len(t) >= 2:
        k ^= t[1] << 8
    if t:
        k ^= t[0]
        k = (k * c1) & m
        k = ((k << 15) | (k >> 17)) & m
        k = (k * c2) & m
        h ^= k
    h ^= len(data)
    h ^= h >> 16
    h = (h * 0x85EBCA6B) & m
    h ^= h >> 13
    h = (h * 0xC2B2AE35) & m
    h ^= h >> 16
    return h


def flag_names_candidates(path=None):
    """where a flag-names.json is looked for, in order: --names, $LONGSHOT_FLAG_NAMES, one beside this script (each once; a relative path is taken from the working directory)"""
    out = []
    for p in (path, os.environ.get("LONGSHOT_FLAG_NAMES"),
              os.path.join(os.path.dirname(os.path.abspath(__file__)), "flag-names.json")):
        if p and os.path.abspath(p) not in [os.path.abspath(q) for q in out]:
            out.append(p)
    return out


def flag_names_path(path=None, required=False):
    """the first flag-names.json that exists (flag_names_candidates); None, or with required a clear error naming every place
    looked at. An explicit --names that is not there is an error of its own"""
    if path and not os.path.isfile(path):
        raise Failed("--names %s: no such file" % path, 2)
    tried = flag_names_candidates(path)
    for p in tried:
        if os.path.isfile(p):
            return p
    if required:
        raise Failed("no flag-names.json: looked at %s (give --names FILE or set LONGSHOT_FLAG_NAMES)" % ", ".join(tried), 2)
    return None


def load_flag_entries(path=None, required=False):
    """hash (int) -> the entry ({hash, name, type, values ...}) of a flag-names.json; {} when there is none"""
    p = flag_names_path(path, required)
    if not p:
        return {}
    try:
        with open(p, encoding="utf-8") as f:
            entries = json.load(f)["flags"]
    except (OSError, ValueError, KeyError) as e:
        if required:
            raise Failed("%s: not a flag-names file (%s)" % (p, e), 2)
        return {}
    return {int(e["hash"], 16): e for e in entries if e.get("hash")}


def load_flag_names(path=None, required=False):
    """hash (int) -> name from a flag-names.json (a "flags" list of {hash, name, type}); {} when there is none"""
    return {h: e["name"] for h, e in load_flag_entries(path, required).items() if e.get("name")}


def enum_value_arg(name, value, entries):
    """the arg of a flag set of an Enum: NAME=Value with the value's name as the game's list spells it (any case is taken), or
    NAME=#hash. The list is the names file's "values" for that flag; without one the value is sent as typed"""
    v = str(value).strip()
    if re.fullmatch(r"#[0-9a-fA-F]{8}", v):
        return "%s=#%s" % (name, v[1:].lower())
    if not re.fullmatch(r"[A-Za-z0-9_]+", v):
        raise Failed("flag set %s: %r is not a value name (letters, digits, _) or #hash" % (name, value), 2)
    h = int(name[2:], 16) if re.fullmatch(r"0x[0-9a-fA-F]{8}", name) else murmur3_32(name)
    values = (entries.get(h) or {}).get("values")
    if values:
        match = [x for x in values if x.lower() == v.lower()]
        if not match:
            raise Failed("flag set %s: %r is not one of its values: %s" % (name, value, " ".join(values)), 2)
        v = match[0]
    return "%s=%s" % (name, v)


# The values of PlayerStatus.AssignableItem.Child/.Adult (the X slot), as GameData/GameDataList.Product.110 lists them
ASSIGNABLE_ITEMS = (
    "Empty DekuStick DekuNut Bomb Boomerang SlingShot Hookshot Longshot Hammer GlassTruth Bombchu DinFire FaroreWind NayruLove MagicBean "
    "BottleA BottleB BottleC BottleD FishingRod Lure KeatonMask SkullMask SpookyMask BunnyMask TruthMask GoronMask ZoraMask GerudoMask "
    "HeavyBoot HoverBoot Bow WeirdEgg AlarmCucco ZeldaLetter PocketEgg PocketCucco CojiroCucco OddMushroom OddPowder PoacherSaw BrokenSword "
    "Prescription EyeballFrog EyeDrop ClaimCheck SheikahWarp FireArrow IceArrow LightArrow ScrubBusinessSeed BottleE Amiibo SinkLure "
    "NormalLure").split()
ASSIGNABLE_ALIASES = {"slingshot": "SlingShot", "fairyslingshot": "SlingShot", "nut": "DekuNut", "nuts": "DekuNut", "stick": "DekuStick",
                      "bombs": "Bomb", "bow": "Bow", "fairybow": "Bow", "lens": "GlassTruth", "lensoftruth": "GlassTruth",
                      "hammer": "Hammer", "megatonhammer": "Hammer", "beans": "MagicBean", "ocarina": None}


def assignable_name(text):
    """an X-slot item as the game's Enum spells it: any case, the old pouch spellings (Item_DekuNut, Weapon_Range_SlingShot) and a
    few aliases are taken, or #hash; anything else is refused with the list"""
    t = text.strip()
    if re.fullmatch(r"#[0-9a-fA-F]{8}", t):
        return t.lower()
    key = re.sub(r"^(item_|weapon_range_|weapon_)", "", t.lower()).replace("_", "").replace(" ", "")
    for n in ASSIGNABLE_ITEMS:
        if n.lower() == key:
            return n
    if ASSIGNABLE_ALIASES.get(key):
        return ASSIGNABLE_ALIASES[key]
    raise Failed("equip: %r is not an X-slot item; one of: %s (or #hash)" % (text, " ".join(ASSIGNABLE_ITEMS)), 2)


def pause_cycle(b, open_s=1.2, close_s=1.0):
    """the pause menu opened and closed (PLUS, then PLUS again), so the HUD reads the X-slot item again (a write of the Enum alone
    shows on the HUD only after it); only when Link is free: in play, not loading, no event, alive"""
    g = game_state(b)
    if g.get("loading") or g.get("event") or not g.get("life"):
        return "pause not cycled: Link is not free (loading %s, event %s, life %s)" % (g.get("loading"), g.get("event"), g.get("life"))
    check(b.request("press", buttons="PLUS", frames=6, timeout=15))
    time.sleep(open_s)
    check(b.request("press", buttons="PLUS", frames=6, timeout=15))
    time.sleep(close_s)
    g2 = game_state(b)
    return "pause menu opened and closed (event now %s)" % g2.get("event")


def save_files(b):
    """(slot, file) -> (mtime, size) of the save folder the game uses, as the saves command reports it"""
    r = check(b.request("saves"))
    out = {}
    for sl in r.get("slots", []):
        for f in sl.get("files", []):
            out[(sl["slot"], f["name"])] = (f.get("mtime"), f.get("size"))
    return out


def save_candidates(info):
    """the #K of each distinct request a saveinfo reply lists (reason, mode, caller), the transitions first (a map change's
    autosave is known to write progress.sav), then the others, newest first"""
    rows = re.findall(r"\[#(\d+) reason (\d+) mode (\d+) (transition|other)(?: ([0-9a-f]+))?\]", info)
    seen, first, rest = set(), [], []
    for k, reason, mode, kind, caller in rows:
        key = (reason, mode, caller)
        if key in seen:
            continue
        seen.add(key)
        (first if kind == "transition" else rest).append("#" + k)
    return first + rest


def save_here(b, how, wait):
    """save here, watched: the request made again (how: as given, else each noted one in turn), then the save folder read once a
    second for up to wait seconds; done when a file changed. The reply says which request wrote which files, or that none did"""
    info = check(b.request("edit", verb="saveinfo", arg="", n=0, timeout=20))["done"]
    tries = [how] if how else save_candidates(info)
    if not tries:
        return {"ok": True, "written": False, "tried": [], "summary": "nothing to copy: %s" % info}
    tried = []
    for arg in tries:
        before = save_files(b)
        done = check(b.request("edit", verb="savehere", arg=arg, n=0, timeout=20))["done"]
        t0 = time.monotonic()
        changed = []
        while time.monotonic() - t0 < wait and not changed:
            time.sleep(1.0)
            now = save_files(b)
            changed = sorted("slot_%s/%s" % k for k in now if now[k] != before.get(k))
        tried.append({"arg": arg, "done": done, "changed": changed, "after_s": round(time.monotonic() - t0, 1)})
        if changed:
            return {"ok": True, "written": True, "tried": tried, "summary": "%s -> %s written after %.0f s (%s)" % (arg, ", ".join(changed), tried[-1]["after_s"], done)}
    return {"ok": True, "written": False, "tried": tried, "summary": "NOT written: no save file changed in %.0f s after any of %s (%s)" % (
        wait, " ".join(t["arg"] for t in tried), info)}


def enum_value_name(done, name, entries):
    """the reply of a flag get/set with the names of the Enum values it shows (#hash (Name)), when the names file has them"""
    h = int(name[2:], 16) if re.fullmatch(r"0x[0-9a-fA-F]{8}", name) else murmur3_32(name)
    values = (entries.get(h) or {}).get("values") or []
    known = {"%08x" % murmur3_32(x): x for x in values}
    return re.sub(r"#([0-9a-f]{8})", lambda m: "#%s (%s)" % (m.group(1), known[m.group(1)]) if m.group(1) in known else m.group(0), done)


def parse_key64(text, names=None):
    """a 64-bit key from decimal, 0x hex, or (with a names file) a name of a 64-bit flag"""
    t = text.strip()
    try:
        v = int(t, 16) if t.lower().startswith("0x") else int(t, 10)
    except ValueError:
        v = None
    if v is None:
        for h, n in (names if names is not None else load_flag_names()).items():
            if n == t and h > 0xFFFFFFFF:
                v = h
                break
    if v is None or not 0 < v < 1 << 64:
        raise Failed("flag64: %r is not a 64-bit key (decimal, 0x hex, or a known name: --names FILE)" % text, 2)
    return v


FLAG_GAP_S = 0.05
def edit_paced(b, verb, arg, n, tries=8):
    """one edit, again after a short wait when the host says its flag write was rate-limited (host/hos_main.c
    oot_flag_write_gate); every other refusal is raised"""
    for k in range(tries):
        try:
            return edit(b, verb, arg, n)
        except Failed as e:
            if "rate-limited" not in str(e) or k == tries - 1:
                raise
            time.sleep(0.02 * (k + 1))


def flags_listing(reply, names, set_only=False):
    """the reply of the flags command as {"bool": {name_or_hash: 0|1}, "int": {...}, "bool64": {...}}"""
    out = {}
    nm = names or {}
    for kind, width in (("bools", 8), ("ints", 8), ("bool64", 16)):
        part = reply.get(kind)
        if not part:
            continue
        if kind == "bool64":
            hashes = [part["keys"][i:i + 16] for i in range(0, len(part["keys"]), 16)]
            values = [int(c) for c in part["values"]]
        else:
            hashes = [part["hashes"][i:i + 8] for i in range(0, len(part["hashes"]), 8)]
            values = [int(c) for c in part["values"]] if kind == "bools" else list(part["values"])
        d = {}
        seen = {}
        for hx in hashes:
            n = nm.get(int(hx, 16))
            if n:
                seen[n] = seen.get(n, 0) + 1
        for hx, v in zip(hashes, values):
            if set_only and not v:
                continue
            key = nm.get(int(hx, 16))
            d[key if key and seen[key] == 1 else "0x" + hx] = v
        out["bool" if kind == "bools" else "int" if kind == "ints" else "bool64"] = d
    return out


def flags_diff(a, b):
    """{"added": .., "removed": .., "changed": {key: [old, new]}} per kind between two dumps"""
    out = {}
    for kind in sorted(set(a) | set(b)):
        x, y = a.get(kind, {}), b.get(kind, {})
        out[kind] = {"added": {k: y[k] for k in y if k not in x}, "removed": {k: x[k] for k in x if k not in y},
                     "changed": {k: [x[k], y[k]] for k in x if k in y and x[k] != y[k]}}
    return out


def edit(b, verb, arg="", n=0, timeout=20):
    """The game's own words for one test-tool edit (host/control.c cmd_edit; done at Link's next update, in play)"""
    return check(b.request("edit", verb=verb, arg=arg, n=n, timeout=timeout))["done"]


def game_state(b):
    """The game object of a fresh status (map, pos, camera, facing, event, loading, life ...)"""
    g = b.request("status").get("game") or {}
    return g


def list_enemies(b, scan=True):
    r = check(b.request("enemies", scan=None if scan else False, timeout=15))
    return r


def resolve_actor(b, spec, scan=True):
    """An actor's id from an enemy list index, a name (the nearest of that name, case ignored, a part of it allowed), or an id
    given in hex. Returns (id, enemy row or None)"""
    if spec.lower().startswith("0x"):
        return spec, None
    r = list_enemies(b, scan)
    rows = [e for e in r["enemies"]]
    if spec.isdigit():
        i = int(spec)
        if i >= len(rows):
            raise Failed("no enemy number %d (the list has %d)" % (i, len(rows)), 1)
        return rows[i]["id"], rows[i]
    link = r["link"]
    want = [e for e in rows if spec.lower() in e["name"].lower()]
    if not want:
        raise Failed("no enemy named like %r in the list (%s)" % (spec, ", ".join(e["name"] for e in rows) or "empty"), 1)
    want.sort(key=lambda e: (e["x"] - link[0]) ** 2 + (e["z"] - link[2]) ** 2)
    return want[0]["id"], want[0]


def item_pouch_name(b, want):
    """The pouch content name for an item's label or name (case and punctuation ignored, a part of a label when only one
    matches); a name that matches nothing is taken as the pouch name itself"""
    key = "".join(ch for ch in want.lower() if ch.isalnum())
    found, near = None, []
    for i in check(b.request("items"))["items"]:
        for text in (i["item"], i["name"]):
            k = "".join(ch for ch in text.lower() if ch.isalnum())
            if k == key:
                found = i["name"]
            elif key in k and i["name"] not in near:
                near.append(i["name"])
    if found:
        return found
    if len(near) == 1:
        return near[0]
    if len(near) > 1:
        raise Failed("%d items match %r: %s" % (len(near), want, ", ".join(near)), 1)
    return want


class TimeSecs(int):
    """a time of day given to the second (not a whole hour): seconds since midnight"""


def time_arg(text):
    """`time`'s argument: an hour 0 to 23 (as hour_arg), a word, or hh:mm or hh:mm:ss (seconds since midnight, a TimeSecs)"""
    t = text.strip()
    m = re.fullmatch(r"(\d{1,2}):(\d{2})(?::(\d{2}))?", t)
    if not m:
        return hour_arg(t)
    h, mi, s = int(m.group(1)), int(m.group(2)), int(m.group(3) or 0)
    if h > 23 or mi > 59 or s > 59:
        raise argparse.ArgumentTypeError("a time hh:mm or hh:mm:ss within 00:00:00 and 23:59:59, an hour 0 to 23, or day, noon, night, midnight, dawn, dusk")
    return TimeSecs(h * 3600 + mi * 60 + s) if (mi or s) else h


def hour_arg(text):
    """The world clock's hour: 0 to 23, or day, noon, night, midnight, dawn, dusk"""
    words = {"day": 12, "noon": 12, "night": 0, "midnight": 0, "dawn": 6, "dusk": 18}
    t = text.strip().lower()
    if t in words:
        return words[t]
    try:
        h = float(t)
    except ValueError:
        raise argparse.ArgumentTypeError("an hour 0 to 23, or one of %s" % ", ".join(words))
    if not math.isfinite(h) or h != int(h) or not 0 <= h <= 23:
        raise argparse.ArgumentTypeError("an hour 0 to 23, or one of %s" % ", ".join(words))
    return int(h)


def run(a):
    if a.command == "launch":
        return launch(a)
    if a.command == "runs":
        show(a, list_runs(a.root), lambda rows: "\n".join("%s  %s" % (r["state"], r["run"]) for r in rows))
        return 0
    if a.command in ("show", "finish", "stop", "log"):
        if not a.run:
            raise Failed("%s needs --run DIR" % a.command, 2)
        session = Session(a.run)
        if a.command == "show":
            result = session.info()
        elif a.command == "finish":
            result = session.finish()
        elif a.command == "stop":
            result = session.stop(a.timeout, terminate=a.terminate)
        elif a.expect is not None:
            if a.since is None:
                raise Failed("log --expect needs --since CURSOR", 2)
            result = session.expect_log(a.expect, a.since, a.timeout, regex=a.regex, limit=a.bytes)
        else:
            result = session.log(lines=a.lines, since=a.since, limit=a.bytes)
        show(a, result, lambda r: "\n".join(plain_text(s) for s in r["text"].split("\n")) if "text" in r
             else json.dumps(r, indent=2))
        return 3 if a.command == "stop" and not result.get("process_exited") else 0
    if a.command == "saves" and a.repo is not None:
        rows = repo_saves_list(a.repo or None)
        show(a, rows, lambda rows: "\n".join("%-28s %s" % (r["name"], plain_text(r["title"])) for r in rows) or
             "no saves in %s" % repo_saves_dir(a.repo or None))
        return 0
    if a.command == "mem":
        a.addr = addr_of(a.addr)
        if a.action == "read":
            if a.size is None:
                raise Failed("mem read ADDR SIZE", 2)
            a.size = addr_of(str(a.size))
        else:
            a.hex = a.hex if a.hex is not None else a.size   # write ADDR HEX
            if not a.hex:
                raise Failed("mem write ADDR HEX", 2)
    b = connect(a)
    try:
        if a.command == "status":
            r = check(b.request("status"))
            win = r.get("window") or {}
            g = r.get("game") or {}
            flags = " ".join(n for n, on in (("event", g.get("event")), ("loading", g.get("loading"))) if on)
            show(a, r, lambda r: "frame %d  fps %.1f  state %s%s  draws %s  window %s  map %s%s  %s" % (
                r["frame"], r["fps"], r["state"], " (%.1f s in this load)" % r["loading_s"] if r.get("loading_s") else "",
                "-" if r.get("draws") is None else "%.0f" % r["draws"],
                "%dx%d" % (win["width"], win["height"]) if win else "-", plain_text(r.get("map") or "-"),
                " (%s%s)" % (plain_text(g.get("age", "?")), ", " + flags if flags else "") if g else "",
                plain_text(r.get("version", ""))) + ("\ngame   " + json.dumps(g, ensure_ascii=True) if g else ""))
        elif a.command in ("press", "stick", "sequence"):
            args = {"exclusive": a.exclusive, "wait": False if a.no_wait else None}
            if a.command == "press":
                args.update(buttons=a.buttons, frames=a.frames, at=a.at)
            elif a.command == "stick":
                args.update(stick=a.which.upper(), x=a.x, y=a.y, frames=a.frames, at=a.at)
            else:
                args.update(script=a.script.strip(), units="hos" if a.hos else None)
            r = check(b.request(a.command, timeout=a.timeout, **args))
            show(a, r, lambda r: "queued %d input(s) at frame %d" % (r["queued"], r["frame"]) if "queued" in r
                 else "frames %d to %d (now %d)" % (r["start"], r["end"], r["frame"]))
        elif a.command == "release":
            show(a, check(b.request("release", all=True if a.all else None)),
                 lambda r: "released %d%s" % (r["released"], " (every client's)" if a.all else ""))
        elif a.command == "shot":
            path = os.path.abspath(a.path) if a.path else None   # (the bridge would take it as the socket folder's)
            r = check(b.request("shot", timeout=a.timeout, path=path, after=a.after))
            show(a, r, lambda r: r["path"])
        elif a.command == "wait":
            r = check(b.request("wait", timeout=a.timeout, event=a.event, frames=a.frames, frame=a.frame, state=a.state,
                                map=a.map))
            show(a, r, lambda r: "%s after %d frames (frame %d)%s" % (r["state"], r["waited"], r["frame"],
                                                                     "  map %s" % plain_text(r["map"]) if "map" in r else ""))
        elif a.command == "teleport":
            to = None if a.to is None else int(a.to) if a.to.isdigit() else a.to
            if to is None and (a.arrive or a.no_wait):
                raise Failed("teleport: --arrive and --no-wait go with a destination", 2)
            r = check(b.request("teleport", to=to, wait=False if a.no_wait else None,
                                timeout=None if to is None else a.timeout))
            if "destinations" in r:
                show(a, r, lambda r: "\n".join("%3d  %-28s %s" % (d["index"], plain_text(d["child"] or "-"),
                                                                  plain_text(d["adult"] or "-")) for d in r["destinations"]))
            elif not r.get("sent"):
                show(a, r, lambda r: "teleport %d asked for (child %s, adult %s): wait map to see it arrive" % (
                    r["teleport"], plain_text(r["child"] or "-"), plain_text(r["adult"] or "-")))
            elif not a.arrive:
                show(a, r, lambda r: "teleport %d sent: to %s%s" % (
                    r["teleport"], plain_text(r.get("map") or "-"),
                    "" if r.get("accepted", True) else " (but the game's event manager did not take it)"))
            else:   # (and until the game is in that map: the arrival)
                w = check(b.request("wait", timeout=a.arrive, event="map", map=r.get("map")))
                show(a, dict(r, arrived=w), lambda r: "teleport %d: in %s after %d frames (frame %d)" % (
                    r["teleport"], plain_text(w["map"]), w["waited"], w["frame"]))
        elif a.command == "warp":
            r = check(b.request("warp", x=a.x, y=a.y, z=a.z, timeout=a.timeout))
            show(a, r, lambda r: "warp sent: to %.2f %.2f %.2f (read status for where Link is)" % tuple(r["warp"]))
        elif a.command == "give":
            if a.item is None:
                r = check(b.request("items"))
                groups = [("Equipment", 11), ("Items", 23), ("Masks", 8), ("Upgrades", 19)]
                lines = []
                pos = 0
                for title, n in groups + [("Quest", 10 ** 6)]:
                    chunk = r["items"][pos:pos + n]
                    pos += n
                    if chunk:
                        lines.append("-- %s" % title)
                    for i in chunk:
                        lines.append("  %-26s %-34s %s" % (i["item"], i["name"], "-" if i["have"] < 0 else (
                            "%d" % i["have"] if i["quantity"] else "yes" if i["have"] else "no")))
                lines.append("-- Also (give NAME, or the command)")
                for i in r.get("extras", []):
                    lines.append("  %-26s %s" % (i["item"], i["help"]))
                for t in r.get("other", []):
                    lines.append("  " + t)
                lines.append("(counts: give Bombs 10 raises the capacity first when it is 0; `-` = no save loaded)")
                show(a, r, lambda r: "\n".join(lines))
            else:
                item, count = a.item, a.count
                if count is not None and (not count.isdigit() or item.lower().startswith("magic")):
                    item, count = item + " " + count, None
                r = check(b.request("give", item=item, count=int(count) if count else None, timeout=30))
                if "done" in r:
                    show(a, r, lambda r: "give %s: %s" % (item, r["done"]))
                else:
                    show(a, r, lambda r: "give %s: %s (had %d%s)%s" % (
                        r["item"], "sent" if r["sent"] else "not sent, already had it", r["had"],
                        ", now %d" % r["now"] if "now" in r else "", " [" + r["prepared"] + "]" if r.get("prepared") else ""))
        elif a.command == "time" and isinstance(a.n, TimeSecs):
            r = check(b.request("time", secs=int(a.n), timeout=15))
            show(a, r, lambda r: "time: %s" % r["done"])
        elif a.command in ("rupees", "health", "hearts", "time"):
            r = check(b.request(a.command, n=a.n, timeout=15))
            show(a, r, lambda r: "%s: %s" % (a.command, r["done"]))
        elif a.command == "magic":
            r = check(b.request("give", item="Magic " + a.what if a.what else "Magic", timeout=15))
            show(a, r, lambda r: "magic: %s" % r["done"])
        elif a.command == "bottle":
            r = check(b.request("give", item="Bottle: " + a.what, timeout=15))
            show(a, r, lambda r: "bottle: %s" % r["done"])
        elif a.command == "equip":
            if a.action == "list":
                show(a, {"ok": True, "items": ASSIGNABLE_ITEMS}, lambda r: " ".join(r["items"]))
                return 0
            if not a.age:
                raise Failed("equip %s AGE (child or adult)" % a.action, 2)
            if a.action == "set" and not a.item:
                raise Failed("equip set AGE ITEM (ITEM: %s)" % " ".join(ASSIGNABLE_ITEMS), 2)
            arg = a.age if a.action == "get" else "%s:%s" % (a.age, assignable_name(a.item))
            r = check(b.request("edit", verb="equipget" if a.action == "get" else "equipset", arg=arg, n=0, timeout=20))
            if a.action == "set" and a.refresh:
                r["refresh"] = pause_cycle(b)
            show(a, r, lambda r: "equip: %s%s" % (r["done"], "; " + r["refresh"] if r.get("refresh") else ""))
        elif a.command == "pouch":
            r = check(b.request("pouch", name=a.name, n=a.n, timeout=15))
            show(a, r, lambda r: "pouch: %s" % r["done"])
        elif a.command == "flag":
            if a.action == "set" and a.value is None:
                raise Failed("flag set NAME VALUE", 2)
            v = {"on": 1, "true": 1, "off": 0, "false": 0}.get(str(a.value).lower(), a.value)
            entries = load_flag_entries(getattr(a, "names", None))
            if a.action == "set" and not re.fullmatch(r"-?\d+", str(v)):   # (an Enum's value: by name or #hash)
                done = edit_paced(b, "flagset", enum_value_arg(a.name, v, entries), 0)
            else:
                done = edit_paced(b, "flagget" if a.action == "get" else "flagset", a.name, int(v) if v is not None else 0)
            r = {"ok": True, "done": enum_value_name(done, a.name, entries)}
            show(a, r, lambda r: "flag: %s" % r["done"])
        elif a.command == "flag64":
            if a.action == "set" and a.value is None:
                raise Failed("flag64 set KEY VALUE", 2)
            key = parse_key64(a.name, load_flag_names(a.names) if a.names or not re.match(r"^(0x[0-9a-fA-F]+|[0-9]+)$", a.name.strip()) else {})
            v = {"on": 1, "true": 1, "off": 0, "false": 0}.get(str(a.value).lower(), a.value)
            done = edit_paced(b, "flag64get" if a.action == "get" else "flag64set", "0x%x" % key, int(v) if v is not None else 0)
            show(a, {"ok": True, "done": done}, lambda r: "flag64: %s" % r["done"])
        elif a.command == "flags":
            names = load_flag_names(a.names)
            if a.action == "diff":
                with open(a.items[0], encoding="utf-8") as f1, open(a.items[1], encoding="utf-8") as f2:
                    d = flags_diff(json.load(f1)["flags"], json.load(f2)["flags"])
                text = json.dumps(d, indent=1, sort_keys=True)
                print(text)
            elif a.action == "set":
                if not a.items:
                    raise Failed("flags set ITEM=VALUE ...  (ITEM: a name, 0x hash, or 64:KEY for a 64-bit flag)", 2)
                done = []
                for k, item in enumerate(a.items):
                    if "=" not in item:
                        raise Failed("flags set: %r is not ITEM=VALUE" % item, 2)
                    name, value = item.rsplit("=", 1)
                    v = int({"on": 1, "true": 1, "off": 0, "false": 0}.get(value.lower(), value))
                    if k:
                        time.sleep(a.gap_ms / 1000.0)
                    if name.startswith("64:"):
                        done.append(edit_paced(b, "flag64set", "0x%x" % parse_key64(name[3:], names), v))
                    else:
                        done.append(edit_paced(b, "flagset", name, v))
                show(a, {"ok": True, "done": done}, lambda r: "\n".join(r["done"]))
            else:
                kind = "bool64" if a.only == "bool64" else a.only or "all"
                r = check(b.request("flags", kind=kind, timeout=60, reply_timeout=60))
                listing = flags_listing(r, names, a.set_only)
                game = b.request("status").get("game") or {}
                doc = {"map": game.get("map"), "set_only": bool(a.set_only), "counts": {k: len(v) for k, v in listing.items()}, "flags": listing}
                text = json.dumps(doc, indent=1, sort_keys=True)
                if a.out:
                    with open(a.out, "w", encoding="utf-8") as f:
                        f.write(text)
                    print("flags: %s: %s" % (a.out, ", ".join("%d %s" % (n, k) for k, n in doc["counts"].items())))
                else:
                    print(text)
        elif a.command == "save":
            if a.action == "info" or a.no_watch:
                r = check(b.request("edit", verb="savehere" if a.action == "here" else "saveinfo", arg=a.args or "", n=0, timeout=20))
                show(a, r, lambda r: "save: %s" % r["done"])
                return 0
            r = save_here(b, a.args, a.wait)
            show(a, r, lambda r: "save: %s" % r["summary"])
            return 0 if r["written"] else 1
        elif a.command in ("take", "setcount"):
            name = item_pouch_name(b, a.item)
            r = check(b.request("edit", verb="take" if a.command == "take" else "pouchset", arg=name, n=a.n if a.n is not None else 0, timeout=20))
            time.sleep(1.2)
            now = [i["have"] for i in check(b.request("items"))["items"] if i["name"] == name]
            r["now"] = now[0] if now else None
            show(a, r, lambda r: "%s: %s; read back after 1.2 s (the game applies it a moment later): %s" % (
                a.command, r["done"], "not an inventory item" if r["now"] is None else r["now"]))
        elif a.command in ("kill", "damage", "enemyhp"):
            actor, row = resolve_actor(b, a.target, scan=not a.no_scan)
            if a.command == "kill":
                verb, n = "actorkill", 0
            else:
                verb, n = ("foehurt" if a.command == "damage" else "foehp"), a.n
            r = check(b.request("edit", verb=verb, arg=actor, n=n, timeout=20))
            show(a, dict(r, actor=actor), lambda r: "%s %s: %s" % (a.command, row["name"] if row else actor, r["done"]))
        elif a.command == "camera":
            if a.mode == "follow":
                actor, _ = resolve_actor(b, a.values[0])
                arg = "follow " + actor
            elif a.mode == "off":
                arg = "off"
            else:
                need = {"aim": 2, "look": 3, "at": 6}[a.mode]
                if len(a.values) != need:
                    raise Failed("camera %s needs %d numbers" % (a.mode, need), 2)
                vals = [float(v) for v in a.values]
                if a.mode == "aim":
                    vals = [math.radians(vals[0]), math.radians(vals[1])]
                arg = a.mode + " " + " ".join("%.6f" % v for v in vals)
            r = check(b.request("edit", verb="camera", arg=arg, n=0, timeout=20))
            show(a, r, lambda r: "camera: %s" % r["done"])
        elif a.command == "event":
            info = json.loads(edit(b, "eventinfo"))
            if a.moving:
                before = list_enemies(b, True)["enemies"]
                time.sleep(a.moving)
                after = {e["id"]: e for e in list_enemies(b, False)["enemies"]}
                info["enemies_moved"] = [e["name"] for e in before if e["id"] in after and
                                         math.hypot(after[e["id"]]["x"] - e["x"], after[e["id"]]["z"] - e["z"]) > 0.05]
                info["enemies_checked"] = len(before)
            show(a, info, lambda r: "event %s; last request %s (%s ms ago); last timeline %s (%s ms ago); %d requests%s" % (
                "PLAYING" if r["playing"] else "none playing", r["request"] or "-", r["request_ms_ago"], r["timeline"] or "-",
                r["timeline_ms_ago"], r["requests"], ("; enemies moved: %s of %d" % (", ".join(r["enemies_moved"]) or "none", r["enemies_checked"]))
                if "enemies_moved" in r else ""))
        elif a.command == "spawn":
            at = dict(zip("xyz", a.at)) if a.at else {}
            r = check(b.request("spawn", name=a.name, dist=a.dist, again=True if a.again else None, yaw=a.yaw if a.at else None,
                                quick=True if a.quick else None, timeout=15, **at))
            if "enemies" in r:
                show(a, r, lambda r: chr(10).join(r["enemies"] + ["", r["help"]]))
            else:
                show(a, r, lambda r: "spawn %s: %s (%s)" % (r["spawned"], "appeared" if r["appeared"] else "not available here", r["detail"]))
        elif a.command == "actorkill":
            r = check(b.request("edit", verb="actorkill", arg=actorkill_arg(a), n=0, timeout=20))
            show(a, dict(r, actor=a.target), lambda r: "actorkill %s: %s" % (a.target, r["done"]))
        elif a.command == "placeholders":
            r = check(b.request("placeholders", timeout=20, **placeholders_args(a)))
            show(a, r, placeholders_text)
        elif a.command == "actors":
            r = check(b.request("actors", timeout=30, **actors_args(a)))
            actors_sorted(r)
            show(a, r, actors_text)
        elif a.command == "labels":
            r = check(b.request("labels", **labels_args(a)))
            show(a, r, lambda x: labels_text(x, getattr(a, "verbose", False)))
        elif a.command == "aim":
            r = aim_request(b, a)
            show(a, r, aim_text)
        elif a.command == "clock":
            if a.op == "watch":
                r = clock_watch(b, a.secs, a.hz, out=None if a.json else sys.stdout)
                if a.json:
                    print(json.dumps(r))
            else:
                if a.op == "log" and not a.arg:
                    raise Failed("clock log on|off", 2)
                r = check(b.request("clock", **({"log": a.arg} if a.op == "log" else {})))
                show(a, r, clock_text)
        elif a.command == "props":
            r = check(b.request("props", name=a.name or None, timeout=30))
            lx, _, lz = r["link"]
            for row in r["props"]:
                row["dist"] = round(math.hypot(row["x"] - lx, row["z"] - lz), 2)
            r["props"].sort(key=lambda row: row["dist"])
            show(a, r, lambda r: chr(10).join(["%d actors%s" % (r["found"], " (first %d listed)" % r["count"] if r["found"] > r["count"] else "")] + [
                "%-34s %9.2f %9.2f %9.2f  %6.1f m  %s" % (row["name"], row["x"], row["y"], row["z"], row["dist"], row["id"]) for row in r["props"][:a.limit]]))
        elif a.command == "enemies":
            r = check(b.request("enemies", scan=False if a.no_scan else None, timeout=15))
            show(a, r, lambda r: json.dumps(r, indent=1))
        elif a.command == "debug":
            r = check(b.request("debug", state=a.state))
            show(a, r, lambda r: "debug overlay %s" % ("on" if r["debug"] else "off"))
        elif a.command == "radar":
            r = check(b.request("radar", **radar_args(a)))
            show(a, r, lambda r: "radar: %(marks)d marks for %(map)r (Link in %(link_map)r, %(live)d live enemies), %(radius)g m, corner %(corner)s, "
                                 "up %(up)s, %(shown_text)s; floating labels %(l3)s (fov %(fov_used).1f deg%(fov_from)s, range %(label_range)g m)"
                                 % dict(r["radar"], shown_text="shown" if r["radar"]["shown"] else "not shown (needs debug on and Link in play)",
                                        l3=("on" if r["radar"].get("view") else "on, no gameplay view yet") if r["radar"].get("labels3d") else "off",
                                        fov_used=r["radar"].get("fov_used", 0),
                                        fov_from=" set" if r["radar"].get("fov") else (", the game's" if r["radar"].get("game_fov") is not None else ", default"),
                                        label_range=r["radar"].get("label_range", 0))
                                 + "; mode %s, %d fits%s" % (r["radar"].get("mode", "?"), len(r["radar"].get("fits", [])),
                                                            ", map mode on" if r["radar"].get("fit") else ""))
        elif a.command == "caption":
            r = check(b.request("caption", test=a.test, expect=a.expect, result=a.result, clear=True if a.clear else None))
            show(a, r, lambda r: "caption %s" % ("shown" if r["caption"] else "cleared"))
        elif a.command == "age":
            r = check(b.request("age", to=a.to, wait=False if a.no_wait else None, timeout=a.timeout))
            if r.get("sent") is False:
                show(a, r, lambda r: "Link is the %s already" % plain_text(r["age"]))
            elif r.get("sent") is None:
                show(a, r, lambda r: "age switch to the %s asked for: wait loading_end to see it reload" % plain_text(r["age"]))
            elif not a.arrive:
                show(a, r, lambda r: "age switch sent: the %s, reloading %s%s" % (
                    plain_text(r["age"]), plain_text(r.get("map") or "-"),
                    "" if r.get("accepted", True) else " (but the game's event manager did not take it)"))
            else:   # (and until the reload's load has ended: in a dungeon the map has the same name for both ages, so
                    # a wait map would be met before the reload; loading_end counts from the ask, so a load already
                    # started when it is asked is still waited out)
                w = check(b.request("wait", timeout=a.arrive, event="loading_end"))
                show(a, dict(r, arrived=w), lambda r: "age switch: the %s, in %s after %d frames (frame %d)" % (
                    plain_text(r["age"]), plain_text(r.get("map") or "-"), w["waited"], w["frame"]))
        elif a.command == "option":
            if a.action == "get":
                r = check(b.request("option_get", name=a.name))
                rows = [r["option"]] if "option" in r else r["options"]
                show(a, r, lambda r: "\n".join("%-28s %4d  %s%s" % (o["key"], o["value"], plain_text(o["text"]),
                                                                    "  (restart)" if o.get("restart") else "") for o in rows))
            else:
                if a.value is None:
                    raise Failed("option set NAME VALUE", 2)
                v = {"on": 1, "true": 1, "off": 0, "false": 0}.get(a.value.lower())
                if v is None:
                    try:
                        v = int(a.value)
                    except ValueError:
                        raise Failed("VALUE: a number, on or off", 2)
                r = check(b.request("option_set", name=a.name, value=v))
                show(a, r, lambda r: "%s %d -> %d (%s)" % (r["option"]["key"], r["was"], r["option"]["value"], r["option"]["text"]))
        elif a.command == "mem":
            if a.action == "read":
                fmt = a.format if a.format in ("hex", "base64") else "hex"
                r = check(b.request("mem_read", addr=a.addr, size=a.size, format=fmt))
                data = bytes.fromhex(r["data"]) if r["format"] == "hex" else __import__("base64").b64decode(r["data"])
                show(a, r, lambda r: format_bytes(data, a.format))
            else:
                raw = a.hex.lower().replace("0x", "")
                try:
                    bytes.fromhex(raw)
                except ValueError:
                    raise Failed("HEX: an even number of hex digits", 2)
                r = check(b.request("mem_write", addr=a.addr, hex=raw))
                show(a, r, lambda r: "wrote %d bytes at %d" % (r["wrote"], r["addr"]))
        elif a.command == "saves":
            r = check(b.request("saves"))
            show(a, r, lambda r: saves_text(r))
        elif a.command == "slots":
            r = check(b.request("saves"))
            if a.thumbs:
                write_thumbs(r, a.thumbs)
            if a.json:
                print(json.dumps(r["slots"]))
            else:
                print(slots_text(r))
        elif a.command == "quit":
            show(a, check(b.request("quit")), lambda r: "quitting")
        elif a.command == "relaunch":
            st = relaunch(b, a.timeout)
            show(a, st, lambda r: "relaunched: answering again after %.1f s (uptime %.1f s)" % (r["after_s"], r["uptime"]))
        elif a.command == "raw":
            req = json.loads(a.request)
            b.next_id += 1
            req.setdefault("id", b.next_id)
            b.send(req)
            while True:
                msg = b.line(float(req.get("timeout", 60)) + 10)
                if msg is None:
                    raise Failed("the game closed the connection", 2)
                if msg.get("id") == req["id"] and "ok" in msg:
                    print(json.dumps(msg))
                    return 0 if msg["ok"] else 1
        elif a.command == "watch":
            # (--log alone: the log lines only; with --events, those and the log lines)
            events = [e for e in (a.events or ("" if a.log else "present,state")).split(",") if e]
            if a.log and "log" not in events:
                events.append("log")
            check(b.request("subscribe", events=events, every=a.every, log=a.log,
                            flags=a.flags.split(",") if a.flags is not None else None,
                            changes=True if a.changes else None))
            n = 0
            while a.count is None or n < a.count:
                msg = b.line(3600 * 24)
                if msg is None:
                    return 0
                if "event" not in msg:
                    continue
                n += 1
                if a.json:
                    print(json.dumps(msg), flush=True)
                elif msg["event"] == "log":
                    print("log    %s" % plain_text(msg["line"]), flush=True)
                elif msg["event"] == "state":
                    print("state  frame %d: %s -> %s" % (msg["frame"], msg["from"], msg["state"]), flush=True)
                elif msg["event"] == "present":
                    print("frame  %d  fps %.1f  %s" % (msg["frame"], msg["fps"], msg["state"]), flush=True)
                elif msg["event"] == "map":
                    print("map    frame %d: %s -> %s" % (msg["frame"], plain_text(msg["from"] or "-"), plain_text(msg["map"])),
                          flush=True)
                elif msg["event"] == "oot":
                    print("game   " + json.dumps(msg["game"], ensure_ascii=True), flush=True)
                else:
                    print(json.dumps(msg), flush=True)
        return 0
    finally:
        b.close()


def launch(a):
    changes = {}
    for kv in a.env:
        if "=" not in kv:
            raise Failed("--env NAME=VALUE", 2)
        k, v = kv.split("=", 1)
        changes[k] = v
    session = start_session(a.game_dir, run=a.run, root=a.root, exe=a.exe, image=a.image, romfs=a.romfs, user=a.user,
                            cwd=a.cwd, data=a.data, save=a.save, slot=a.slot, profile=a.profile, headless=a.headless,
                            sock=a.sock, env=changes, ready=a.ready, timeout=a.timeout,
                            wrapper=json.loads(a.wrapper) if a.wrapper else None, repo_save=a.repo_save, repo=a.repo)
    info = session.info()
    print(json.dumps(info) if a.json else info["socket"])
    return 0


def aim_args(a):
    """the aim request's arguments from the command line (op cast, marker or events)"""
    args = {"op": a.op}
    if a.layers:
        args["layers"] = a.layers
    if a.range is not None:
        args["range"] = a.range
    if a.ray_layer is not None:
        args["ray_layer"] = a.ray_layer
    word = a.state[0] if a.state else None
    if a.op == "cast":
        if a.uv and a.line:
            raise SystemExit("aim: --uv or --line, not both")
        if a.uv:
            args["u"], args["v"] = a.uv
        if a.line:
            args["start"], args["end"] = list(a.line[:3]), list(a.line[3:])
        if a.no_actor:
            args["actor"] = False
    elif a.op == "marker":
        if word not in ("on", "off") or len(a.state) != 1:
            raise SystemExit("aim marker: on or off")
        args["on"] = word == "on"
        if a.step is not None:
            args["step"] = a.step
    elif a.op == "nudge":
        dirs = ("forward", "back", "left", "right", "raise", "lower", "up", "down")
        if len(a.state or []) == 1 and a.state[0] in dirs:
            args["dir"] = a.state[0]
        elif len(a.state or []) == 3:
            try:
                args["d"] = [float(x) for x in a.state]
            except ValueError:
                raise SystemExit("aim nudge: DIR or DX DY DZ")
        else:
            raise SystemExit("aim nudge: %s, or DX DY DZ (metres)" % " | ".join(dirs[:6]))
        if a.step is not None:
            args["step"] = a.step
    elif a.op == "events":
        args = {"op": "events", "since": a.since}
    else:
        args = {"op": a.op}
    return args


def aim_request(b, a):
    """aim, and for events --wait: polled until one comes or the time is up"""
    args = aim_args(a)
    r = check(b.request("aim", timeout=30, **args))
    if a.op in ("place", "remove"):
        r["op_asked"] = a.op
    deadline = time.time() + max(0.0, a.wait or 0.0) if a.op == "events" else 0
    while a.op == "events" and not r.get("events") and time.time() < deadline:
        time.sleep(0.2)
        r = check(b.request("aim", timeout=30, **args))
    return r


def aim_text(r):
    m = r.get("marker") or {}
    mk = "marker %s%s" % ("on" if m.get("on") else "off", (", next event %s" % m["events_next"]) if "events_next" in m else "")
    if "events" in r:
        lines = ["%d events (next %s%s)  %s" % (len(r["events"]), r.get("next"), ", %d lost" % r["lost"] if r.get("lost") else "", mk)]
        for e in r["events"]:
            if e["kind"] in ("place", "remove"):
                yaw = "-" if e.get("yaw_out") is None else "%.3f" % e["yaw_out"]
                face = "" if e.get("yaw_face") is None else "  face %.3f (%s)" % (e["yaw_face"], e.get("face"))
                lines.append("#%d %s (%s) %s at %.3f %.3f %.3f  normal %.2f %.2f %.2f  yaw_out %s%s  %s" % (
                    e["n"], e["kind"], e["via"], e["surface"], *e["pos"], *e["normal"], yaw, face, e["map"]))
            elif e["kind"] == "nudge":
                lines.append("#%d nudge (%s) %+.2f %+.2f %+.2f" % (e["n"], e["via"], *e["d"]))
            else:
                lines.append("#%d %s (%s)" % (e["n"], e["kind"], e["via"]))
        return chr(10).join(lines)
    if "aim" not in r:
        if "d" in r:
            return "nudge %+.3f %+.3f %+.3f sent (%s)" % (*r["d"], mk)
        return (("%s asked (%s)" % (r.get("op_asked", "place"), mk)) if r.get("asked") else mk)
    x = r["aim"]
    if not x.get("hit"):
        return "no hit within %.0f m (%s, layers %s, cast %s us)  %s" % (x["range"], x["from"], x["layers"], x["cast_us"], mk)
    yaw = "-" if x.get("yaw_out") is None else "%.3f" % x["yaw_out"]
    actor = x.get("actor")
    who = ("  actor %s %.2f m" % (actor["name"], actor["dist"])) if actor else ""
    return "hit %s at %.3f %.3f %.3f  normal %.3f %.3f %.3f  dist %.2f m  yaw_out %s  material %d/%d  (cast %s us)%s  %s" % (
        x["surface"], *x["pos"], *x["normal"], x["dist"], yaw, x["material"], x["sub_material"], x["cast_us"], who, mk)


def actors_args(a):
    """the actors request's arguments from the command line (prefixes: --prefix, repeatable, or one comma-separated text)"""
    args = {"name": a.name or None, "limit": a.limit, "all": True if a.all else None}
    prefixes = [p for one in (a.prefix or []) for p in one.replace(",", " ").split()]
    if prefixes:
        args["prefixes"] = prefixes
    if a.near:
        args.update(zip(("x", "y", "z", "r"), a.near))
    return {k: v for k, v in args.items() if v is not None}


def actors_sorted(r):
    """the actors reply's rows nearest Link first, each with dist (the bridge's, or worked out from link for an older bridge)"""
    lx, ly, lz = r["link"]
    for row in r["actors"]:
        if row.get("dist") is None:
            row["dist"] = round(math.sqrt((row["x"] - lx) ** 2 + (row["y"] - ly) ** 2 + (row["z"] - lz) ** 2), 2)
    r["actors"].sort(key=lambda row: row["dist"])
    return r


def actors_text(r):
    head = "%d actors (%d listed, %d walked%s, %s us)%s" % (
        r["found"], r["count"], r["walked"], "" if r["closed"] else ", the walk did not come back to Link", r["walk_us"],
        "  prefixes " + r["prefixes"] if r.get("prefixes") else "")
    return chr(10).join([head] + [
        "%-34s %-19s %-20s %9.2f %9.2f %9.2f  %6.1f m  state %-3s %-18s %s" % (
            row["name"], row.get("hash") if row.get("hash_id") else "-", row.get("hash_id") or "-", row["x"], row["y"], row["z"], row["dist"], row["state"],
            row["anim"] if row.get("anim") is not None else "-", row["id"])
        for row in r["actors"]])


def labels_args(a):
    """the labels request's arguments: op, and the options given (prefixes as a list; [] when --prefix all: every actor)"""
    out = {"op": a.op}
    if a.prefix:
        prefixes = [p for one in a.prefix for p in one.replace(",", " ").split()]
        out["prefixes"] = [] if prefixes == ["all"] else prefixes
    if a.range is not None:
        out["range"] = a.range
    if a.max is not None:
        out["max"] = a.max
    if a.hash is not None:
        out["hash"] = a.hash == "on"
    if a.placed is not None:
        out["placed"] = a.placed == "on"
    if a.spawned:
        spawned = [p for one in a.spawned for p in one.replace(",", " ").split()]
        out["spawned"] = [] if spawned == ["none"] else spawned
    if a.format:
        out["format"] = a.format
    if a.colors:
        out["colors"] = a.colors
    if a.named_only is not None:
        out["named_only"] = a.named_only == "on"
    if a.op == "names":
        if a.clear == bool(a.file):
            raise SystemExit("labels names: give --file F (JSON {\"<hash>\": \"text\"} or TSV <id>TAB<text> lines) or --clear")
        if a.clear:
            out["names"] = ""
        else:
            names_file_check(a.file)
            out["names"] = os.path.abspath(a.file)
    return out


LABEL_KINDS = ("chest", "pot", "grass", "gs", "heart", "item", "enemy", "npc", "object", "scenery")


def label_color_check(c, where):
    """a names-file colour: empty (none), #rrggbb (the # optional) or a kind's name (the bridge's labels palette); exits when not"""
    c = c.strip().lower()
    if c and c not in LABEL_KINDS and not re.fullmatch("#?[0-9a-f]{6}", c):
        raise SystemExit("%s: colour %r is not #rrggbb or one of %s" % (where, c, " ".join(LABEL_KINDS)))


def names_file_check(path):
    """read the names file before sending it (the bridge's host reads it too, from this path): JSON {"<hash>": "text"} or TSV lines
    "<hash>TAB<text>", the hashes decimal or 0x hex, each fitting 64 bits, not 0, at most 4096; exits with the reason when not"""
    try:
        with open(path, encoding="utf-8-sig") as f:
            text = f.read()
    except (OSError, ValueError) as e:
        raise SystemExit("labels names: cannot read %s: %s" % (path, e))
    if text.lstrip().startswith("{"):
        try:
            data = json.loads(text)
        except ValueError as e:
            raise SystemExit("labels names: cannot read %s: %s" % (path, e))
        pairs = list(data.items())
        for k, v in pairs:
            if isinstance(v, dict):
                bad = sorted(set(v) - {"text", "color"})
                if bad or not all(isinstance(x, str) for x in v.values()):
                    raise SystemExit("labels names: %r: an object value takes only the strings text and color" % k)
                label_color_check(v.get("color", ""), "labels names: %r" % k)
            elif not isinstance(v, str):
                raise SystemExit("labels names: %r: the value must be a string, or {\"text\": ..., \"color\": ...}" % k)
    else:
        pairs = []
        for n, line in enumerate(text.splitlines(), 1):
            if line.strip() and not line.startswith("#"):
                k, tab, v = line.partition("	")
                if not tab:
                    raise SystemExit("labels names: %s line %d: no TAB after the hash (a hash must be a hash)" % (path, n))
                v, _, col = v.partition(chr(9))
                label_color_check(col.split(chr(9))[0], "labels names: %s line %d" % (path, n))
                pairs.append((k, v))
    if len(pairs) > 4096:
        raise SystemExit("labels names: %d entries; at most 4096" % len(pairs))
    for k, v in pairs:
        try:
            h = int(k, 16) if k.lower().startswith("0x") else int(k, 10) if k.isdigit() else -1
        except ValueError:
            h = -1
        if not 0 < h < 2 ** 64:
            raise SystemExit("labels names: %r: the key must be a hash (decimal or 0x hex, not 0, under 2**64)" % k)
def clock_text(r):
    """the clock reply as text: a line for the clock, then the events"""
    s = r["clock"]
    if not s.get("have"):
        return "clock: not read (%s); map %s" % (s.get("why", "no clock"), s.get("map", "?"))
    rate = s["rate"]
    rate_text = ("%.2f game s per real s (%.3f per frame)" % (rate["per_sec"], rate["per_frame"]) if rate["valid"] == 1 else
                 "rate unknown (a jump in the last second)" if rate["valid"] < 0 else "rate unknown (not enough samples yet)")
    gate = s.get("gate", {})
    req = s["request"]
    lines = ["clock %s (%d s), day %d, flags %s [%s], record %s, %s; request %d s%s; %s%s; map %s%s" % (
        s["hms"], s["seconds"], s["days"], s["flags"], s["flags_text"], s["record"], rate_text, req["seconds"],
        "" if req["days"] in (0, 0xffffffff) else " day %d" % req["days"],
        " ".join("%s=%s" % (k, "?" if v is None else v) for k, v in gate.items()), "" if s.get("fresh") else " (STALE: Link is not being updated)",
        s.get("map", "?"), ", log on" if s.get("log") else "")]
    for e in s.get("events", []):
        lines.append("  event frame %d: %s day %d flags %s (was %s) %s" % (e["frame"], e["hms"], e["days"], e["flags"], e["was_flags"], e["kind"].strip()))
    return chr(10).join(lines)


def clock_watch(b, secs=10.0, hz=10.0, out=None):
    """Poll `clock` hz times a second for secs and keep a compact series of (frame, seconds, days, flags), one row per new game frame,
    plus the host's own events (each Link update's flag changes and jumps, which a poll can miss). Rows print as they come when out is set."""
    if not (0 < secs <= 3600) or not (1 <= hz <= 30):
        raise Failed("clock watch: --secs 0 to 3600, --hz 1 to 30", 2)
    rows, events, seen, last_frame = [], [], set(), -1
    end = time.monotonic() + secs
    period = 1.0 / hz
    while True:
        t0 = time.monotonic()
        r = check(b.request("clock", since=max(last_frame, 0) if events else -1))
        s = r["clock"]
        if s.get("have"):
            for e in s.get("events", []):
                key = (e["frame"], e["flags"], e["seconds"])
                if key not in seen:
                    seen.add(key)
                    events.append(e)
                    if out:
                        print("event frame %d: %s day %d flags %s (was %s) %s" % (e["frame"], e["hms"], e["days"], e["flags"], e["was_flags"], e["kind"].strip()), file=out)
            if s["frame"] != last_frame:
                last_frame = s["frame"]
                row = {"frame": s["frame"], "seconds": s["seconds"], "days": s["days"], "flags": s["flags"], "fresh": s.get("fresh", True)}
                rows.append(row)
                if out:
                    print("frame %d  %s  day %d  flags %s%s" % (row["frame"], s["hms"], row["days"], row["flags"], "" if row["fresh"] else "  (stale)"), file=out)
        elif out and not rows:
            print("clock: not read yet (%s)" % s.get("why", ""), file=out)
        if t0 + period >= end:
            break
        time.sleep(max(0.0, period - (time.monotonic() - t0)))
    return {"ok": True, "rows": rows, "events": events, "secs": secs, "hz": hz}


def labels_text(r, verbose=True):
    s = r["labels"]
    head = "labels %s: prefixes %s, %s, range %g m, max %d, hash %s (%s), %s names%s%s; %s" % (
        "on" if s["on"] else "off", s["prefixes"] or "(all)",
        ("placed only" + (" + run-time " + s["spawned"] if s.get("spawned") else "")) if s.get("placed", True) else "every actor",
        s["range"], s["max"], "on" if s["hash"] else "off", s.get("format", "hex"), s.get("names_count", 0),
        ", colours " + s["colors"] if s.get("colors", "kind") != "kind" else "", ", named only" if s.get("named_only") else "",
        ("%d shown of %d found (%d walked, %s us)%s" % (s["shown"], s["found"], s["walked"], s["walk_us"], "" if s["view"] else ", no gameplay view yet"))
        if s.get("fresh") else ("no rows yet (the game gives them at Link's updates, 4 a second)" if s["on"] else "nothing drawn"))
    if not verbose:
        rows = s.get("rows", [])
        return head + ("%s(%d rows; --verbose lists them, --json has them with each row's label)" % (chr(10), len(rows)) if rows else "")
    return chr(10).join([head] + ["%-40s %-20s %6.1f m  %s%s" % (
        row["name"], row["hash"] if row.get("hash_id") else "-", row["dist"],
        "%s u %.3f v %.3f" % (row["screen"], row["u"], row["v"]) if row.get("u") is not None else row.get("screen", ""),
        "  %s %s" % (row["kind"], row["color"] or "") if row.get("kind") else "")
        for row in s.get("rows", [])])


def radar_marks_text(marks):
    """[{x, y, z, kind, label, yaw?, box?}] as the bridge's radar marks text: one "v|p x y z label" line each. yaw (degrees, forward
    (sin, cos) across the ground) makes the kind upper-case ("P x y z yaw label"); box (six numbers: min x y z, max x y z in the actor's
    own space, forward +z; API version 46) adds "[x0 y0 z0 x1 y1 z1]" before the label and is drawn turned by the yaw"""
    lines = []
    for m in marks:
        k = "p" if str(m.get("kind", "vanilla")).lower().startswith("p") else "v"
        label = " ".join(str(m.get("label", "")).split())[:15]
        head = "%.3f %.3f %.3f" % (float(m["x"]), float(m["y"]), float(m["z"]))
        if m.get("yaw") is not None:
            k = k.upper()
            head += " %.2f" % float(m["yaw"])
        box = m.get("box")
        if box is not None:
            if len(box) != 6:
                raise SystemExit("radar set: a mark's box is six numbers (min x y z, max x y z)")
            head += " [" + " ".join("%.3f" % float(v) for v in box) + "]"
        lines.append(("%s %s %s" % (k, head, label)).rstrip())
    return "\n".join(lines)


def actorkill_arg(a):
    """edit actorkill's arg: "ID" or, with a guard, "ID NAME x y z" (the bridge refuses an actor that is no longer that one)"""
    if not a.target.lower().startswith("0x"):
        raise SystemExit("actorkill: the actor's id as 0x... (from actors, enemies or spawn's actor_id)")
    if bool(a.name) != bool(a.at):
        raise SystemExit("actorkill: --name and --at go together")
    return a.target if not a.name else "%s %s %.3f %.3f %.3f" % ((a.target, a.name) + tuple(a.at))


def placeholders_spot_line(one, what):
    """one spot, "KIND x y z [yaw]" (spaces or commas), as the bridge's line"""
    f = one.replace(",", " ").split()
    try:
        if len(f) not in (4, 5):
            raise ValueError
        return "%s %.3f %.3f %.3f %.2f" % (f[0], float(f[1]), float(f[2]), float(f[3]), float(f[4]) if len(f) == 5 else 0.0)
    except ValueError:
        raise SystemExit("placeholders %s: %r is not KIND X Y Z [YAW] (yaw in degrees)" % (what, one))


def placeholders_spots_text(a):
    """the bridge's spots text: one "KIND x y z yaw" line each, from --spots (a file, - for stdin: either a JSON list of
    {kind, x, y, z, yaw?} or lines "KIND x y z [yaw]", blank lines and # comments skipped) and --spot"""
    lines = []
    if a.spots:
        text = sys.stdin.read() if a.spots == "-" else open(a.spots, encoding="utf-8-sig").read()
        if text.lstrip().startswith("["):
            for m in json.loads(text):
                lines.append("%s %.3f %.3f %.3f %.2f" % (m["kind"], float(m["x"]), float(m["y"]), float(m["z"]), float(m.get("yaw", 0))))
        else:
            for one in text.splitlines():
                if one.strip() and not one.lstrip().startswith("#"):
                    lines.append(placeholders_spot_line(one, "--spots"))
    for one in a.spot:
        lines.append(placeholders_spot_line(one, "--spot"))
    return "\n".join(lines)


def placeholders_args(a):
    out = {}
    for k in ("range", "cap"):
        if getattr(a, k) is not None:
            out[k] = getattr(a, k)
    if a.op == "set":
        if not a.map:
            raise SystemExit("placeholders set: --map is needed")
        out.update(op="set", map=a.map, spots=placeholders_spots_text(a))
        if a.on:
            out["on"] = a.on == "on"
    else:
        out["op"] = a.op
    return out


def placeholders_text(r):
    p = r["placeholders"]
    head = ("placeholders %s: %d model(s) tracked (%d held, %d being removed) for %d spot(s) of %r (Link in %r), range %g m, cap %d; made %d, removed %d (confirmed gone), "
            "asked to go %d, stuck %d, failed %d%s%s\nin the game now: %d display actor(s), %d drawn, %d not ours (%d drawn)\nlast: %s" % (
                "on" if p["on"] else "off", p["models"], p.get("held_n", p["models"]), p.get("removing_n", 0), p["spots"], p["map"], p["link_map"], p["range"], p["cap"],
                p["made"], p["removed"], p.get("requested", 0), p.get("stuck", 0), p["failed"],
                ", skipped kinds " + ",".join(p["skipped_kinds"]) if p.get("skipped_kinds") else "",
                "; %d line(s) of the spots were not understood" % p["skipped"] if p.get("skipped") else "",
                p.get("in_game", 0), p.get("drawn_in_game", 0), p.get("orphans", 0), p.get("orphans_drawn", 0), p.get("last") or "-"))
    rows = ["  held     %s %s at %.1f %.1f %.1f state %s %s" % (h["id"], h["kind"], h["x"], h["y"], h["z"], h.get("state", "?"), h.get("st", "")) for h in p.get("held", [])]
    rows += ["  %-8s %s %s asked %s ms ago, now %s (state %s)" % (h.get("phase", "removing"), h["id"], h["kind"], h.get("asked_ms_ago", "?"), h.get("st", "?"), h.get("state", "?"))
             for h in p.get("pending", [])]
    out = head + ("\n" + "\n".join(rows) if rows else "")
    c = r.get("check")
    if c is not None:
        if "error" in c:
            return out + "\ncheck: refused: " + c["error"]
        out += "\ncheck: %s: %d held, %d removing; %d in the scene, %d drawn (cap %d: %s)" % (
            "OK" if c["ok"] else "PROBLEM", c["held"], c["removing"], c["in_game"], c["drawn_in_game"], c["cap"], "holds" if c["cap_holds"] else "EXCEEDED")
        for m in c["models"]:
            out += "\n  %s %s %s st=%s state=%s drawn=%s at_spot=%s y=%.1f (spot %.1f)" % (m["phase"], m["id"], m["kind"], m["st"], m["state"], m["drawn"], m["at_spot"], m["y"], m["spot_y"])
        for o in c["orphans"]:
            out += "\n  NOT OURS %s %s state=%s drawn=%s at %.1f %.1f %.1f" % (o["id"], o["name"], o["state"], o["drawn"], o["x"], o["y"], o["z"])
    return out


def radar_args(a):
    if a.op == "set":
        if not a.map:
            raise SystemExit("radar set: --map is needed")
        marks = []
        if a.marks:
            marks = json.load(sys.stdin if a.marks == "-" else open(a.marks, encoding="utf-8"))
        for one in a.mark:
            f = one.split(",", 4)
            marks.append({"kind": "placed" if f[0].lower().startswith("p") else "vanilla", "x": f[1], "y": f[2], "z": f[3], "label": f[4] if len(f) > 4 else ""})
        return {"op": "set", "map": a.map, "marks": radar_marks_text(marks)}
    if a.op == "options":
        out = {"op": "options"}
        for k in ("radius", "size", "corner", "up", "fov", "label_range", "mode"):
            if getattr(a, k) is not None:
                out[k] = getattr(a, k)
        for k in ("labels", "live", "show", "labels3d"):
            if getattr(a, k) is not None:
                out[k] = getattr(a, k) == "on"
        return out
    if a.op == "fit":
        if not a.map:
            raise SystemExit("radar fit: --map is needed")
        out = {"op": "fit", "map": a.map}
        if a.clear:
            out["clear"] = True
            return out
        if a.affine:
            f = [float(v) for v in a.affine.replace(",", " ").split()]
            if len(f) != 6:
                raise SystemExit("radar fit: --affine takes six numbers ux,uz,u0,vx,vz,v0")
            out.update(zip(("ux", "uz", "u0", "vx", "vz", "v0"), f))
        elif None in (a.a, a.b, a.c, a.d):
            raise SystemExit("radar fit: --a --b --c --d (u = a x + c, v = b z + d) or --affine")
        else:
            out.update(a=a.a, b=a.b, c=a.c, d=a.d)
        for k in ("ylo", "yhi"):
            if getattr(a, k) is not None:
                out[k] = getattr(a, k)
        if a.clip:
            out["clip"] = " ".join(a.clip.replace(",", " ").split())
        return out
    return {"op": a.op}


def utf8_output():
    """Write UTF-8 to stdout and stderr, so a log line or an actor name with non-ASCII text does not crash the client on a
    console with another code page (it needed PYTHONIOENCODING=utf8); bad characters are replaced, never raised"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError, OSError):
            pass


def hoist_global_options(argv):
    """--json and --json-out FILE (or --json-out=FILE) given after the command are moved in front of it, where argparse takes them, so
    both `--json-out F placeholders get` and `placeholders get --json-out F` work"""
    front, rest, i = [], [], 0
    while i < len(argv):
        x = argv[i]
        if x == "--":
            rest += argv[i:]
            break
        if x == "--json" or x.startswith("--json-out="):
            front.append(x)
        elif x == "--json-out" and i + 1 < len(argv):
            front += [x, argv[i + 1]]
            i += 1
        else:
            rest.append(x)
        i += 1
    return front + rest


def main(argv=None):
    utf8_output()
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--sock", help="the bridge's socket (default $HOS_CONTROL)")
    p.add_argument("--run", help="an existing run folder to re-attach to")
    p.add_argument("--json", action="store_true", help="the replies as JSON lines")
    p.add_argument("--json-out", metavar="FILE", help="also write a reply's JSON to FILE as plain UTF-8, no BOM (use this instead of piping --json in Windows PowerShell, which adds a BOM)")
    sub = p.add_subparsers(dest="command", required=True)

    def finite_float(text):
        value = float(text)
        if not math.isfinite(value):
            raise argparse.ArgumentTypeError("expected a finite number")
        return value

    def inputs(q):
        q.add_argument("--frames", type=int, default=8)
        q.add_argument("--at", type=int, default=0, help="frames from the next controller read")
        q.add_argument("--exclusive", action=argparse.BooleanOptionalAction, default=None,
                       help="the player's own devices left out meanwhile (default for test runs)")
        q.add_argument("--no-wait", action="store_true", help="reply as soon as it is queued")
        q.add_argument("--timeout", type=finite_float)

    q = sub.add_parser("launch", help="start a game folder with the bridge on")
    q.add_argument("game_dir")
    q.add_argument("--exe", help="the game executable, instead of finding it in GAME_DIR")
    q.add_argument("--image", help="an explicit image.bin (the game's positional image argument)")
    q.add_argument("--romfs", help="the game's --romfs folder")
    q.add_argument("--user", help="the game's --user folder, on Linux and Windows")
    q.add_argument("--data", help="XDG_DATA_HOME for the run (its saves)")
    which = q.add_mutually_exclusive_group()
    which.add_argument("--save", help="a save folder (<data>/longshot/save/<user id>) copied in first (Linux); the source is "
                                  "only read")
    which.add_argument("--repo-save", metavar="NAME", help="a save in the repository (assets/saves/NAME): its slot_00 "
                       "alone copied in first, as --save (the game makes account.sav and option.sav)")
    q.add_argument("--repo", metavar="DIR", help="with --repo-save: the checkout whose assets/saves it is in (default this "
                   "script's)")
    q.add_argument("--slot", help="with --save: that slot alone (03 or slot_03), so Continue loads it")
    q.add_argument("--run", default=argparse.SUPPRESS, help="a new or empty run folder")
    q.add_argument("--root", help="parent for unique run folders (default runs/control in the development folder)")
    q.add_argument("--profile", choices=["default", "test"], default="default")
    q.add_argument("--ready", choices=["bridge", "present", "play"], default="bridge")
    q.add_argument("--cwd", help="working/cache folder; needs --image")
    q.add_argument("--wrapper", help="JSON argv prefix around the lifetime supervisor, for admission")
    q.add_argument("--headless", action="store_true")
    q.add_argument("--env", action="append", default=[], metavar="NAME=VALUE")
    q.add_argument("--timeout", type=float, default=600, help="seconds to wait for the bridge (shaders may be prepared first)")
    sub.add_parser("status")
    q = sub.add_parser("press")
    q.add_argument("buttons", help="A, A+B, ZL+LUP, LX=-16000 ...")
    inputs(q)
    q = sub.add_parser("stick")
    q.add_argument("which", choices=["L", "R", "l", "r"])
    q.add_argument("x", type=finite_float)
    q.add_argument("y", type=finite_float)
    inputs(q)
    q = sub.add_parser("sequence")
    q.add_argument("script", help="<at>:<buttons>[/<frames>],...")
    q.add_argument("--hos", action="store_true", help="times in seconds and holds in ms, as HOS_INPUT_SCRIPT")
    q.add_argument("--exclusive", action=argparse.BooleanOptionalAction, default=None)
    q.add_argument("--no-wait", action="store_true")
    q.add_argument("--timeout", type=finite_float)
    q = sub.add_parser("release", help="let go of this client's queued inputs and those of clients gone")
    q.add_argument("--all", action="store_true", help="every client's, also those still connected")
    q = sub.add_parser("shot")
    q.add_argument("path", nargs="?")
    q.add_argument("--after", type=int, help="the first present after this frame")
    q.add_argument("--timeout", type=finite_float)
    q = sub.add_parser("wait")
    q.add_argument("event", choices=["present", "frame", "in_play", "state", "loading_start", "loading_end", "change", "map"])
    q.add_argument("--frames", type=int)
    q.add_argument("--frame", type=int)
    q.add_argument("--state")
    q.add_argument("--map", help="map: until the game is in this map (default: any other map than now)")
    q.add_argument("--timeout", type=finite_float, default=60)
    q = sub.add_parser("option")
    q.add_argument("action", choices=["get", "set"])
    q.add_argument("name", nargs="?")
    q.add_argument("value", nargs="?")
    q = sub.add_parser("watch")
    q.add_argument("--events", help="present,state,log,map,oot (default present,state; with --log alone, log)")
    q.add_argument("--every", type=int, default=60)
    q.add_argument("--log", help="log lines that contain this text (adds log to the events)")
    q.add_argument("--count", type=int, help="stop after this many events")
    q.add_argument("--flags", help="with --events oot: comma-separated flag names or 0x and eight hex digits")
    q.add_argument("--changes", action="store_true", help="with --events oot: changed Bool/Int/Enum/UInt flags")
    q = sub.add_parser("mem")
    q.add_argument("action", choices=["read", "write"])
    q.add_argument("addr", help="a guest address, decimal or 0x...")
    q.add_argument("size", nargs="?", help="read: how many bytes")
    q.add_argument("hex", nargs="?", help="write: the bytes as hex")
    q.add_argument("--format", default="hex", choices=["hex", "base64", "u8", "u16", "u32", "u64", "f32"],
                   help="read: how to print the bytes")
    q = sub.add_parser("teleport", help="(OoT) the debug teleport: a destination's index or map; none lists them")
    q.add_argument("to", nargs="?")
    q.add_argument("--timeout", type=finite_float, default=10, help="seconds for the game to take it (it does in play)")
    q.add_argument("--arrive", type=finite_float, metavar="SECS", help="then wait up to SECS until the game is in the map")
    q.add_argument("--no-wait", action="store_true", help="reply once asked, without whether the game took it")
    q = sub.add_parser("warp", help="(OoT) move Link to X Y Z in this map (metres, as status's pos)")
    q.add_argument("x", type=finite_float)
    q.add_argument("y", type=finite_float)
    q.add_argument("z", type=finite_float)
    q.add_argument("--timeout", type=finite_float, default=10, help="seconds for the game to take it (it does in play)")
    q = sub.add_parser("give", help="(OoT) an item, COUNT (1 to 63) of a quantity, Magic [full|double|N], \"Bottle: Fairy\", a bag; none: lists everything")
    q.add_argument("item", nargs="?")
    q.add_argument("count", nargs="?")
    for name, helptext in (("rupees", "set the rupee count"), ("health", "hearts Link has now (2.5 allowed)"),
                           ("hearts", "maximum hearts"), ("time", "the world clock: an hour 0 to 23, day, noon, night, midnight, dawn, dusk, or hh:mm[:ss]; the game stores a request, read `clock`")):
        q = sub.add_parser(name, help="(OoT) " + helptext)
        q.add_argument("n", type=float if name in ("health", "hearts") else time_arg if name == "time" else int)
    q = sub.add_parser("magic", help="(OoT) magic meter and fill; full, double or an amount")
    q.add_argument("what", nargs="?")
    q = sub.add_parser("bottle", help="(OoT) a bottle holding: Fairy, Red Potion, Green Potion, Blue Potion, Blue Fire, Fish, Bug, Poe, Big Poe, Milk, Half Milk")
    q.add_argument("what")
    q = sub.add_parser("pouch", help="(OoT) a pouch content by the game's name, n > 0 adds, n < 0 removes")
    q.add_argument("name")
    q.add_argument("n", type=int, nargs="?", default=1)
    q = sub.add_parser("equip", help="(OoT) the item assigned to the X slot, per age: get AGE | set AGE ITEM | list (AGE child or adult; ITEM a value of PlayerStatus.AssignableItem: SlingShot, DekuNut, Bow ... any case, or #hash)")
    q.add_argument("action", choices=["get", "set", "list"])
    q.add_argument("age", nargs="?", choices=["child", "adult"])
    q.add_argument("item", nargs="?")
    q.add_argument("--refresh", action="store_true", help="set: then open and close the pause menu (two PLUS presses) so the HUD's X icon shows the item; only when Link is in play with no event")
    q = sub.add_parser("flag", help="(OoT) read or write a saved game flag by name (HavePlayedEvent.*, IsGet.*, PlayerStatus.* ...) or 0x hash")
    q.add_argument("action", choices=["get", "set"])
    q.add_argument("name")
    q.add_argument("value", nargs="?", help="set: 1/0/on/off for a bool, a number for an int, a value name or #hash for an Enum")
    q.add_argument("--names", metavar="FILE", help="flag-names.json, for an Enum's value names (default: $LONGSHOT_FLAG_NAMES)")
    q = sub.add_parser("flag64", help="(OoT) read or write a 64-bit-key Bool (Bool64bitKey: pots, Gold Skulltulas ...) by its key (decimal or 0x hex) or a name")
    q.add_argument("action", choices=["get", "set"])
    q.add_argument("name")
    q.add_argument("value", nargs="?", help="set: 1/0/on/off")
    q.add_argument("--names", metavar="FILE", help="flag-names.json (default: $LONGSHOT_FLAG_NAMES)")
    q = sub.add_parser("flags", help="(OoT) dump every Bool, Int and 64-bit Bool (dump), compare two dumps (diff A B), or write several (set ITEM=VALUE ...)")
    q.add_argument("action", choices=["dump", "diff", "set"])
    q.add_argument("items", nargs="*")
    q.add_argument("--set-only", action="store_true", help="dump: only the Bools that are on, Ints that are not 0, and 64-bit Bools that are set")
    q.add_argument("--only", choices=["bool", "int", "bool64"], help="dump: one kind")
    q.add_argument("--out", metavar="FILE", help="dump: write the JSON here")
    q.add_argument("--names", metavar="FILE", help="flag-names.json (default: $LONGSHOT_FLAG_NAMES)")
    q.add_argument("--gap-ms", type=float, default=50, help="set: wait between writes (the game's flag queue overflowed under bursts)")
    q = sub.add_parser("save", help="(OoT) here: the game's own save request made again now (writes progress.sav at Link's place); info: the requests seen")
    q.add_argument("action", choices=["here", "info"])
    q.add_argument("args", nargs="?", help="here: none (try each noted request in turn until a save file changes), transition, #K, or 'REASON MODE'")
    q.add_argument("--wait", type=float, default=12.0, help="here: seconds to watch the save folder for each request tried (default 8)")
    q.add_argument("--no-watch", action="store_true", help="here: send the request and do not watch the save folder")
    q = sub.add_parser("take", help="(OoT) remove an item (all of it, or N): a label such as 'Deku Shield', or a pouch content name")
    q.add_argument("item")
    q.add_argument("n", type=int, nargs="?")
    q = sub.add_parser("setcount", help="(OoT) set a pouch content's count to N (the pouch call's own add/remove)")
    q.add_argument("item")
    q.add_argument("n", type=int)
    for name, helptext in (("kill", "set an enemy's life to 0"), ("damage", "subtract N from an enemy's life (the game's units: see enemies hp)"),
                           ("enemyhp", "set an enemy's life to N")):
        q = sub.add_parser(name, help="(OoT) " + helptext + "; TARGET: an enemies list number, a name (the nearest match) or a 0x id")
        q.add_argument("target")
        if name != "kill":
            q.add_argument("n", type=int)
        q.add_argument("--no-scan", action="store_true", help="use the last scan (a scan is a hitch)")
    q = sub.add_parser("camera", help="(OoT) point the picture's camera: off | aim YAW_DEG PITCH_DEG | look X Y Z | at EX EY EZ TX TY TZ | follow ENEMY (game camera and Link untouched)")
    q.add_argument("mode", choices=["off", "aim", "look", "at", "follow"])
    q.add_argument("values", nargs="*")
    q = sub.add_parser("event", help="(OoT) whether an event plays and the last event request and timeline names; --moving S: which enemies moved in S seconds")
    q.add_argument("--moving", type=float)
    q = sub.add_parser("spawn", help="(OoT) create an actor in front of Link (or at --at) by its pack's name")
    q.add_argument("name", nargs="?")
    q.add_argument("--dist", type=float, default=None, help="how far in front of Link (default 4)")
    q.add_argument("--again", action="store_true", help="the last spawned name again")
    q.add_argument("--at", type=finite_float, nargs=3, metavar=("X", "Y", "Z"), help="at this place (metres, as status's pos) instead of in front of Link")
    q.add_argument("--yaw", type=finite_float, default=0.0, help="with --at: facing, radians, forward = (sin, cos)")
    q.add_argument("--quick", action="store_true", help="with --at: return once the game takes the request, without looking for the actor (for batches; check with enemies)")
    q = sub.add_parser("actors", help="(OoT) the game's actor list (every actor, walked from Link: no heap scan): name, id, x y z, "
                       "state, placement hash, animation, nearest first")
    q.add_argument("--name", help="a part of the name (case ignored)")
    q.add_argument("--prefix", action="append", metavar="P", help="only names starting with P (Enemy_, Obj_, Npc_, Item_ ...; case ignored); repeat, "
                   "or commas: Enemy_,Obj_ (at most 8)")
    q.add_argument("--near", nargs=4, type=float, metavar=("X", "Y", "Z", "R"), help="only those within R of X Y Z")
    q.add_argument("--limit", type=int, default=800, help="rows (the nearest Link are kept; default and most 800)")
    q.add_argument("--all", action="store_true", help="also actors going away (state 7 to 11)")
    q = sub.add_parser("clock", help="(OoT) the game's world clock: hh:mm:ss, days, the time object's flag word, the rate, the gate flags, the map; "
                       "`clock log on|off` writes host log lines; `clock watch` records a (frame, seconds, days, flags) series")
    q.add_argument("op", nargs="?", choices=["get", "log", "watch"], default="get")
    q.add_argument("arg", nargs="?", choices=["on", "off"], help="with log")
    q.add_argument("--secs", type=finite_float, default=10.0, help="watch: how long (default 10)")
    q.add_argument("--hz", type=finite_float, default=10.0, help="watch: polls a second (1 to 30, default 10)")
    q = sub.add_parser("labels", help="(OoT) floating labels \"Name  0x<placement hash>\" over the actors in view, nearest "
                       "Link first, 4 updates a second (no `debug on` needed; off by default)")
    q.add_argument("op", nargs="?", choices=["get", "on", "off", "names"], default="get")
    q.add_argument("--file", help="names: a JSON file {\"<decimal or 0xhex hash>\": \"text\"} or TSV lines <id>TAB<text>: the label's text per placement hash")
    q.add_argument("--clear", action="store_true", help="names: forget the table")
    q.add_argument("--format", choices=["hex", "dec", "both"], help="how the id is written: hex 0x... (default), dec (the decimal hash id), both")
    q.add_argument("--colors", choices=["kind", "off"], help="text colour: kind (default: by the actor's kind, or the names table's colour for a hash), off (every label light blue)")
    q.add_argument("--named-only", dest="named_only", nargs="?", const="on", choices=["on", "off"], help="only placed actors whose hash is in the names table (default off)")
    q.add_argument("--prefix", action="append", metavar="P", help="only names starting with P (repeat, or commas; `all` for every actor); kept until changed")
    q.add_argument("--range", type=float, help="metres from Link (1 to 200, default 25)")
    q.add_argument("--max", type=int, help="labels at most, the nearest kept (1 to 64, default 40)")
    q.add_argument("--hash", choices=["on", "off"], help="the placement hash in the text (default on)")
    q.add_argument("--placed", choices=["on", "off"], help="on (default): only actors with a placement hash; off: every actor (Link's "
                   "attachments, cameras ...)")
    q.add_argument("--verbose", action="store_true", help="print each row too (default: the summary line; --json has the rows)")
    q.add_argument("--spawned", action="append", metavar="P", help="with --placed on: run-time actors starting with P too (a bridge spawn: "
                   "Enemy_); `none` clears")
    q = sub.add_parser("aim", help="(OoT) where the camera aims: a ray from the picture's centre (or --uv, or --line) into the "
                       "game's own collision (its own ray query): pos, normal, dist, surface, yaw_out, material, nearest actor. "
                       "marker on|off: an in-game crosshair at the hit; while it is on, B (the game's put away) taps to place and holds 0.6 s to "
                       "remove the nearest marker (HOS_AIM_PLACE_BTN, HOS_AIM_REMOVE_BTN), ZL+ZR+A (or F2) is a place request, ZL+ZR+d-pad "
                       "(R/L up/down) a nudge of step metres, ZL+ZR+B an undo (the bridge's press and sequence drive them too); place, remove, "
                       "nudge DIR|DX DY DZ and undo make the same events from here (place and remove events carry yaw_face: toward Link, out of "
                       "a wall); events [--since N] [--wait S] lists them")
    q.add_argument("op", nargs="?", choices=["cast", "marker", "place", "remove", "nudge", "undo", "events"], default="cast")
    q.add_argument("state", nargs="*", help="marker: on or off; nudge: forward back left right raise lower (camera-relative, --step "
                   "metres), or DX DY DZ in metres")
    q.add_argument("--uv", nargs=2, type=float, metavar=("U", "V"), help="the point of the picture (shares, 0 0 top left; default 0.5 0.5, its centre)")
    q.add_argument("--line", nargs=6, type=float, metavar=("SX", "SY", "SZ", "EX", "EY", "EZ"), help="cast from S to E instead of from the camera")
    q.add_argument("--range", type=float, help="metres from the eye (0.5 to 2000, default 100)")
    q.add_argument("--layers", help="solid (default: ground and objects), all (characters and water too, never Link), or the game's layer "
                   "names / bits, commas or +: GroundObject+Character")
    q.add_argument("--ray-layer", type=int, help="the ray's own layer (0 to 21; default 0; the CastRay node's 14 and 5 never hit)")
    q.add_argument("--no-actor", action="store_true", help="cast: do not name the nearest actor to the hit")
    q.add_argument("--step", type=float, help="marker: the pad's nudge in metres (default 0.25)")
    q.add_argument("--since", type=int, default=0, help="events: those numbered above N (default 0: all kept)")
    q.add_argument("--wait", type=float, default=0, help="events: wait up to S seconds for one (polls 5 times a second)")
    q = sub.add_parser("props", help="(OoT) the actors of this map whose pack name holds NAME (any actor, not only enemies), with positions, nearest first")
    q.add_argument("name", nargs="?", default="")
    q.add_argument("--limit", type=int, default=40, help="rows shown (default 40; --json gives all)")
    q = sub.add_parser("enemies", help="(OoT) every live enemy actor as JSON: name, id, x y z, hp, max_hp, atk, atk_b, anim, anim_frame, anim_rate, "
                       "brain, state, serial, hash, Link, host time, game_frame")
    q.add_argument("--no-scan", action="store_true", help="read the objects of the last scan again (fast)")
    q = sub.add_parser("debug", help="the overlay: Link's place and the enemies near him (on, off; none shows which)")
    q.add_argument("state", nargs="?", choices=["on", "off"])
    q = sub.add_parser("radar", help="(OoT) the debug radar drawn while `debug on`: markers for a map (set, clear), its look (options), or its state")
    q.add_argument("op", nargs="?", choices=["get", "set", "clear", "options", "fit"], default="get")
    q.add_argument("--map", help="set: the map the markers are for (status's game.map)")
    q.add_argument("--marks", help="set: a JSON file of [{x, y, z, kind: vanilla|placed, label, yaw (degrees, optional), box (six numbers min x y z max x y z, optional)}] (- for stdin)")
    q.add_argument("--mark", action="append", default=[], metavar="K,X,Y,Z[,LABEL]", help="set: one marker (K v or p); may repeat")
    q.add_argument("--radius", type=float, help="options: world units to the rim (30)")
    q.add_argument("--size", type=float, help="options: the rim's radius as a share of the window's height (0.13)")
    q.add_argument("--corner", choices=["br", "bl", "tr", "tl"])
    q.add_argument("--up", choices=["north", "south", "link"], help="north: world -z up; south: +z up; link: Link's heading up")
    q.add_argument("--fov", type=float, help="options: the floating labels' vertical field of view in degrees (0: the game's camera angle, else 50)")
    q.add_argument("--label-range", dest="label_range", type=float, help="options: the furthest marker the floating labels show (world units from the eye, 40)")
    for flag in ("labels", "live", "show", "labels3d"):
        q.add_argument("--" + flag, choices=["on", "off"])
    q.add_argument("--mode", choices=["auto", "disc", "map"], help="options: map mode over the game's minimap where a fit holds (auto, map) or the disc")
    for k in ("a", "b", "c", "d"):
        q.add_argument("--" + k, type=float, help="fit: u = a x + c, v = b z + d (u, v shares of the picture's width and height)")
    q.add_argument("--affine", metavar="UX,UZ,U0,VX,VZ,V0", help="fit: a whole affine u = ux x + uz z + u0, v = vx x + vz z + v0")
    q.add_argument("--ylo", type=float, help="fit: the lowest Link height it holds for (a floor's band)")
    q.add_argument("--yhi", type=float, help="fit: the highest Link height it holds for")
    q.add_argument("--clip", metavar="U0,V0,U1,V1", help="fit: the minimap's square in picture shares")
    q.add_argument("--clear", action="store_true", help="fit: drop the map's fits")
    q = sub.add_parser("actorkill", help="(OoT) take any listed actor away by its id; an actor with no life component gets the game's own delete request and is hidden")
    q.add_argument("target", help="the actor's id, 0x...")
    q.add_argument("--name", help="with --at: refuse unless the actor still has this name (a recycled slot)")
    q.add_argument("--at", nargs=3, type=float, metavar=("X", "Y", "Z"), help="with --name: and is within 3 m of this place")
    q = sub.add_parser("placeholders", help="(OoT) a <Kind>_Dictionary display model at each enemy-marker spot within range of Link")
    q.add_argument("op", nargs="?", choices=["get", "set", "on", "off", "options", "clear", "check", "sweep"], default="get")
    q.add_argument("--map", help="set: the map the spots are for (status's game.map)")
    q.add_argument("--spots", help="set: a file (- for stdin) of lines \"KIND x y z [yaw]\" (yaw in degrees; spaces or commas; # comments), or a JSON list [{kind, x, y, z, yaw?}]")
    q.add_argument("--spot", action="append", default=[], metavar="KIND,X,Y,Z[,YAW]", help="set: one spot; may repeat")
    q.add_argument("--on", choices=["on", "off"], help="set: switch it on or off in the same call")
    q.add_argument("--range", type=float, help="metres from Link a spot gets its model (25; 1 to 80)")
    q.add_argument("--cap", type=int, help="most models at once (8; 1 to 24)")
    q = sub.add_parser("caption", help="an on-screen panel at the bottom left: the test, what it expects, the result (none: clear)")
    q.add_argument("--test", help="what test is running (a new test clears the result)")
    q.add_argument("--expect", help="the outcome it looks for")
    q.add_argument("--result", help="the result: green from PASS, red from FAIL, yellow otherwise")
    q.add_argument("--clear", action="store_true", help="take the panel down")
    q = sub.add_parser("age", help="(OoT) the Debug tab's Switch age: child or adult (none: the other age)")
    q.add_argument("to", nargs="?", choices=["child", "adult"])
    q.add_argument("--timeout", type=finite_float, default=10, help="seconds for the game to take it (it does in play)")
    q.add_argument("--arrive", type=finite_float, metavar="SECS", help="then wait up to SECS until the map has reloaded (its "
                   "load ended)")
    q.add_argument("--no-wait", action="store_true", help="reply once asked, without whether the game took it")
    q = sub.add_parser("saves", help="the save folder the game uses: its files, newest slot first")
    q.add_argument("--repo", nargs="?", const="", metavar="DIR", help="the saves in the repository instead (assets/saves, "
                   "no game needed): each with its README's first line; DIR another checkout")
    q = sub.add_parser("slots", help="the save slots: last written, sizes, scene; * the newest (Continue's)")
    q.add_argument("--thumbs", metavar="DIR", help="each slot's file-select picture written there as slot_NN.jpg")
    sub.add_parser("quit")
    q = sub.add_parser("relaunch", help="the game starts again (the Insert menu's Restart now); back when it answers")
    q.add_argument("--timeout", type=float, default=120, help="seconds for the game started again to answer")
    q = sub.add_parser("raw")
    q.add_argument("request", help="a JSON request object")
    q = sub.add_parser("runs", help="list run manifests under a root")
    q.add_argument("root", nargs="?")
    sub.add_parser("show", help="show --run's manifest")
    sub.add_parser("finish", help="mark an orphaned dead run finished (exit code unknown)")
    q = sub.add_parser("stop", help="ask --run's owner to quit and wait; never kill an externally attached process")
    q.add_argument("--timeout", type=float, default=10)
    q.add_argument("--terminate", action="store_true", help="allow the original owner to terminate, then kill, its child")
    q = sub.add_parser("log", help="read --run's log without a bridge command")
    q.add_argument("--lines", type=int, default=100)
    q.add_argument("--since", type=int, help="byte cursor returned by the previous read")
    q.add_argument("--bytes", type=int, default=65536, help="read/output bound, at most 1048576")
    q.add_argument("--expect", help="wait for text after --since")
    q.add_argument("--regex", action="store_true")
    q.add_argument("--timeout", type=float, default=10)
    a = p.parse_args(hoist_global_options(sys.argv[1:] if argv is None else list(argv)))
    try:
        return run(a)
    except Failed as e:
        print("longshot_ctl: %s" % e, file=sys.stderr)
        return e.code
    except (BrokenPipeError, ConnectionResetError):
        print("longshot_ctl: the game closed the connection", file=sys.stderr)
        return 2
    except json.JSONDecodeError as e:
        print("longshot_ctl: not JSON: %s" % e, file=sys.stderr)
        return 2
    except OSError as e:
        print("longshot_ctl: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
