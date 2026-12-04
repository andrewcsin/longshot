"""For the checks that read the Insert menu's renderer side by its text (#1633, #2434 f): gpu/vk/vk_menu.cpp and its modules
(gpu/vk/settings/*.cpp, menu_module.h). The menu's rows are not there any more: every setting is declared by its area mod
(game/mods/<area>/mod.toml, read with tests/area_settings.py) and drawn by the menu system mod; the renderer's modules
are its appliers, presses and locks. Standard library only.

    sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
    from menu_model_fixture import menu_sources

menu_sources(root): vk_menu.cpp's text, menu_module.h's and every module's (gpu/vk/settings/*.cpp), for a check that
looks for an applier, a tx_ text or a lock by its text.
unbroken(text): text without vk_menu.cpp's breaks out of its anonymous namespace.
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def _vk(root):
    return Path(root or ROOT) / "gpu" / "vk"


def menu_sources(root=None):
    vk = _vk(root)
    # (and the game's texts for the renderer's reason codes)
    reasons = vk.parents[1] / "game/crates/api/src/services/renderer_reasons.rs"
    return "\n".join(p.read_text(encoding="utf-8") for p in [vk / "vk_menu.cpp", vk / "menu_module.h", reasons] +
                     sorted((vk / "settings").glob("*.cpp")))


def unbroken(text):
    """text without vk_menu.cpp's breaks out of its anonymous namespace (#1633: what modules ask the renderer, outside it):
    for a span a check compiles that crosses one"""
    return text.replace('} // namespace   // (#1633: asked by the modules too, menu_module.h\'s "what modules ask the renderer")\n', "").replace('namespace {   // (#1633: the anonymous namespace again, after what the modules ask)\n', "")
