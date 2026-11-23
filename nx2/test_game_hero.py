"""Game-free regressions for nx2/game_hero.py: python -I nx2/test_game_hero.py.

Nothing here reads a game: recipes, guards, the byte checks, and one made-up "movie" the
step decodes with whatever ffmpeg is on this PC (skipped when there is none, like the other
checks that need a tool)."""

import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game_hero

FFMPEG = game_hero.ffmpeg() or ""   # (empty here means every decode check below skips)


def png_full(w, h, val=128):
    """a whole flat PNG of w x h at one grey: brand() decodes it for real, unlike png() above
    (whose IHDR is all the shape checks read)"""
    import zlib
    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)
    raw = zlib.compress(b"".join(b"\x00" + bytes([val]) * w for _ in range(h)), 6)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", raw) + chunk(b"IEND", b"")


def png(w, h):
    """a minimal but real PNG of w x h: valid IHDR/IDAT/IEND, what hero_ok reads"""
    import zlib
    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)
    raw = zlib.compress(b"".join(b"\x00" + b"\x80" * w for _ in range(min(h, 4))))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", raw) + chunk(b"IEND", b""))


class ShapeChecks(unittest.TestCase):
    def test_own_shape_passes(self):
        self.assertTrue(game_hero.hero_ok(png(1920, 620)))

    def test_wrong_size_fails(self):
        self.assertFalse(game_hero.hero_ok(png(1920, 1080)))    # (the whole frame: a bad band)
        self.assertFalse(game_hero.hero_ok(png(1920, 630)))
        self.assertFalse(game_hero.hero_ok(png(960, 310)))

    def test_garbage_fails(self):
        for b in (b"", b"\x89PNG", b"not an image at all",
                  b"\xff\xd8\xff\xe0" + b"\x00" * 16,           # (a JPEG: not this shape)
                  png(1920, 620)[:12]):                          # (a PNG cut inside its IHDR)
            self.assertFalse(game_hero.hero_ok(b))

    def test_ihdr_past_the_end_stops_clean(self):
        # (declares more than it holds: False, not a crash)
        self.assertFalse(game_hero.hero_ok(b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00"))


class GuardChecks(unittest.TestCase):
    """every fault path writes nothing, prints its reason, and leaves the folder as it was"""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.out = self.dir.name
        self.romfs = os.path.join(self.out, "romfs")
        os.makedirs(self.romfs)

    def tearDown(self):
        self.dir.cleanup()

    def movie(self, name="Dm_StaffCredit_0005.webm"):
        d = os.path.join(self.romfs, *game_hero.MOVIE_DIR)
        os.makedirs(d, exist_ok=True)
        p = os.path.join(d, name)
        with open(p, "wb") as f:
            f.write(b"\x1a\x45\xdf\xa3" + b"\x00" * 64)   # (a webm signature: present, undecodable)
        return p

    def test_unknown_title_writes_nothing(self):
        self.movie()
        self.assertFalse(game_hero.make(self.out, self.romfs, 0x0000000000000001))
        self.assertEqual(os.listdir(self.out), ["romfs"])

    def test_missing_movie_writes_nothing(self):
        tid = next(iter(game_hero.RECIPES))
        self.assertFalse(game_hero.make(self.out, self.romfs, tid))
        self.assertEqual(os.listdir(self.out), ["romfs"])

    def test_no_ffmpeg_writes_nothing(self):
        self.movie()
        tid = next(iter(game_hero.RECIPES))
        old = game_hero.ffmpeg
        game_hero.ffmpeg = lambda: None
        try:
            self.assertFalse(game_hero.make(self.out, self.romfs, tid))
        finally:
            game_hero.ffmpeg = old
        self.assertEqual([n for n in os.listdir(self.out) if "hero" in n], [])
        self.assertEqual([n for n in os.listdir(self.romfs) if "part" in n], [])

    def test_undecodable_movie_writes_nothing_and_no_part(self):
        self.movie()
        tid = next(iter(game_hero.RECIPES))
        self.assertFalse(game_hero.make(self.out, self.romfs, tid))    # (the made-up webm: ffmpeg fails on it)
        self.assertEqual([n for n in os.listdir(self.out) if "hero" in n], [])

    def test_whole_hero_is_kept_without_touching_ffmpeg(self):
        tid = next(iter(game_hero.RECIPES))     # (no movie at all: a kept hero still answers True)
        with open(os.path.join(self.out, game_hero.HERO_FILE), "wb") as f:
            f.write(png(1920, 620))
        self.assertTrue(game_hero.make(self.out, self.romfs, tid))

    def test_half_hero_is_not_kept_and_makes_nothing_here(self):
        tid = next(iter(game_hero.RECIPES))     # (no movie either: False, and no new files)
        with open(os.path.join(self.out, game_hero.HERO_FILE), "wb") as f:
            f.write(b"\xff\xd8\xff\xd9")
        self.assertFalse(game_hero.make(self.out, self.romfs, tid))

    def test_recipe_in_finds_the_movie_and_its_absence(self):
        tid = next(iter(game_hero.RECIPES))
        self.assertIsNone(game_hero.recipe_in(self.romfs))
        self.movie()
        self.assertEqual(game_hero.recipe_in(self.romfs), tid)


@unittest.skipUnless(FFMPEG, "needs ffmpeg on this PC")
class DecodeChecks(unittest.TestCase):
    """the real pipeline: a movie this ffmpeg decodes, out of a made-up romfs, to a whole hero.
    The hero lands with the mark on it, and the mark needs the same Pillow the game's icon step
    needs (nx2/make_icon.py): a Python without it gets no hero by design, so these skip without
    it and MarkChecks below says so out loud."""

    @classmethod
    def setUpClass(cls):
        import importlib.util
        if importlib.util.find_spec("PIL") is None:
            raise unittest.SkipTest("the hero lands marked: no Pillow, no hero (see MarkChecks)")

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.out = self.dir.name
        self.romfs = os.path.join(self.out, "romfs")
        d = os.path.join(self.romfs, *game_hero.MOVIE_DIR)
        os.makedirs(d, exist_ok=True)
        tid, (movie, _frame, top) = next(iter(game_hero.RECIPES.items()))
        self.tid, self.top = tid, top
        # (a real clip with more frames than the recipe numbers — the recipe's 829 lands inside
        #  at ten a second — 1080 tall so the band cuts something. Whatever encoder AND decoder
        #  this ffmpeg has, muxed -f matroska (the .webm name picks the WebM muxer, which only
        #  takes VP8/VP9/AV1; content is what the reader goes by): vp8, then h264, then mjpeg.
        #  The recipe's frame and band are cut out by the step under test)
        import subprocess
        src = os.path.join(d, movie)
        secs = game_hero.RECIPES[tid][1] // 10 + 2
        for codec, extra in (("libvpx", ["-deadline", "fastest", "-row-mt", "1"]),
                             ("libx264", ["-preset", "ultrafast", "-vf", "format=yuv420p"]),
                             ("mjpeg", ["-q:v", "4", "-vf", "format=yuvj420p"])):
            got = subprocess.run([FFMPEG, "-loglevel", "error", "-f", "lavfi",
                                  "-i", f"smptebars=size=1920x1080:rate=10:duration={secs}",
                                  "-c:v", codec, *extra, "-f", "matroska", "-y", src], capture_output=True)
            if got.returncode != 0:
                continue
            back = subprocess.run([FFMPEG, "-loglevel", "error", "-i", src,
                                   "-frames:v", "1", "-f", "null", "-"], capture_output=True)
            if back.returncode == 0:
                self.src = src
                return
            os.remove(src)
        self.skipTest("this ffmpeg has no codec it can both write and read back: no clip to decode")

    def tearDown(self):
        self.dir.cleanup()

    def test_frame_and_band_land_at_exact_size(self):
        self.assertTrue(game_hero.make(self.out, self.romfs, self.tid))
        with open(os.path.join(self.out, game_hero.HERO_FILE), "rb") as f:
            b = f.read()
        self.assertTrue(game_hero.hero_ok(b), "the made hero reads at the hero's exact size")
        self.assertLess(len(b), game_hero.MAX_HERO_BYTES, "and under the size ceiling")

    def test_rerun_keeps_the_hero(self):
        self.assertTrue(game_hero.make(self.out, self.romfs, self.tid))
        first = open(os.path.join(self.out, game_hero.HERO_FILE), "rb").read()
        self.assertTrue(game_hero.make(self.out, self.romfs, self.tid))
        self.assertEqual(open(os.path.join(self.out, game_hero.HERO_FILE), "rb").read(), first)



PIL_OK = __import__("importlib.util", fromlist=["util"]).find_spec("PIL") is not None


@unittest.skipUnless(PIL_OK, "the mark step is the icon step's Pillow: nx2/make_icon.py needs it too")
class MarkChecks(unittest.TestCase):
    """the mark over the still: it lands at the recipe's box, touches nothing else, and every
    fault leaves no hero at all rather than a bare game frame on the tile"""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.part = os.path.join(self.dir.name, "part.png")
        with open(self.part, "wb") as f:
            f.write(png_full(1920, 620))

    def tearDown(self):
        self.dir.cleanup()

    def test_the_mark_lands_at_its_box_and_nowhere_else(self):
        self.assertTrue(game_hero.brand(self.part))
        from PIL import Image
        after = Image.open(self.part)
        self.assertEqual(after.size, (game_hero.HERO_W, game_hero.HERO_H))
        self.assertEqual(after.mode, "RGB", "a capsule is a flat picture: no alpha channel")
        x, y, bw, bh = game_hero.draw_mark(Image.new("RGBA", (game_hero.HERO_W, game_hero.HERO_H)))
        self.assertLessEqual(y + bh, game_hero.MARK_SAFE_BOTTOM,
                             "the mark's foot stays inside the band Steam paints clean")
        self.assertLessEqual(x + bw, game_hero.HERO_W // 2, "the mark stays in the hero's left half")
        pixels = after.convert("RGB").load()
        inside = sum(1 for j in range(y, y + bh, 7) for i in range(x, x + bw, 7)
                     if pixels[i, j] != (128, 128, 128))
        self.assertGreater(inside, 300, "the box really carries a mark")
        outside = 0
        for j in range(0, game_hero.HERO_H, 13):
            for i in range(0, game_hero.HERO_W, 13):
                if not (x - 4 <= i <= x + bw + 4 and y - 4 <= j <= y + bh + 4) \
                        and pixels[i, j] != (128, 128, 128):
                    outside += 1
        self.assertEqual(outside, 0, "every still pixel away from the mark box is left as it was")

    def test_wrong_shape_is_no_hero(self):
        with open(self.part, "wb") as f:
            f.write(png_full(1920, 1080))
        self.assertFalse(game_hero.brand(self.part))

    def test_missing_inputs_are_no_hero(self):
        keep = (game_hero.GLYPH_PNG, game_hero.WORD_FONT)
        try:
            game_hero.GLYPH_PNG = os.path.join(self.dir.name, "no-such-glyph.png")
            self.assertFalse(game_hero.brand(self.part))
        finally:
            game_hero.GLYPH_PNG, game_hero.WORD_FONT = keep

    def test_a_marked_hero_survives_the_shape_check_both_ends_read(self):
        self.assertTrue(game_hero.brand(self.part))
        with open(self.part, "rb") as f:
            self.assertTrue(game_hero.hero_ok(f.read()),
                            "the launcher's header check (SteamShortcuts.GameHero) reads what we wrote")



if __name__ == "__main__":
    unittest.main(verbosity=2)
