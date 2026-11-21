"""Import OoT Randomizer's logic, names and texts into the randomizer mod's src/data/ (TypeScript modules).

    python -I tools/import_ootr.py <OoT-Randomizer checkout> [--out src/data]

OoT Randomizer (github.com/OoTRandomizer/OoT-Randomizer) is MIT licensed at its top level (its bin/ tools are GPLv2+;
nothing is read from them). This reads, as data, never running any of OoTR's code (Python files are parsed with `ast`):

- data/World/*.json (not the MQ files): regions, their locations', events' and exits' rules (OoTR's rule language)
- data/LogicHelpers.json: the rule helpers
- LocationList.py: each location's name, type, vanilla item and categories (OoTR's ROM addresses, scenes and actor
  ids are left out: they are the N64 game's, and this mod has no use for them)
- ItemList.py: each item's name, type, progression flag and the special fields the logic and pool use
- SettingsList.py: each setting's name, kind, default, choices and range
- SettingsListTricks.py: the glitchless tricks (setting name, title, tags)
- HintList.py (hintTable) and Hints.py (HintArea): the hint texts OoTR writes
- data/Hints/*.json: the hint distributions; data/presets_default.json: the presets

Nothing here comes from a game file. Each output module starts with the OoTR version it came from.
"""
import argparse
import ast
import json
import re
import sys
from pathlib import Path

MQ = re.compile(r" MQ\.json$")


def read_logic_file(path):
    """OoTR's own reading of its logic files: '#' starts a comment to the end of the line, and a rule may span lines"""
    text = ""
    for line in path.read_text(encoding="utf-8").splitlines():
        text += line.split("#")[0] + " "
    return json.loads(re.sub(" +", " ", text))


def norm(rule):
    return re.sub(r"\s+", " ", rule).strip()


def regions(root):
    out = []
    for f in sorted((root / "data" / "World").glob("*.json")):
        if MQ.search(f.name):
            continue
        for r in read_logic_file(f):
            region = {"name": r["region_name"]}
            for k in ("scene", "hint", "alt_hint", "dungeon", "is_boss_room", "time_passes", "provides_time", "savewarp"):
                if k in r:
                    region[k] = r[k]
            for k in ("locations", "events", "exits"):
                if k in r:
                    region[k] = [[n, norm(v)] for n, v in r[k].items()]
            region["file"] = f.stem
            out.append(region)
    return out


def helpers(root):
    return [[k, norm(v)] for k, v in read_logic_file(root / "data" / "LogicHelpers.json").items()]


def literal(node):
    try:
        return ast.literal_eval(node)
    except ValueError:
        return None


def module(root, name):
    return ast.parse((root / name).read_text(encoding="utf-8"))


def assigned(tree, target):
    for n in ast.walk(tree):
        if isinstance(n, (ast.Assign, ast.AnnAssign)):
            t = n.targets[0] if isinstance(n, ast.Assign) else n.target
            if isinstance(t, ast.Name) and t.id == target:
                return n.value
    raise SystemExit(f"{target} not found")


def locations(root):
    table = assigned(module(root, "LocationList.py"), "location_table")
    out = []
    for e in table.args[0].elts:   # OrderedDict([ (name, (type, scene, default, addresses, vanilla, categories)), ...])
        name = e.elts[0].value
        t = e.elts[1].elts
        cats = literal(t[5])
        out.append([name, t[0].value, literal(t[4]), list(cats) if isinstance(cats, (tuple, list)) else ([cats] if cats else [])])
    return out


def special(node):
    """an item's special dict: literal values only (float('Inf') as the string "inf")"""
    if not isinstance(node, ast.Dict):
        return None
    out = {}
    for k, v in zip(node.keys, node.values):
        if isinstance(v, ast.Call) and getattr(v.func, "id", "") == "float":
            out[k.value] = "inf"
            continue
        val = literal(v)
        if val is not None or (isinstance(v, ast.Constant) and v.value is None):
            out[k.value] = list(val) if isinstance(val, tuple) else val
    return out


def items(root):
    table = assigned(module(root, "ItemList.py"), "item_table")
    out = []
    for k, v in zip(table.keys, table.values):
        t = v.elts
        out.append([k.value, t[0].value, literal(t[1]), special(t[3])])
    return out


def settings(root):
    tree = module(root, "SettingsList.py")
    out = []
    for n in ast.walk(tree):
        if not (isinstance(n, ast.Assign) and isinstance(n.value, ast.Call) and isinstance(n.targets[0], ast.Name)):
            continue
        kind = getattr(n.value.func, "id", None)
        if not kind or not kind[0].isupper():
            continue
        kw = {k.arg: k.value for k in n.value.keywords if k.arg}
        s = {"name": n.targets[0].id, "kind": kind}
        for key in ("gui_text", "default", "minimum", "maximum"):
            if key in kw:
                val = literal(kw[key])
                if val is not None:
                    s[key] = list(val) if isinstance(val, tuple) else val
        if "choices" in kw:
            ch = literal(kw["choices"])
            if isinstance(ch, dict):
                s["choices"] = [[str(a), str(b)] for a, b in ch.items()]
        out.append(s)
    return out


