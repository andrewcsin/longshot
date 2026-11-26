"""The Insert menu's texts are keys and values, never finished English (MKWVK_API_VERSION 70, gpu/vk/menu_text.h), and every
key the declarations can give has a translation in the menu system mod's strings/<lang>.json, or is on an explicit list.

The renderer declares the menu's rows for the menu system mod (game/mods/menu), which shows each text through
longshot/i18n's t(key, vars). A text made from a printf format ("3 of 9") was English the mod could only translate by
matching it against a list of formats (src/formats.ts, gone). Now the renderer writes the format and its values:
its English, MKWVK_TEXT_SEP, then {"key": "%d of %d", "vars": [3, 9]} (a value a number, a string as it is, or a text of
its own, translated in turn). Checked here:

- menu_text.h, compiled and run: make() gives the English then the key and values (strings escaped, numbers as numbers,
  a Key and an Of as texts of their own); put() a text that does not fit as its English alone; plain() the English;
  MKWVK_MTEXT_ENGLISH the English alone;
- the declarations' code (decl_build, decl_state_locked, menu_decl_text, binding_question) formats no text with snprintf,
  and no menu source formats a text the strings translate with one: a format there goes through mtext;
- the vk_api.h version that says so (70), MKWVK_TEXT_SEP and host_sys's TEXT_SEP the same byte;
- every key: the formats and the texts of their own (mtext::Key) the menu's sources write, and every row's, heading's,
  tab's and page's label (game/mods/menu/test/menu_rows.json, tests/test_settings_decls.py's), is in every strings file,
  or on UNTRANSLATED with why (texts with no words, the debug tools', texts never translated yet), or in the languages
  SAME_IN_SOME lists it missing from (the same word there: a file leaves it out).

No game. python -I -B tests/test_menu_text_keys.py [--cxx g++]
"""
import argparse
import glob
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
STRINGS = ROOT / "game" / "mods" / "menu" / "strings"
ROWS = ROOT / "game" / "mods" / "menu" / "test" / "menu_rows.json"

