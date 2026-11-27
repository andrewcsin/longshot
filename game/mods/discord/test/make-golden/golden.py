"""Builds the table of states and the texts the engine's own Discord logic gave for them, before it became
system/discord: a C harness over that C (host/discord_activity.c, at mods/final f155c262), as JSON,
test/golden.json. Kept to show how the table was made; it needs the old sources and the harness, which are no longer in
the tree (the harness is C of the old engine's, not the game side's, so it stays in the history: the mod API branch's
assets/modding/system/discord/test/make-golden/harness.c, at mod-api 8da9fe53):

    jj file show -r 8da9fe53 assets/modding/system/discord/test/make-golden/harness.c > harness.c
    jj file show -r f155c262 host/discord_activity.c > discord_activity.c   (and .h, and the area names' .c and .h beside it, saved as area_names.c and .h)
    cc -std=c11 -I. harness.c discord_activity.c area_names.c -o harness
    python3 -I golden.py ./harness ../golden.json

The maps below are made up (the table was made over the game's own maps once; their names are in no file now): the old
code spells a map it does not know out, so its areas are no longer the golden's. The status now shows the player's game's
own name for a map (src/main.ts reads it with content.read.mapName), so the golden's areas are the place a player's
game would name each made-up map, and the tests give the status those names (test/discord.test.js PLACE).
"""
import itertools
import json
import subprocess
import sys

MAPS = """ToadStage WyrmStage GolemStage MossyGlade AshenGlade SilverGlade BeetleStage
WraithStage QuietGlade_Adult QuietGlade_Child AmberGlade_Adult AmberGlade_Child
WindyGlade HollowGlade_Adult HollowGlade_Child CrabStage SunkenGlade MothStage
MistyGlade CopperGlade FrozenGlade SerpentStage GoldenGlade ThornyGlade KnightStage ShadeStage
PaleGlade_Adult HydraStage EchoGlade LoftyGlade_Adult LoftyGlade_Child OwlbearStage MurkyGlade_Adult
MurkyGlade_Child BrinyGlade_Adult BrinyGlade_Child MossyPeak_Adult MossyPeak_Child AshenPeak SilverPeak_Adult
SilverPeak_Child QuietPeak AmberPeak WindyPeak HollowPeak SlimeStage
GargoyleStage SunkenPeak_Adult SunkenPeak_Adult_Alternative SunkenPeak_Child MistyPeak_Adult
MistyPeak_Child MantisStage CopperPeak_Adult CopperPeak_Child FrozenPeak_Adult FrozenPeak_Child LynxStage DjinnStage BasiliskStage
KrakenStage GoldenPeak_Adult GoldenPeak_Child ThornyPeak PalePeak EchoPeak ChimeraStage
YetiStage HarpyStage OgreStage LoftyPeak SpecterStage CyclopsStage MurkyPeak_Adult
MurkyPeak_Adult_Alternative MurkyPeak_Child BrinyPeak_Adult BrinyPeak_Child MossyHollow_Adult MossyHollow_Child""".split()
EXTRA_MAPS = ["LoftyPeak_MQ", "GoldenGlade_MQ", "MistyPeak_Child_MQ", "SomeNewPlace_Child", "New_Room", "ABCRoom",
              "abc", "A", "_", "X_Adult", "FrozenPeak", "FrozenPeak_Child_MQ", "MurkyPeak_Adult_Alternative_MQ", "aB_cD__eF",
              "SunkenPeak_Alternative", "SilverPeak", "Foo_Adult_Alternative", "lower_case", "ÉcoleRoom"]

VERSIONS = ["v3.0.0-rc.7-25-g7a029028 (source 1234abcd)", "v3.0.0-rc7-25-g7a029028", "v3.0.0 (source 1234abcd)",
            "v3.0.0-rc.7", "v3.1.0-beta.2-3-gabcdef1-dirty", "v3.0.0-dirty", "2.0.12+abc", "7a029028", "nightly-70",
            "nightly-486-09a20cd6", "nightly-486-09a2", "unknown", "", "v3.0.0", "v1.2.3-alpha", "v1.2.3-alpha.4",
            "v1.2.3-RC.1", "v1.2.3-preview_5", "v1.2.3-x.y", "v1.2", "1.2", "v1", "v10.20.30-rc.12-0-g0123456",
            "0.0.0-fake", "7a029028-dirty", "abcdef1234567890", "v2.0.0-rc.1-dirty", "nightly-12-abcdef12-dirty",
            "beta-3", "dev", "v3.0.0-rc.7-25-g7a029028-dirty (source x)", "v3.0.0-25-gabcdef0", "N-1", "a-1-g12",
            "release-2026", "v3.0.0-1", "v3.0.0-rc.7-x-g7a029028", "v3.0.0-g7a029028", "v.1.2", "vv1.2"]

