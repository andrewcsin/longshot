"""Game-free: the button prompts' constants agree across the build and the game. The font patch and the texts' codes at
run time are the core's Rust (game/crates/game-core/src/prompts.rs, whose tests check them against the C they replaced); this
checks what ties them to the font as built (builder/crates/build-assets/src/prompts/): prompts.rs's code points, bases,
the sticks' icons and ways and the default movement keys; and the faces' order and the defaults in the host:
host/prompts.c faces[] and switch_pad, gpu/vk/vk_api.h HOS_PROMPT_*, build-assets' FACES (after the Switch, then the
keyboard) and DEFAULT.

python -I -B tests/test_prompt_font_bind.py
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROMPTS = ROOT / "builder" / "crates" / "build-assets" / "src" / "prompts"
WAYS = "udlr"   # (HOS_KEY_MOVE_UP, _DOWN, _LEFT, _RIGHT)


class Prompts:
    """The button prompts' constants as the builder has them (builder/crates/build-assets/src/prompts/), read from its source"""
    def __init__(self):
        faces, keys, glyphs = ((PROMPTS / f).read_text(encoding="utf-8") for f in ("faces.rs", "keys.rs", "glyphs.rs"))

        def const(src, name):
            m = re.search(r"pub const %s: [^=]+=\s*(.*?);\n" % name, src, re.S)
            if not m:
                raise SystemExit("FAIL: build-assets' prompts have no %s: update this check" % name)
            return m.group(1)
        num = lambda src, name: int(const(src, name), 0)
        words = lambda src, name: re.findall(r'"([^"]*)"', const(src, name))
        self.PADS, self.DEFAULT = words(faces, "PADS"), words(faces, "DEFAULT")
        self.SWITCH = [int(c, 16) for c in re.findall(r"0x([0-9A-Fa-f]+)", const(faces, "SWITCH"))]
        self.STATIC = [int(c, 16) for c in re.findall(r"\(0x([0-9A-Fa-f]+),", const(faces, "STATIC"))]
        self.FACES = re.findall(r'^        name: "([a-z0-9]+)",', faces[faces.index("pub const FACES"):], re.M)
        self.ALL_FACES = ["switch"] + self.FACES + ["keyboard"]
        self.PAD_BASE, self.FACE_CODES = num(glyphs, "PAD_BASE"), num(glyphs, "FACE_CODES")
        self.STATIC_AT, self.BIND_BASE = num(glyphs, "STATIC_AT"), num(glyphs, "BIND_BASE")
        self.KEY_BASE, self.SLOT_BASE, self.SLOTS = num(keys, "KEY_BASE"), num(keys, "SLOT_BASE"), num(keys, "SLOTS")
        self.STICK_KEYS, self.STICK_GAME = num(keys, "STICK_KEYS"), num(keys, "STICK_GAME")
        self.STICKS = [(int(c, 16), s.lower(), w) for c, s, w in
                       re.findall(r'\(0x([0-9A-Fa-f]+), Stick::(\w+), "([udlr]+)"\)', const(keys, "STICKS"))]
        m = re.search(r"pub fn move_key\(way: char\) -> u32 \{\s*match way \{\s*'u' => (0x\w+),\s*'d' => (0x\w+),\s*"
                      r"'l' => (0x\w+),\s*_ => (0x\w+),", keys)
        if not m:
            raise SystemExit("FAIL: build-assets' move_key is not u d l, then r: update this check")
        self.MOVE = dict(zip("udlr", (int(v, 16) for v in m.groups())))


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def rs_const(src, name):
    m = re.search(r"const %s: [^=]+=\s*(.*?);\n" % name, src, re.S)
    check(m is not None, "game/crates/game-core/src/prompts.rs has no %s" % name)
    return m.group(1)


def rs_list(src, name):
    return [int(x, 0) for x in re.findall(r"0x[0-9A-Fa-f]+|\d+", rs_const(src, name).split("[", 1)[-1])]