# (keys no strings file has, and why: each looked at when it is added)
UNTRANSLATED = {
    # no words: numbers, units, names and punctuation, the same in every language
    "%.2f": "a number", "%d ms": "a number and its unit", "%d%% (%ux%u)": "a share and a size", "%d: %s": "a GPU's index and name",
    "%s": "a name as it is", "%s\n\n%s": "two paragraphs", "%s %s": "two sentences", "%s%s": "a text and a tag",
    "%s%s%s": "three sentences", "%s, %s": "a list", "%s (%dx%d)": "a monitor and its size",
    "%s (%dx%d) [%d]": "a monitor, its size and its place", "%s [%d]": "a device and its place", "%ux%u": "a size",
    "%s %d%% (%ux%u)": "a mode, a share and a size", "%s / %s": "two times", "%u:%02u": "a time",
    "%d %s %02d:%02d": "a date (its month a text of its own)", "%d %s %02d:%02d \u00b7 %s": "a date and a map",
    "A": "a button", "B": "a button", "X": "a button", "Y": "a button", "L": "a button", "R": "a button", "ZL": "a button",
    "ZR": "a button", "HDR": "a name", "V-Sync": "a name", "NVIDIA Reflex": "a name", "AMD Anti-Lag 2": "a name",
    "DualSense HD Haptics": "a name", "NFC": "a name", "DLAA before the bloom": "a name (a developer row)",
    # the debug tools' and the developer rows' (English only, as they have always been)
    "%d recording": "the debug tab's", "%d recordings": "the debug tab's", "%d+ recordings": "the debug tab's",
    "%u corrections, the largest %.3f m": "the debug tab's", "Diverged %s / %s": "the debug tab's",
    "Diverged: nothing put back since. %u corrections, the largest %.3f m": "the debug tab's",
    "Playing %s": "the debug tab's", "Recording %s": "the debug tab's", "Recording to %s": "the debug tab's",
    "Input recording": "the debug tab's", "Record input": "the debug tab's", "Play recording": "the debug tab's",
    "Last recording": "the debug tab's", "No recordings yet": "the debug tab's", "Stop playback": "the debug tab's",
    "Drift correction": "the debug tab's", "Recording": "the debug tab's", "Debug": "the debug tab's",
    "CPU and GPU lines": "the FPS details page's", "Dispatches line": "the FPS details page's",
    "Draws line": "the FPS details page's", "Draws skipped line": "the FPS details page's",
    "GPU slot waits line": "the FPS details page's", "Pipelines built line": "the FPS details page's",
    "Queue submits line": "the FPS details page's", "Render lines": "the FPS details page's",
    "Render passes line": "the FPS details page's", "Texture uploads line": "the FPS details page's",
    "Textures line": "the FPS details page's", "VRAM line": "the FPS details page's", "Write-backs line": "the FPS details page's",
    "Intel quick compute builds": "a developer row", "Intel shader compiles": "a developer row", "Present queue": "a developer row",
    "Threaded rendering": "a developer row", "Simulated turf": "the turf page's", "Fade start": "the turf page's",
    "Fade start multiplier": "the turf page's", "Far power": "the turf page's", "Far power multiplier": "the turf page's",
    "Grass distance": "the turf page's", "Minimum blades": "the turf page's", "Minimum blades multiplier": "the turf page's",
    "Turf density": "the turf page's", "Turf density multiplier": "the turf page's", "Use global multipliers": "the turf page's",
    "Reset current area": "the turf page's",
    # never translated yet: a translator's to add (each was English before too)
    "%s between each two of the game's.": "made from pieces before, never matched",
    '"%s" is at the reader. The game is not asking for one yet: it reads it when it does.': "made from pieces before",
    '"%s" is at the reader: close the menu and the game reads it.': "made from pieces before",
    "\"%s\" is not an NFC tag's dump.": "made from pieces before",
    "Saved as \"%s\": it is in the NFC tag row's list now. The launcher's NFC page renames it.": "never in FORMATS",
    "Autosave": "no translation yet", "Command palette key": "no translation yet", "Controller menu button": "no translation yet",
    "Menu theme": "no translation yet", "Microphone level": "no translation yet", "Mods": "no translation yet",
    "NFC tag": "no translation yet", "Ocarina note (A)": "no translation yet", "Ocarina note (L)": "no translation yet",
    "Ocarina note (R)": "no translation yet", "Ocarina note (X)": "no translation yet", "Ocarina note (Y)": "no translation yet",
    "Remove tag": "no translation yet", "Scan tag on controller": "no translation yet", "Set up for a weak laptop": "no translation yet",
    "Sprint": "no translation yet", "Tap tag": "no translation yet", "Toggle HUD": "no translation yet", "Upscaler": "no translation yet",
    "Walk": "no translation yet",
}
# (formats the renderer fills and draws itself, never a declaration's: English there, as before)
RENDERER_DRAWN = {
    "Testing: %d%% -> %d%%": "mic_meter_label, the renderer's own help box (the row's text is mic_meter_text's, mtext)",
    "Base %.0f": "the FPS counter's footer, drawn by the renderer",
    "Base %.0f, %s": "the FPS counter's footer, drawn by the renderer",
}
# (keys some files leave out: the same word in those languages)
SAME_IN_SOME = {
    "%d nits": {"de", "es", "es-419", "fr", "it", "ja", "nl", "pt-BR", "zh-Hans", "zh-Hant"},
    "Audio": {"de", "es", "es-419", "fr", "it", "nl"},
    "Debug": {"de", "it", "nl", "pl", "pt-BR"},
    "Microphone": {"fr"},
    "Minus": {"de", "pl"},
    "Ocarina": {"es", "es-419", "fr", "it", "nl", "pt-BR"},
    "Plus": {"de", "fr", "nl", "pl"},
    "Preset %c (RX_VK_DLSS_PRESET)": {"de", "es", "es-419", "it", "nl", "pt-BR"},
    "Restart": {"pl"},
    "Volume": {"fr", "it", "nl", "pt-BR"},
}

