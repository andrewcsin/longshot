"""The Insert menu's sections: heading rows group a tab's rows, and none can be left empty (gpu/vk/vk_menu.cpp).

A heading row (Row::heading) is a section's title: it is declared a HEADING, which the menu system mod draws
as a section and its keys step over. The Graphics tab is grouped as Resolution and upscaling, Frame generation and latency,
Screen, HDR, Post-processing, Detail, and GPU and memory, after the Quality preset that sets rows in all of them (and
Accessibility after HDR, which gpu/vk/menu/game_rows.cpp makes for the colour-vision system mod's row when the game side has
it; the system mods' rows (the CRT filter, Ultrawide menus, Shadow resolution ...) come from the game side, not built here). Each section must keep a
row on every PC: a row row_shown can hide (Reflex, Anti-Lag 2, the Upscaler, the DLSS model, HDR's levels) cannot be a
section's only row, or a GPU without it would show a title over nothing. The rows are the menu system mod's layout (game/mods/menu/src/layout.ts TABS, #2434: its headings and the settings' keys
in order), each setting's label and conditions its declaration's (game/mods/*/mod.toml or mod.json): a setting with
"needs", "shownIf" or "choiceNeeds" can be hidden, and one no mod declares is a system mod's that may be off.

    python -I -B tests/test_menu_sections.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from devtools import mod_manifest  # noqa: E402

GRAPHICS = [
    ("Resolution and upscaling", ["Aspect ratio", "Output resolution", "Profile", "Upscaler", "DLSS model", "Render resolution", "Sharpness"]),
    ("Frame generation and latency", ["Frame generation", "Frame generation by", "Game frame rate cap",
                                      "NVIDIA Reflex", "AMD Anti-Lag 2"]),
    ("Screen", ["Fullscreen", "Fullscreen monitor", "V-Sync", "Window scaling filter"]),
    ("HDR", ["HDR", "HDR paper white", "HDR peak brightness", "HDR contrast", "HDR tone mapper"]),
    ("Post-processing", ["ReShade preset", "Compare ReShade Preset", "User preset file", "Rescan ReShade presets"]),
    ("Detail", ["Anisotropic filtering", "Grass distance"]),
    ("GPU and memory", ["GPU device"]),
]
HIDES = ("needs", "shownIf", "choiceNeeds")


def tabs():
    """{tab key: [(heading label or None, setting key or None)]} of layout.ts's TABS"""
    text = (ROOT / "game" / "mods" / "menu" / "src" / "layout.ts").read_text(encoding="utf-8")
    text = text[text.index("export const TABS"):]
    out = {}
    for m in re.finditer(r'\{ key: "(\w+)", label: "[^"]*", entries: \[(.*?)\] \}', text, re.S):
        entries = []
        for e in re.finditer(r'\{ heading: "\w+", label: "([^"]+)" \}|\{ link:[^}]*\}|"([\w:-]+)"', m.group(2)):
            if e.group(1):
                entries.append((e.group(1), None))
            elif e.group(2):
                entries.append((None, e.group(2)))
        out[m.group(1)] = entries
    return out


def main():
    decls = {}
    for folder in sorted((ROOT / "game" / "mods").iterdir()):
        if (folder / "mod.toml").exists() or (folder / "mod.json").exists():
            for s in mod_manifest.read(folder).get("settings", []):
                decls[s["id"]] = s
    layout = tabs()
    if len(layout) < 5 or "graphics" not in layout:
        raise SystemExit("FAIL: game/mods/menu/src/layout.ts: TABS not as this check reads them")
    for tab, entries in layout.items():
        for i, (heading, _) in enumerate(entries):
            if not heading:
                continue
            section = []
            for later in entries[i + 1:]:
                if later[0]:
                    break
                section.append(later[1])
            if not section:
                raise SystemExit("FAIL: %s: the section %r has no rows" % (tab, heading))
            if all(k not in decls or any(h in decls[k] for h in HIDES) for k in section):
                raise SystemExit("FAIL: %s: every row of the section %r can be hidden: a GPU without them would show its "
                                 "title over nothing" % (tab, heading))
    graphics = layout["graphics"]
    if graphics[0] != (None, "quality_preset"):
        raise SystemExit("FAIL: the Graphics tab does not start with the Quality preset")
    titles = [h for h, _ in graphics if h]
    want = [title for title, _ in GRAPHICS]
    if titles != want:
        raise SystemExit("FAIL: the Graphics tab's sections are %r, not %r" % (titles, want))
    section_of, current = {}, None
    for heading, key in graphics:
        if heading:
            current = heading
        elif key in decls and current:
            section_of[decls[key]["label"]] = current
    for title, members in GRAPHICS:
        for name in members:
            if section_of.get(name) != title:
                raise SystemExit("FAIL: Graphics: %r is under %r, not %r" % (name, section_of.get(name), title))
    print("menu sections: OK (%d tabs; Graphics in %d sections)" % (len(layout), len(titles)))


if __name__ == "__main__":
    main()