def main():
    P = Prompts()
    src = (ROOT / "host" / "prompts.c").read_text(encoding="utf-8")
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    rs = (ROOT / "game" / "crates" / "game-core" / "src" / "prompts.rs").read_text(encoding="utf-8")

    faces = re.search(r"faces\[HOS_PROMPT_N\] = \{([^}]*)\}", src)
    check(faces is not None, "host/prompts.c has no faces[HOS_PROMPT_N]")
    names = re.findall(r'"([a-z0-9]+)"', faces.group(1))
    check(names == P.ALL_FACES and names[-1] == "keyboard",
          "faces[] %s is not the Switch, build-assets' FACES, then the keyboard" % names)
    enum = re.search(r"enum \{ (HOS_PROMPT_SWITCH[^}]*)\}", api)
    check(enum is not None, "gpu/vk/vk_api.h has no HOS_PROMPT_* enum")
    ids = [e.strip() for e in enum.group(1).split(",") if e.strip()]
    check(ids == ["HOS_PROMPT_" + n.upper() for n in names] + ["HOS_PROMPT_N"], "HOS_PROMPT_* %s is not faces[]" % ids)
    pads = re.search(r"switch_pad\[HOS_SW_N\] = \{([^}]*)\}", src)
    check(pads is not None, "host/prompts.c has no switch_pad[HOS_SW_N]")
    check([e.strip() for e in pads.group(1).split(",")] == ["HOS_PAD_" + p.upper() for p in P.DEFAULT],
          "host/prompts.c switch_pad is not build-assets DEFAULT")

    num = lambda name: int(rs_const(rs, name), 0)
    check(num("FACES") == len(names) and num("KEYBOARD") == len(names) - 1, "prompts.rs FACES, KEYBOARD are not faces[]'s")
    check(num("PAD_ART_N") == len(P.PADS), "prompts.rs PAD_ART_N is not build-assets PADS")
    for name in ("PAD_BASE", "FACE_CODES", "STATIC_AT", "SLOT_BASE", "SLOTS", "STICK_KEYS", "STICK_GAME", "BIND_BASE"):
        check(num(name) == getattr(P, name), "prompts.rs %s is not build-assets'" % name)
    check(P.KEY_BASE == P.PAD_BASE + P.FACE_CODES * len(names),
          "build-assets' keys.rs KEY_BASE is not past every face's code points (prompts.rs KEY_BASE)")
    check(rs_list(rs, "SWITCH_CODE") == P.SWITCH, "prompts.rs SWITCH_CODE is not build-assets SWITCH")
    check(rs_list(rs, "STATIC_CODE") == P.STATIC, "prompts.rs STATIC_CODE is not build-assets STATIC")
    check(rs_list(rs, "STICK_CODE") == [c for c, _, _ in P.STICKS], "prompts.rs STICK_CODE is not build-assets' STICKS")
    check(len(P.PADS) <= P.STATIC_AT and P.STATIC_AT + len(P.STATIC) <= P.FACE_CODES,
          "a face's pad icons and d-pad icons overlap or pass its code points")
    check(P.KEY_BASE + 256 <= P.STICK_KEYS and P.STICK_KEYS + 16 <= P.STICK_GAME and
          P.SLOT_BASE + P.SLOTS <= P.BIND_BASE, "the keyboard face's code points overlap")
    moves = [w for _, stick, w in P.STICKS if stick == "move"]
    check([stick for _, stick, _ in P.STICKS[:len(moves)]] == ["move"] * len(moves) and len(moves) == 7,
          "build-assets' keys.rs STICKS: the left stick's icons are not the first seven (prompts.rs STICK_WAYS)")
    check(rs_list(rs, "STICK_WAYS") == [sum(1 << WAYS.index(w) for w in ws) for ws in moves],
          "prompts.rs STICK_WAYS is not the ways of build-assets' keys.rs STICKS")
    check(rs_list(rs, "MOVE_DEFAULT") == [P.MOVE[w] for w in WAYS], "prompts.rs MOVE_DEFAULT is not build-assets' MOVE")
    print("ok: the button prompts' constants agree (faces, codes, bases, sticks, movement keys)")


if __name__ == "__main__":
    main()