FIXTURE = r'''#include "menu_text.h"
#include <cstdio>
#include <string>
static int failures = 0;
static void check(bool ok, const char* what, const std::string& got) {
    if (!ok) fprintf(stderr, "FAIL %s: %s\n", what, got.c_str()), failures++;
}
int main() {
    using namespace mkwvk;
    const std::string sep(1, MKWVK_TEXT_SEP);
    std::string t = mtext::make("%d of %d", 3, 9);
    check(t == "3 of 9" + sep + "{\"key\":\"%d of %d\",\"vars\":[3,9]}", "a format and its numbers", t);
    t = mtext::make("%s is used by %s.", "F\"7", mtext::Key{"Move forward"});
    check(t == "F\"7 is used by Move forward." + sep + "{\"key\":\"%s is used by %s.\",\"vars\":[\"F\\\"7\",{\"key\":\"Move forward\",\"vars\":[]}]}",
          "a string as it is, a text of its own", t);
    const mtext::Of inner{mtext::make("%d%%", 75)};
    t = mtext::make("Base %s, %.1f", inner, 59.5);
    check(t == "Base 75%, 59.5" + sep + "{\"key\":\"Base %s, %.1f\",\"vars\":[{\"key\":\"%d%%\",\"vars\":[75]},59.5]}",
          "a made text as a value, a float", t);
    t = mtext::make("Preset %c", 'K');
    check(t == "Preset K" + sep + "{\"key\":\"Preset %c\",\"vars\":[\"K\"]}", "a character as its text", t);
    t = mtext::make("%s", std::string("a\nb\tc") + sep);
    check(t.find(sep) == 6 && t.substr(0, 6) == "a\nb\tc " && t.substr(7) == "{\"key\":\"%s\",\"vars\":[\"a\\nb\\tc\\u001f\"]}", "escapes; a separator in the English", t);
    check(mtext::plain(mtext::make("%d ms", -20)) == "-20 ms", "plain: the English", mtext::plain(mtext::make("%d ms", -20)));
    check(mtext::plain("Off") == "Off", "plain of a literal", mtext::plain("Off"));
    char small[16];
    mtext::put(small, sizeof small, "%d of %d", 3, 9);
    check(std::string(small) == "3 of 9", "put: too long for its buffer, the English alone", small);
    char room[128];
    mtext::put(room, sizeof room, "%d of %d", 3, 9);
    check(std::string(room) == mtext::make("%d of %d", 3, 9), "put: whole when it fits", room);
    if (failures) return 1;
    printf("menu_text.h: keys and values, escapes, plain and put\n");
    return 0;
}
'''

ENGLISH = r'''#include "menu_text.h"
#include <string>
int main() { return mtext::make("%d of %d", 3, 9) == "3 of 9" && mtext::plain(std::string("x")) == "x" ? 0 : 1; }
'''


def c_unescape(s):
    """A C string literal's body as the text it makes (UTF-8 written as it is)"""
    return s.encode("latin1", "backslashreplace").decode("unicode_escape").encode("latin1").decode("utf-8")


def literals(text):
    return re.findall(r'"((?:[^"\\\n]|\\.)*)"', re.sub(r'"\s*\n\s*"', "", text))


def calls(src, name):
    """Each call's text, its parentheses balanced (string literals skipped)"""
    for m in re.finditer(name, src):
        i = j = src.index("(", m.end() - 1)
        depth = 0
        while True:
            c = src[j]
            if c == '"':
                j += 1
                while src[j] != '"':
                    j += 2 if src[j] == "\\" else 1
            elif c == "(":
                depth += 1
            elif c == ")":
                depth -= 1
                if depth == 0:
                    break
            j += 1
        yield src[i:j + 1]


def menu_sources():
    paths = [VK / "vk_menu.cpp"] + sorted((VK / "menu").glob("*.cpp")) + [VK / "menu" / "sim_turf_settings.h"]
    return re.sub(r"//[^\n]*", "", "".join(p.read_text(encoding="utf-8") for p in paths))


