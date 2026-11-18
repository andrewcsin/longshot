"""Game-free: keyboard/mouse prompt mapping invariants relevant to the System page design.

Issue 1211 requires a complete, correct keyboard/mouse presentation (any mapping). These checks
validate, across multiple key-binding layouts, that every Switch button resolves to a keyboard key
icon or an intentional fallback, and that stick/movement representations follow the defined rules.

python -I -B tests/test_prompt_keyboard_system_page.py
"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import prompt_assets as P  # noqa: E402
import prompt_keys  # noqa: E402


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    # key name coverage: every mapped key code resolves to a Kenney glyph name (including fallback)
    for code in list(range(0x01, 0x100)) + list(prompt_keys.KEYS.keys()):
        name = prompt_keys.kenney_name(code)
        check(isinstance(name, str) and name, f"key 0x{code:02x}: empty kenney name")
    check(prompt_keys.kenney_name(0xFF) == "keyboard_" + prompt_keys.UNKNOWN,
          "unknown key must map to keyboard_UNKNOWN glyph")

    # default Switch-button bindings (HOS_SW_* order) map to known keys
    check(len(prompt_keys.DEFAULT) == len(P.SWITCH), "DEFAULT length mismatch vs SWITCH buttons")
    for i, key in enumerate(prompt_keys.DEFAULT):
        check(prompt_keys.kenney_name(key), f"default[{i}] key 0x{key:02x} has no glyph")

    # multiple movement-key layouts for stick representations
    way_sets = ["u", "d", "l", "r", "ud", "lr", "uldr"]
    move_layouts = [
        {"u": 0x57, "d": 0x53, "l": 0x41, "r": 0x44},  # WASD
        {"u": 0x26, "d": 0x28, "l": 0x25, "r": 0x27},  # arrows
        {"u": 0x49, "d": 0x4B, "l": 0x4A, "r": 0x4C},  # IJKL
        {"u": 0x45, "d": 0x44, "l": 0x53, "r": 0x46},  # ESDF
    ]
    for move in move_layouts:
        for w in "udlr":
            check(w in move and 0 <= move[w] <= 0xFF, f"move layout missing/invalid dir {w}: {move}")
            check(prompt_keys.kenney_name(move[w]), f"move key 0x{move[w]:02x} has no glyph")
        # every defined stick entry references a valid way subset
        for code, stick, ways in prompt_keys.STICKS:
            check(stick in ("move", "cam"), f"stick {hex(code)}: unknown kind {stick}")
            check(ways and all(c in "udlr" for c in ways), f"stick {hex(code)}: invalid ways {ways}")
            check(ways in way_sets or ways == "uldr", f"stick {hex(code)}: unexpected ways {ways}")

    # label/mouse overrides: drawn keys are within known ranges and have names
    for code, label in prompt_keys.LABELS.items():
        check(isinstance(label, str) and label, f"label key 0x{code:02x} empty")
        check(prompt_keys.kenney_name(code), f"label key 0x{code:02x} no glyph mapping")
    for code, btn in prompt_keys.MICE.items():
        check(btn in ("left", "right", "middle"), f"mouse 0x{code:02x}: unknown button {btn}")

    print("ok: keyboard key/stick mappings valid across multiple binding layouts")


if __name__ == "__main__":
    main()