def tricks(root):
    d = literal(assigned(module(root, "SettingsListTricks.py"), "logic_tricks"))
    return [[v["name"], k, list(v["tags"])] for k, v in d.items()]


def hint_table(root):
    tree = module(root, "HintList.py")
    table = assigned(tree, "hintTable")
    out = []
    for k, v in zip(table.keys, table.values):
        val = literal(v)
        if val is None:
            continue
        text, clear, types = val
        out.append([k.value, [text] if isinstance(text, str) else list(text), clear,
                    [types] if isinstance(types, str) else list(types)])
    return out


def hint_areas(root):
    src = (root / "Hints.py").read_text(encoding="utf-8")
    body = src[src.index("class HintArea(Enum):"):]
    out = []
    for m in re.finditer(r"^    ([A-Z_]+)\s*=\s*(.+)$", body, re.M):
        try:
            val = ast.literal_eval("(" + m.group(2).split("#")[0] + ")")
        except (ValueError, SyntaxError):
            continue
        if isinstance(val, tuple) and len(val) == 7:
            out.append([m.group(1), *val])
        if m.group(1) == "SPIRIT_TEMPLE":
            break
    return out


def hint_dists(root):
    out = {}
    for f in sorted((root / "data" / "Hints").glob("*.json")):
        d = json.loads(f.read_text(encoding="utf-8"))
        out[d["name"]] = d
    return out


def presets(root):
    return json.loads((root / "data" / "presets_default.json").read_text(encoding="utf-8"))


def emit(path, version, what, name, ts_type, value):
    text = json.dumps(value, ensure_ascii=False, separators=(",", ":"))
    path.write_text(
        f"// {what}\n"
        f"// Imported from OoT Randomizer {version} (MIT: LICENSE-OoTR.txt beside this file) by tools/import_ootr.py.\n"
        f"// Do not edit: run the tool again. No game data: names, rules and texts only.\n"
        f"import type * as T from \"./types.js\";\n\n"
        f"export const {name}: {ts_type} = JSON.parse({json.dumps(text, ensure_ascii=False)});\n",
        encoding="utf-8")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ootr", type=Path)
    ap.add_argument("--out", type=Path, default=Path(__file__).resolve().parents[1] / "src" / "data")
    a = ap.parse_args()
    root = a.ootr
    version = re.search(r"__version__ = '([^']+)'", (root / "version.py").read_text()).group(1)
    regs = regions(root)
    used = {n for r in regs for k in ("locations",) for n, _ in r.get(k, [])}
    locs = [l for l in locations(root) if l[0] in used]
    missing = used - {l[0] for l in locs}
    out = a.out
    emit(out / "ootr-world.ts", version, "OoTR's regions (vanilla dungeons; not MQ)", "REGIONS", "readonly T.RegionDef[]", regs)
    emit(out / "ootr-helpers.ts", version, "OoTR's logic helpers (LogicHelpers.json)", "HELPERS", "readonly [string, string][]", helpers(root))
    emit(out / "ootr-locations.ts", version, "OoTR's locations: name, type, vanilla item, categories", "LOCATIONS",
         "readonly T.LocationDef[]", locs)
    emit(out / "ootr-items.ts", version, "OoTR's items: name, type, progression, special", "ITEMS", "readonly T.ItemDef[]", items(root))
    emit(out / "ootr-settings.ts", version, "OoTR's settings: name, kind, default, choices, range", "SETTINGS",
         "readonly T.SettingDef[]", settings(root))
    emit(out / "ootr-tricks.ts", version, "OoTR's glitchless tricks: setting, title, tags", "TRICKS", "readonly [string, string, string[]][]", tricks(root))
    emit(out / "ootr-hints.ts", version, "OoTR's hint texts (hintTable): name, vague texts, clear text, types", "HINT_TABLE",
         "readonly [string, string[], string | null, string[]][]", hint_table(root))
    emit(out / "ootr-hint-areas.ts", version, "OoTR's hint areas: id, prepositions, names, colour, dungeon", "HINT_AREAS",
         "readonly T.HintAreaDef[]", hint_areas(root))
    emit(out / "ootr-hint-dists.ts", version, "OoTR's hint distributions (data/Hints)", "HINT_DISTS",
         "Readonly<Record<string, T.HintDistDef>>", hint_dists(root))
    emit(out / "ootr-presets.ts", version, "OoTR's presets (data/presets_default.json)", "PRESETS",
         "Readonly<Record<string, Record<string, unknown>>>", presets(root))
    lic = (root / "LICENSE").read_text(encoding="utf-8")
    (out / "LICENSE-OoTR.txt").write_text(lic, encoding="utf-8")
    print(f"OoTR {version}: {len(regs)} regions, {len(locs)} locations ({len(missing)} without a table entry: "
          f"{sorted(missing)[:8]})")


if __name__ == "__main__":
    sys.exit(main())
