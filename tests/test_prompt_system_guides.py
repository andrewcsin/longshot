"""Game-free: every System-page guide texture follows the face's controller picture.

Issue 1211: the game has five ControllerGuide_Pro textures, but main only builds two of them per
face. The bumpers, triggers and d-pad frame stay the game's Pro Controller art (L1 and L2 share a
dot, R2 points into empty space, the d-pad frame lands on the left stick on PlayStation), and a
live face change leaves those lines drawn over the wrong picture. This checks that all five are
generated from the face's parts, with each fixed line ending on its own control, for every face.
The Switch face keeps the game's own images untouched.

python -I -B tests/test_prompt_system_guides.py
"""
import sys
from pathlib import Path

RUN_ALL_MODULES = ["PIL", "numpy"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import prompt_assets as P  # noqa: E402
import prompt_faces  # noqa: E402

SIZE = (1555, 1511)


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def game_images():
    """five guide atlases with only the labels' bars (the game's lines are what we must replace)"""
    from PIL import Image, ImageDraw
    out = []
    for _ in P.GUIDES:
        im = Image.new("L", SIZE, 0)
        d = ImageDraw.Draw(im)
        for x in P.BARS:
            d.rectangle((x - 1, 250, x + 1, 1400), fill=255)
        out.append(im)
    return out


def lit_near(im, x, y, radius=6):
    """whether an image has any lit pixel near (x, y)"""
    box = im.crop((round(x) - radius, round(y) - radius, round(x) + radius + 1, round(y) + radius + 1))
    return box.getbbox() is not None and box.getextrema()[1] > 127


def main():
    game = game_images()
    check(len(P.GUIDES) == 5, f"only {len(P.GUIDES)} guide textures are built (the game has five)")

    keep, _ = P.guide_layers(game, "switch")
    check(len(keep) == 5 and all(a.tobytes() == b.tobytes() for a, b in zip(keep, game)),
          "switch face: the game's guide images must stay byte-identical")

    for face in prompt_faces.FACES:
        where = P.parts(face)
        keep, moving = P.guide_layers(game, face)
        check(len(keep) == len(P.GUIDES), f"{face}: {len(keep)} guide images, want {len(P.GUIDES)}")

        # the fixed lines the game never makes per binding: each must reach its own control
        for tx, bar, row, pad in P.GUIDE_FIXED:
            check(pad in where, f"{face}: no part for {pad}")
            x, y, r = P.guide_at(where[pad])
            e = max(r - 2, 0)
            check(lit_near(keep[tx], x, y - e), f"{face}: guide {tx}'s line to {pad} does not reach its control")
            for other, part in where.items():
                if other == pad or len(part) != 3:
                    continue
                ox, oy, _ = P.guide_at(part)
                if abs(ox - x) < 3 and abs(oy - (y - e)) < 3:
                    check(False, f"{face}: guide {tx}'s line to {pad} ends on {other}")

        # the d-pad's frame is drawn round the d-pad, not another group
        for tx, bar, row, group in P.GUIDE_FIXED_FRAMES:
            check(all(p in where for p in group), f"{face}: no parts for d-pad group")
            cx, cy, e = P.guide_frame_at(where, group)
            check(any(lit_near(keep[tx], cx + dx, cy + dy) for dx, dy in
                      ((e, 0), (-e, 0), (0, e), (0, -e))), f"{face}: no d-pad frame in guide {tx}")

        # every guide texture is part of the face's output (the game's bars remain in all five)
        for tx, im in enumerate(keep):
            check(im.getbbox() is not None, f"{face}: guide {tx} is empty")
        check(any(tx in moving for tx in range(len(P.GUIDES))), f"{face}: no per-binding lines")

    print(f"ok: {len(P.GUIDES)} guide textures, {len(prompt_faces.FACES)} faces: every fixed line reaches "
          "its own control; the switch face is unchanged")


if __name__ == "__main__":
    main()
