"""Game-free: the Linux AppImage carries the controller fonts the button prompts are drawn from (third_party/kenney_input),
the keyboard face's (third_party/kenney_input_keyboard) and the hand-made faces (assets/prompt_faces), as longshot-build's
prompts read them (rust/crates/build-assets/src/prompts/mod.rs). Without them the prompts are "not made" and the game keeps
the Switch's icons.

python -I tests/test_appimage_prompt_fonts.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    script = (ROOT / "scripts/linux/appimage.sh").read_text(encoding="utf-8")
    prompts = (ROOT / "rust/crates/build-assets/src/prompts/mod.rs").read_text(encoding="utf-8")
    folders = re.findall(r'root\.join\("((?:third_party|assets)/[^"]+)"\)', prompts)
    if not {"third_party/kenney_input", "third_party/kenney_input_keyboard"} <= set(folders):
        raise SystemExit("FAIL: build-assets' prompts read no kenney_input folders under third_party: %s" % folders)
    for folder in folders:
        if not (ROOT / folder).is_dir():
            raise SystemExit("FAIL: %s does not exist" % folder)
        top, name = folder.split("/", 1)
        if top == "third_party":
            ok = re.search(r'^cp -a %s "\$T/third_party/"$' % re.escape(folder), script, re.M)
        else:
            ok = re.search(r'^cp -a [^\n]*\b%s\b[^\n]* "\$T/assets/"$' % re.escape(folder), script, re.M)
        if not ok:
            raise SystemExit("FAIL: scripts/linux/appimage.sh does not copy %s" % folder)
    print("ok: the AppImage copies %s" % ", ".join(folders))


if __name__ == "__main__":
    sys.exit(main())
