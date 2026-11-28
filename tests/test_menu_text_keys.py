"""The Insert menu's texts are keys and values, never finished English, and every key the menu can show has a
translation in the menu system mod's strings/<lang>.json, or is on an explicit list (#2434 f: the texts are the game's).

The menu system mod (game/mods/menu) shows each text through longshot/i18n's t(key, vars). The rows' texts are their
area mods' declarations (game/mods/<area>/mod.toml or mod.json: their labels), the tabs', headings' and links' the menu mod's
layout (src/layout.ts), and the values and lines settings-host makes ({"key": ..., "vars": [...]}, text_json, in
game/crates/api/src/services/*.rs): a format and its values, never one finished with format!. Checked here:

- every such key is in every strings file, or on UNTRANSLATED with why (texts with no words, the debug tools', texts
  never translated yet), or in the languages SAME_IN_SOME lists it missing from (the same word there);
- a key on the lists the menu no longer gives is taken off them.
(gpu/vk/menu_text.h, the renderer's keys and values, went with its rows: the renderer makes no menu text.)

No game. python -I -B tests/test_menu_text_keys.py
"""
import glob
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from devtools import mod_manifest  # noqa: E402

STRINGS = ROOT / "game" / "mods" / "menu" / "strings"
AREAS = ["audio", "controls", "developer", "gameplay", "graphics", "interface"]

