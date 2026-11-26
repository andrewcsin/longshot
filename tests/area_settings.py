"""The game's settings as the checks read them (#2434): the area mods' declarations (game/mods/<area>/mod.json, the
settings' owner since the cutover) and a stand-in for host/game_settings.h's HOS_SETTING in the checks that compile host
code alone.

    from area_settings import setting, HOS_SETTING_C
"""
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
AREAS = ["audio", "controls", "developer", "gameplay", "graphics", "interface"]


def settings():
    """{key: (area, declaration)} of every area mod's settings"""
    out = {}
    for area in AREAS:
        m = json.loads((ROOT / "game" / "mods" / area / "mod.json").read_text(encoding="utf-8"))
        for s in m.get("settings", []):
            out[s["id"]] = (area, s)
    return out


def setting(key):
    """The declaration of `key` (its .ini key), or None when no area mod declares it"""
    found = settings().get(key)
    return found[1] if found else None


def abi_field(key):
    """`key`'s field of LsSettings (game/settings_abi.h, generated from the declarations), or None"""
    text = (ROOT / "game" / "settings_abi.h").read_text(encoding="utf-8")
    return key if f" {key};" in text or f" {key}[" in text else None


# HOS_SETTING(field, id, otherwise) as a check's cut of host code reads it: the field must be one of the game's snapshot
# (LsSettings: a misspelt or missing field does not compile) and the value is the check's rx_option stub's for the
# row's number, so a check that sets a row by number keeps doing so (the header's own fallback until #2434 step f).
HOS_SETTING_C = (
    '#include "%s"\n' % (ROOT / "game" / "settings_abi.h").as_posix()
    + "#define HOS_SETTING(field, id, otherwise) \\\n"
    "    ((void)sizeof(((const LsSettings *)0)->field), rx_option((id), (otherwise)))\n"
)
