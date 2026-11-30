"""The game's settings as the checks read them (#2434): the area mods' declarations (game/mods/<area>/mod.toml, the
settings' owner since the cutover) and a stand-in for host/game_settings.h's HOS_SETTING in the checks that compile host
code alone.

    from area_settings import setting, HOS_SETTING_C
"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from devtools import mod_manifest  # noqa: E402
import re  # noqa: E402
# (api::settings::AREA_MODS's folders, game/mods/<area> for its "system/<area>")
AREAS = [i[len("system/"):] for i in re.findall(r'"(system/[a-z0-9-]+)"', re.search(
    r"pub const AREA_MODS: &\[&str\] = &\[(.*?)\];",
    (ROOT / "game/crates/api/src/settings/mod.rs").read_text(encoding="utf-8"), re.S).group(1))]


def settings():
    """{key: (area, declaration)} of every area mod's settings"""
    out = {}
    for area in AREAS:
        m = mod_manifest.read(ROOT / "game" / "mods" / area)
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
# (LsSettings: a misspelt or missing field does not compile) and the value is the check's own stand-in's for the old
# row number, named rx_option after the renderer's call that once answered it (gone, #2434 f: the host reads the
# snapshot), so a check that sets a setting by its number keeps doing so.
HOS_SETTING_C = (
    '#include "%s"\n' % (ROOT / "game" / "settings_abi.h").as_posix()
    + "#define HOS_SETTING(field, id, otherwise) \\\n"
    "    ((void)sizeof(((const LsSettings *)0)->field), rx_option((id), (otherwise)))\n"
    # (host/game_settings.h's other readers, as a fixture has them: the menu's hold its rx_option(1), no snapshot, the
    # Controls page's Toggle column its rx_option(HOS_OPT_HOLD_TOGGLE, 54))
    # (the start's snapshot, HOS_SETTING_START: none in a fixture, every field its `otherwise`; a check that needs one
    # defines its own after this)
    "#undef HOS_SETTING_START\n"   # (game_options_stub.h's, where a fixture included it first)
    "#define HOS_SETTING_START(field, otherwise) ((void)sizeof(((const LsSettings *)0)->field), (otherwise))\n"
    "int rx_option(int id, int otherwise);\n"
    "int hos_input_held(void) { return rx_option(1, 0); }\n"
    "const LsSettings *game_settings(void) { return 0; }\n"
    "uint32_t hos_hold_toggles(const LsSettings *s) { (void)s; return (uint32_t)rx_option(54, 0); }\n"
)


# mkwvk::settings_now() / settings_start() as a check's cut of renderer code reads them (tests/settings_stand_in.h: one
# all-zero snapshot, mkwvk::test_settings(), that a fixture may set first). Put it at file scope, before the cut code.
SETTINGS_CXX = '#include "%s"\n' % (ROOT / "tests" / "settings_stand_in.h").as_posix()