def keys_of(src):
    """The formats an mtext call makes texts of, and the texts of their own (mtext::Key)"""
    keys = set()
    for call in calls(src, r"mtext::(?:make|put)\("):
        keys.update(c_unescape(lit) for lit in literals(call) if "%" in lit)
    for m in re.finditer(r"mtext::Key\{", src):
        keys.update(c_unescape(lit) for lit in literals(src[m.end():src.index("}", m.end())]))
    return keys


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
            failures.append("%r is listed here but the declarations no longer give it: take it off the list" % key)
    for key in sorted(UNTRANSLATED):
        if key in keys and all(key in table for table in tables_now.values()):
            failures.append("%r is translated now: take it off UNTRANSLATED" % key)
    return failures


def source_rules(src, menu):
    failures = []
    # (the declarations' code: no text finished with snprintf, every one a key and its values)
    for marker in ("void decl_build(DeclList& l) {", "int decl_state_locked(const char* key, MkwVkSettingState* out) {",
                   "void menu_decl_text(const char* key, int value, char* out, size_t cap) {",
                   "std::string binding_question(int i, int slot, int code) {", "std::string mic_meter_text() {"):
        if re.search(r"\bsnprintf\(", block(menu, marker)):
            failures.append("%s formats a text with snprintf: make it with mtext (gpu/vk/menu_text.h)" % marker)
    # (no menu source formats a text the strings translate with snprintf: its format would reach the mod as English)
    translated = set().union(*tables().values())
    for call in calls(src, r"\bsnprintf\("):
        for lit in literals(call):
            if "%" in lit and c_unescape(lit) in translated and c_unescape(lit) not in RENDERER_DRAWN:
                failures.append("snprintf of %r, a translated format: make it with mtext" % c_unescape(lit))
    api = (VK / "vk_api.h").read_text(encoding="utf-8")
    version = re.search(r"#define MKWVK_API_VERSION (\d+)", api)
    if not version or int(version.group(1)) < 70:
        failures.append("vk_api.h: MKWVK_API_VERSION is below 70, the version of texts as keys and values")
    sep = re.search(r"#define MKWVK_TEXT_SEP '\\x([0-9a-f]{2})'", api)
    rs = (ROOT / "game" / "crates" / "host-sys" / "src" / "renderer_settings.rs").read_text(encoding="utf-8")
    rs_sep = re.search(r"pub const TEXT_SEP: char = '\\u\{([0-9a-f]+)\}';", rs)
    if not sep or not rs_sep or int(sep.group(1), 16) != int(rs_sep.group(1), 16):
        failures.append("MKWVK_TEXT_SEP (vk_api.h) and host_sys TEXT_SEP are not the same byte")
    if "mtext::plain(" not in block(menu, "void bridge_fill(int i, MkwVkSetting* out) {"):
        failures.append("bridge_fill: the control bridge's text is not the English (mtext::plain)")
    return failures


def run_fixtures(cxx):
    with tempfile.TemporaryDirectory(prefix="menu-text-") as tmp:
        for name, code, extra in (("keys", FIXTURE, []), ("english", ENGLISH, ["-DMKWVK_MTEXT_ENGLISH"])):
            src = Path(tmp) / (name + ".cpp")
            src.write_text(code, encoding="utf-8")
            exe = Path(tmp) / name
            subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(VK)] + extra + [str(src), "-o", str(exe)],
                           check=True)
            subprocess.run([str(exe)], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    run_fixtures(args.cxx)
    menu = (VK / "vk_menu.cpp").read_text(encoding="utf-8")
    src = menu_sources()
    labels = {d["label"] for d in json.loads(ROWS.read_text(encoding="utf-8")) if d["label"]}
    failures = source_rules(src, menu) + coverage(keys_of(src) | labels, tables())
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("PASS: the menu's texts are keys and values, each translated or listed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