TEMPLATES = [
    None,   # (the default)
    "{location|{location} - {age}{break}{hearts|❤️ {hearts}/{max_hearts} · }{skulltulas|🕷️ {skulltulas} · }{heart_pieces|💗 {heart_pieces}}}{!location|{version} {build}{!version| {commit}}}",
    "Longshot {version} {build}{!version| {commit}}",
    "{!location|{version} {build}}{location|{location}}", "{!location|t}{location|{location}}",
    "{!unknown|x}", "{!location}", "{rupees} · {skulltulas}", "· {skulltulas} ·",
    "{location} - {age}{break}Longshot {version} {build} [{commit}]", "{location|At {location}{age| as {age} Link}}",
    "{{location}} {map} {release}", "{unknown} {unknown|x} {location", "{location|{{a|b}", "}} {{",
    "one{break}two{break}three", "Longshot {version} ({build})  x", "[x] (y) [ ]", "{age} - {location}",
    "Some-Place - x-y", "   {location}   ", "", "x", "-", "- x -", "x -", "- x", "·", "· x ·", "a\tb", "{location}{break}",
    "{break}{location}", "{break}", "{age|{age}}}", "{age| as {age}}}", "{age|{{}}", "{map|[{map}]} ({rupees})",
    "{hearts|{hearts}/{max_hearts}}{!hearts|no hearts}", "{a-b|x}", "{location|", "{", "}", "{}", "{|x}", "{!|x}",
    "{location|{age|{map|{version|{build|{commit|{release|{hearts|{rupees|deep}}}}}}}}}",
    "{location|{age|{map|{version|{build|{commit|{release|{hearts|deep}}}}}}}}",
    "( ) [  ] ()x", "x  y   z", "a - - b", "{location} - {age} - {map}", "é" * 100, "x" + "é" * 100, "y" * 200,
    "\"quoted\" \\ back\tslash {location}{break}x", "{break}{break}x", "[{commit}]", "({build})",
    "{location}{age}", "{LOCATION}", "{location }", "{ location}", "{location|x|y}", "{!location|{!age|both empty}}",
]

FIELDS = [
    ("Sunken Peak", "SunkenPeak_Adult", "Adult", "v3.0.0", "RC7", "25-g7a029028", "v3.0.0-rc.7-25-g7a029028", "", "", "", "", ""),
    ("", "", "", "v3.0.0", "RC7", "25-g7a029028", "v3.0.0-rc.7-25-g7a029028", "", "", "", "", ""),
    ("Sunken Peak", "SunkenPeak_Adult", "Adult", "v3.0.0", "", "", "v3.0.0", "", "", "", "", ""),
    (None,) * 12,
    ("Sunken Peak", "SunkenPeak_Adult", "Adult", "v3.0.0", "RC7", "25-g7a029028", "v3.0.0-rc.7-25-g7a029028", "2.75", "3", "120", "12", "2"),
    ("Misty Peak", "MistyPeak_Child", "Child", "v3.0.0", "", "", "v3.0.0", "3", "3", "0", "", ""),
    ("", "", "", "", "N486", "09a20cd6", "nightly-486-09a20cd6", "", "", "", "", ""),
    ("Misty Peak", "MistyPeak_Child", "Child", "", "N486", "09a20cd6", "nightly-486-09a20cd6", "3", "3", "0", "", ""),
    ("Murky Peak", "MurkyPeak_Adult_Alternative", "Adult", "", "", "7a029028-dirty", "7a029028-dirty", "20", "20", "999", "100", "36"),
]


def hx(s):
    return "-" if s is None else (s.encode("utf-8").hex() or "~")


def unhx(s):
    return "" if s == "~" else bytes.fromhex(s).decode("utf-8")


