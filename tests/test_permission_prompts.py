"""What the permission prompt tells the player about a permission that amounts to running code on the PC
(modapi/schema/api.toml's `told` lines, which the game's prompt, the Mods tab and assets/modding/docs/permissions.md show).

`native` runs the mod's compiled code as the player. `memory.write` amounts to the same: the lifted game follows guest
pointers into host memory unchecked (host/hos.h, "GP alone wraps around to any host address"), so a mod that writes a
pointer the game then uses can make the game's own code read and write anywhere in the process, and run code there
(audit M6). Each says so in the same plain words, "as you, with full access to your files", and that it is only for a
mod whose source the player trusts; and the docs' table of the unsafe tier says what the prompt says. No game needed.

    python -I tests/test_permission_prompts.py
"""
from pathlib import Path
import sys
import tomllib

ROOT = Path(__file__).resolve().parents[1]
# (the permissions that run code on the PC as the player, by what they allow)
RUNS_CODE = ("native", "memory.write")
WORDS = ("as you, with full access to your files", "only for mods whose source you trust")


def main():
    with open(ROOT / "modapi/schema/api.toml", "rb") as f:
        told = {p["name"]: p["told"] for p in tomllib.load(f)["permission"]}
    unsafe = (ROOT / "assets/modding/docs/unsafe.md").read_text(encoding="utf-8")
    failures = []
    for name in RUNS_CODE:
        for w in WORDS:
            if w not in told[name]:
                failures.append("%s's prompt (%r) does not say %r" % (name, told[name], w))
        if "| `%s` | %s |" % (name, told[name]) not in unsafe:
            failures.append("assets/modding/docs/unsafe.md's table does not give %s's prompt as the schema has it" % name)
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("PASS: native and memory.write tell the player they run as them, with full access to their files")
    return 0


if __name__ == "__main__":
    sys.exit(main())
