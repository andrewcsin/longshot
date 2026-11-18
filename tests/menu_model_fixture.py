"""For the checks that compile gpu/vk/vk_menu.cpp's Row, ini_key, row_shown, is_slider or set_row by their text (#1633): a row
there can be one a module describes (menu_model.h), Row.setting, so a fixture includes the model's header first. Standard
library only.

    sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
    from menu_model_fixture import menu_model_prelude, menu_model_member

menu_model_prelude(root): the #include of root's gpu/vk/menu_model.h and `namespace menu = mkwvk::menu;`, to put first in
the fixture; "" for a checkout without the model (an older one a check is run against, --source). menu_model_member(root):
the member a fixture's own Row stub needs for the real ini_key and the rest to compile, "" likewise.
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def _header(root):
    return Path(root or ROOT) / "gpu" / "vk" / "menu_model.h"


def menu_model_prelude(root=None):
    header = _header(root)
    if not header.exists():
        return ""
    return '#include "%s"\nnamespace menu = mkwvk::menu;\n' % header.resolve().as_posix()


def menu_model_member(root=None):
    return "const menu::Setting* setting = nullptr; " if _header(root).exists() else ""