def main():
    exe, out = sys.argv[1], sys.argv[2]
    cmds, kinds = [], []
    for m in MAPS + EXTRA_MAPS:
        cmds.append(f"A {hx(m)}"), kinds.append(("area", m))
    for q in [-1, 0, 1, 2, 3, 4, 11, 12, 13, 79, 80, 81]:
        cmds.append(f"H {q}"), kinds.append(("hearts", q))
    for v in VERSIONS:
        cmds.append(f"V {hx(v)}"), kinds.append(("version", v))
    for t, f in itertools.product(TEMPLATES[1:], FIELDS):
        cmds.append("L " + hx(t) + " " + " ".join(hx(x) for x in f)), kinds.append(("lines", (t, f)))
    # whole states: what the status said (the old discord_rpc.c activity_now)
    states = []
    stat_sets = [(-1, -1, -1, -1, -1), (12, 12, 0, -1, -1), (11, 12, 120, 12, 2), (2, 80, 999, 100, 36), (0, 12, 5, 0, 0),
                 (12, 0, 5, 3, -1), (-1, 12, 7, -1, 4)]
    for mp, seen, flags, child in [("SunkenPeak_Adult", 1, 1, 0), ("MistyPeak_Child", 1, 1, 1),
                                   ("SunkenPeak_Adult", 0, 1, 0), (None, 0, 0, 0), (None, 1, 1, 1),
                                   ("LoftyPeak_MQ", 1, 1, 0), ("SomeNewPlace_Child", 1, 1, 1), ("OwlbearStage", 1, 0, 1),
                                   ("FrozenPeak_Adult", 1, 1, 0)]:
        for stats in stat_sets:
            for ver in ["v3.0.0-rc.7-25-g7a029028 (source 1234abcd)", "v3.0.0", "nightly-486-09a20cd6", "7a029028"]:
                states.append(dict(map=mp, seen=seen, flags=flags, child=child, stats=stats, version=ver,
                                   text=None, image=None, imageText=None))
    custom = [("\"quoted\" \\ back\tslash {location}{break}x", "https://example.org/pic.png", ""),
              ("", "not a key!", None), ("{map} {rupees}", "longshot_2", "{release}"), (None, "", None),
              ("{location}{break}{hearts}", "x" * 33, "{version}"), (None, "https://", None),
              (None, "https://a b", None), ("é" * 100 + "{break}" + "x" * 300, None, "y" * 300), ("a\x1eb{break}c d", None, None)]
    for text, image, image_text in custom:
        for mp in ["SunkenPeak_Adult", None]:
            states.append(dict(map=mp, seen=1, flags=1, child=0, stats=(11, 12, 120, 12, 2),
                               version="v3.0.0-rc.7-25-g7a029028", text=text, image=image, imageText=image_text))
    for s in states:
        cmds.append("S " + " ".join([hx(s["map"]), str(s["seen"]), str(s["flags"]), str(s["child"]),
                                     *map(str, s["stats"]), hx(s["version"]), hx(s["text"]), hx(s["image"]),
                                     hx(s["imageText"])]))
        kinds.append(("state", s))
    run = subprocess.run([exe], input="\n".join(cmds) + "\n", capture_output=True, text=True, check=True)
    answers = run.stdout.split("\n")
    table = {"areas": [], "hearts": [], "versions": [], "lines": [], "states": []}
    for (kind, what), ans in zip(kinds, answers):
        parts = ans.split(" ")
        if kind == "area":
            table["areas"].append([what, unhx(parts[0])])
        elif kind == "hearts":
            table["hearts"].append([what, unhx(parts[0])])
        elif kind == "version":
            table["versions"].append([what, *(unhx(p) for p in parts)])
        elif kind == "lines":
            t, f = what
            names = ["location", "map", "age", "version", "build", "commit", "release", "hearts", "max_hearts", "rupees",
                     "skulltulas", "heart_pieces"]
            table["lines"].append({"template": t, "fields": {n: v for n, v in zip(names, f) if v is not None},
                                   "first": unhx(parts[0]), "second": unhx(parts[1])})
        else:
            activity = json.loads(unhx(parts[0]))["args"]["activity"]
            life, max_life, rupees, tokens, pieces = what["stats"]
            table["states"].append({
                "map": what["map"], "linkSeen": bool(what["seen"]), "flagsRead": bool(what["flags"]),
                "age": ("child" if what["child"] else "adult") if what["flags"] else None,
                "life": life, "maxLife": max_life, "rupees": rupees, "skulltulas": tokens, "heartPieces": pieces,
                "version": what["version"], "text": what["text"], "image": what["image"], "imageText": what["imageText"],
                "activity": activity})
    assert len(answers) >= len(kinds)
    fields, lines = [], []
    for l in table["lines"]:
        key = json.dumps(l["fields"], sort_keys=True)
        if key not in fields:
            fields.append(key)
        lines.append([l["template"], fields.index(key), l["first"], l["second"]])
    compact = {
        "about": "What the engine's Discord status said before it became system/discord (host/discord_activity.c, "
                 "the area names' C and discord_rpc.c activity_now, at mods/final f155c262), for a table of states: made "
                 "once from that code, before it was deleted, and never by hand. areas: [map, place]; hearts: [quarter "
                 "hearts, text]; versions: [raw, version, build, commit, release]; fields: the templates' fields; lines: "
                 "[template, fields index, first line, second line]; states: a whole state and the activity sent "
                 "(startTimestamp 1700000000).",
        "areas": table["areas"], "hearts": table["hearts"], "versions": table["versions"],
        "fields": [json.loads(k) for k in fields], "lines": lines, "states": table["states"]}
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("{\n")
        for i, (k, v) in enumerate(compact.items()):
            body = (": [\n" + ",\n".join("  " + json.dumps(x, ensure_ascii=False) for x in v) + "\n]"
                    if isinstance(v, list) else ": " + json.dumps(v, ensure_ascii=False))
            f.write(json.dumps(k) + body + (",\n" if i + 1 < len(compact) else "\n"))
        f.write("}\n")
    print(f"{len(table['areas'])} areas, {len(table['versions'])} versions, {len(table['lines'])} lines, "
          f"{len(table['states'])} states")


if __name__ == "__main__":
    main()