# (keys no strings file has, and why: each looked at when it is added)
UNTRANSLATED = {   # (rebuilt for #2434 f: the renderer's formats gone, the game's texts in)
    'Headset': 'the OpenXR headset row (#2595): English until it is translated',
    'DLSS 5': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 resolution': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 detail': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 colour': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 style': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 model strengths': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 intensity': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 local structure': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 local tone': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 skin': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 automatic skin mask': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 highlight guard': 'DLSS 5 (experimental, #2503): English until it is translated',
    'DLSS 5 model': 'DLSS 5 (experimental, #2503): English until it is translated',
    '%s': 'a name as it is',
    '%s\n\n%s': 'two paragraphs',
    '%s, %s': 'a list',
    '%u:%02u': 'a time',
    '%d %s %02d:%02d': 'a date (its month a text of its own)',
    '%d %s %02d:%02d · %s': 'a date and a map',
    'A': 'a button',
    'B': 'a button',
    'X': 'a button',
    'Y': 'a button',
    'L': 'a button',
    'R': 'a button',
    'ZL': 'a button',
    'ZR': 'a button',
    'HDR': 'a name',
    'V-Sync': 'a name',
    'NVIDIA Reflex': 'a name',
    'AMD Anti-Lag 2': 'a name',
    'DualSense HD Haptics': 'a name',
    'NFC': 'a name',
    'DLAA before the bloom': 'a name (a developer row)',
    'Recording %s': "the debug tab's",
    'Recording to %s': "the debug tab's",
    'Input recording': "the debug tab's",
    'Record input': "the debug tab's",
    'Play recording': "the debug tab's",
    'Last recording': "the debug tab's",
    'No recordings yet': "the debug tab's",
    'Stop playback': "the debug tab's",
    'Drift correction': "the debug tab's",
    'Debug': "the debug tab's",
    'Intel quick compute builds': 'a developer row',
    'Intel shader compiles': 'a developer row',
    'Present queue': 'a developer row',
    'Threaded rendering': 'a developer row',
    'Simulated turf': "the turf page's",
    'Autosave': 'no translation yet',
    'Command palette key': 'no translation yet',
    'Controller menu button': 'no translation yet',
    'Menu theme': 'no translation yet',
    'Microphone level': 'no translation yet',
    'Mods': 'no translation yet',
    'NFC tag': 'no translation yet',
    'Ocarina note (A)': 'no translation yet',
    'Ocarina note (L)': 'no translation yet',
    'Ocarina note (R)': 'no translation yet',
    'Ocarina note (X)': 'no translation yet',
    'Ocarina note (Y)': 'no translation yet',
    'Remove tag': 'no translation yet',
    'Scan tag on controller': 'no translation yet',
    'Set up for a weak laptop': 'no translation yet',
    'Sprint': 'no translation yet',
    'Tap tag': 'no translation yet',
    'Toggle HUD': 'no translation yet',
    'Upscaler': 'no translation yet',
    'Walk': 'no translation yet',
    'Applied': 'no translation yet',
    'CNN (E)': 'no translation yet',
}
# (keys some files leave out: the same word in those languages)
SAME_IN_SOME = {
    'Audio': {'fr', 'es-419', 'nl', 'es', 'de', 'it'},
    'Debug': {'pl', 'nl', 'de', 'it', 'pt-BR'},
    'Microphone': {'fr'},
    'Minus': {'de', 'pl'},
    'Plus': {'fr', 'de', 'nl', 'pl'},
    'Restart': {'pl'},
    'Volume': {'fr', 'it', 'nl', 'pt-BR'},
}



def rust_unescape(s):
    """A Rust string literal's body as the text it makes: \\n, \\t, \\", \\\\ and \\u{...}"""
    names = {"n": "\n", "t": "\t", '"': '"', "\\": "\\", "'": "'", "0": "\0"}
    return re.sub(r"\\(u\{([0-9a-fA-F]+)\}|.)",
                  lambda m: chr(int(m.group(2), 16)) if m.group(2) else names.get(m.group(1), m.group(0)), s)


def keys_now():
    """Every text the menu shows by a key: the declarations' labels and choices, the layout's labels, settings-host's
    keys and literal texts"""
    keys = set()
    # (the area mods' rows, the renderer's until the cutover: their labels, as the renderer's declarations gave them; a
    # system mod's own texts are its own strings')
    for area in AREAS:
        for s in mod_manifest.read(ROOT / "game" / "mods" / area).get("settings", []):
            if s.get("label"):
                keys.add(s["label"])
    layout = (ROOT / "game" / "mods" / "menu" / "src" / "layout.ts").read_text(encoding="utf-8")
    keys.update(re.findall(r'label: "((?:[^"\\]|\\.)*)"', layout))
    for p in sorted((ROOT / "game" / "crates" / "api" / "src" / "services").glob("*.rs")):
        text = p.read_text(encoding="utf-8").split("\n#[cfg(test)]")[0]   # (a test's made-up rows are no menu's)
        for lit in re.findall(r'"key": "((?:[^"\\]|\\.)*)"', text) + re.findall(r'text_json\("((?:[^"\\]|\\.)*)"\)', text):
            if lit:
                keys.add(rust_unescape(lit))
    return {k for k in keys if re.search(r"[A-Za-z]", k)}   # (a key with no words, a number or a format, is the same in all)


def tables():
    return {Path(p).stem: json.loads(Path(p).read_text(encoding="utf-8")) for p in sorted(glob.glob(str(STRINGS / "*.json")))}


def coverage(keys, tables_now):
    failures = []
    for key in sorted(keys):
        missing = {code for code, table in tables_now.items() if key not in table}
        if not missing or key in UNTRANSLATED:
            continue
        if missing <= SAME_IN_SOME.get(key, set()):
            continue
        failures.append("%r has no translation in %s: translate it, or put it on UNTRANSLATED with why" % (key, sorted(missing)))
    for key in sorted(set(UNTRANSLATED) | set(SAME_IN_SOME)):
        if key not in keys:
            failures.append("%r is listed here but the menu no longer gives it: take it off the list" % key)
    for key in sorted(UNTRANSLATED):
        if key in keys and all(key in table for table in tables_now.values()):
            failures.append("%r is translated now: take it off UNTRANSLATED" % key)
    return failures


def main():
    tables_now = tables()
    if len(tables_now) < 5:
        print("FAIL: game/mods/menu/strings: the translations were not found")
        return 1
    failures = coverage(keys_now(), tables_now)
    if (ROOT / "gpu" / "vk" / "menu_text.h").exists():
        failures.append("gpu/vk/menu_text.h is back: the renderer makes no menu text (#2434 f)")
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("PASS: the menu's texts are keys and values, each translated or listed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
