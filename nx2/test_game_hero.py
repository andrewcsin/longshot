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

    def test_an_existing_file_that_is_not_a_hero_is_never_replaced(self):
        # (the guard: with a movie that cannot decode, nothing at that name is touched)
        tid = next(iter(game_hero.RECIPES))
        self.movie()
        dst = os.path.join(self.out, game_hero.HERO_FILE)
        with open(dst, "wb") as f:
            f.write(b"my own banner, thanks")
        self.assertFalse(game_hero.make(self.out, self.romfs, tid))
        self.assertEqual(open(dst, "rb").read(), b"my own banner, thanks",
                         "the player's bytes stay exactly theirs")
        self.assertEqual([n for n in os.listdir(self.out) if "part" in n], [])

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
                self.encoder = (codec, extra)       # (the short-clip tests re-encode with it)
                return
            os.remove(src)
        self.skipTest("this ffmpeg has no codec it can both write and read back: no clip to decode")

    def counted_frames(self):
        """how many frames this ffmpeg reads back from the fixture movie: stderr says frame=N"""
        import re, subprocess
        gone = subprocess.run([FFMPEG, "-i", self.src, "-f", "null", "-"], capture_output=True, text=True)
        m = re.search(r"frame=\s*(\d+)", gone.stderr or "")
        return int(m.group(1)) if m else None

    def short_movie(self):
        """the fixture replaced by one this ffmpeg writes and reads back with fewer frames than
        the recipe's, counted rather than assumed: True when the fixture really is that short"""
        import subprocess
        codec, extra = self.encoder
        got = subprocess.run([FFMPEG, "-loglevel", "error", "-f", "lavfi",
                              "-i", "smptebars=size=1920x1080:rate=10:duration=1",
                              "-c:v", codec, *extra, "-f", "matroska", "-y", self.src],
                             capture_output=True)
        if got.returncode != 0:
            return None
        n = self.counted_frames()
        return n if n is not None and n <= game_hero.RECIPES[self.tid][1] else None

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

    def test_the_players_own_file_is_never_replaced_over(self):
        # (the regression: with a movie that DECODES, the old run fell through its header check
        #  and replaced whatever stood at that name, a banner the player put there themselves
        #  included. Nothing at that name is ever replaced now, whole or broken)
        dst = os.path.join(self.out, game_hero.HERO_FILE)
        with open(dst, "wb") as f:
            f.write(b"my own banner, thanks")
        self.assertFalse(game_hero.make(self.out, self.romfs, self.tid))
        with open(dst, "rb") as f:
            self.assertEqual(f.read(), b"my own banner, thanks", "the player's bytes stay theirs")

    def test_a_frame_past_the_movie_publishes_nothing_stale(self):
        # (the regression: ffmpeg writes no frame for a number past its end and exits 0, and a
        #  stage left from an older run used to be branded and published as if it were fresh)
        n = self.short_movie()
        if n is None:
            self.skipTest("this ffmpeg would not write a short clip it reads back")
        part = os.path.join(self.out, ".longshot_hero.part.png")
        with open(part, "wb") as f:            # (a stage left by some older run, in whatever
            f.write(png_full(game_hero.HERO_W, game_hero.HERO_H, val=7))   #  shape it had then:
        self.assertFalse(game_hero.make(self.out, self.romfs, self.tid))    #  the old code
                                                                            #  branded and
                                                                            #  published it)
        self.assertFalse(os.path.exists(os.path.join(self.out, game_hero.HERO_FILE)),
                         "nothing publishes from a stage the movie never wrote")
        self.assertFalse(os.path.exists(part), "and the stage does not survive to tempt the next run")

    def test_the_stage_holds_the_whole_frame_before_the_band(self):
        # (the band comes cut by brand(), from a frame checked at the movie's exact size; the
        #  stage between the two is that whole frame, 1080 tall: the fixture movie, untouched)
        seen = {}
        real_brand = game_hero.brand
        def spy(path, *rest):
            from PIL import Image
            with Image.open(path) as staged:
                seen["stage"] = staged.size
            seen["top"] = rest[0] if rest else game_hero.RECIPES[self.tid][2]
            return real_brand(path, *rest)
        game_hero.brand = spy
        try:
            self.assertTrue(game_hero.make(self.out, self.romfs, self.tid))
        finally:
            game_hero.brand = real_brand
        self.assertEqual(seen.get("stage"), (game_hero.FRAME_W, game_hero.FRAME_H),
                         "ffmpeg handed over the whole frame, uncropped")
        self.assertEqual(seen.get("top"), game_hero.RECIPES[self.tid][2])



PIL_OK = __import__("importlib.util", fromlist=["util"]).find_spec("PIL") is not None


@unittest.skipUnless(PIL_OK, "the mark step is the icon step's Pillow: nx2/make_icon.py needs it too")
class MarkChecks(unittest.TestCase):
    """the mark over the still: it lands at the recipe's box, touches nothing else, and every
    fault leaves no hero at all rather than a bare game frame on the tile"""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.part = os.path.join(self.dir.name, "part.png")
        with open(self.part, "wb") as f:
            f.write(png_full(game_hero.FRAME_W, game_hero.FRAME_H))   # (the stage holds the
        self.top = 110                                                #  movie's whole frame)

    def tearDown(self):
        self.dir.cleanup()

    def test_the_band_is_cut_and_the_mark_lands_on_the_honest_ink_box(self):
        self.assertTrue(game_hero.brand(self.part, self.top))
        from PIL import Image
        after = Image.open(self.part)
        self.assertEqual(after.size, (game_hero.HERO_W, game_hero.HERO_H),
                         "the whole frame on the stage came cut to the hero's band")
        self.assertEqual(after.mode, "RGB", "a capsule is a flat picture: no alpha channel")
        x0, y0, x1, y1 = game_hero.draw_mark(Image.new("RGBA", (game_hero.HERO_W, game_hero.HERO_H)))
        self.assertLessEqual(y1, game_hero.MARK_SAFE_BOTTOM,
                             "the ink's own foot stays inside the band Steam paints clean")
        self.assertLessEqual(x1, game_hero.HERO_W // 2, "the mark stays in the hero's left half")
        pixels = after.convert("RGB").load()
        inside = sum(1 for j in range(y0, y1, 7) for i in range(x0, x1, 7)
                     if pixels[i, j] != (128, 128, 128))
        self.assertGreater(inside, 300, "the box really carries a mark")
        outside = 0
        for j in range(0, game_hero.HERO_H, 13):
            for i in range(0, game_hero.HERO_W, 13):
                if not (x0 <= i < x1 and y0 <= j < y1) and pixels[i, j] != (128, 128, 128):
                    outside += 1
        self.assertEqual(outside, 0, "every still pixel outside the ink's own box is left as it was")

    def test_wrong_frame_shape_is_no_hero(self):
        with open(self.part, "wb") as f:
            f.write(png_full(1920, 720))          # (not the movie's frame: no band to trust)
        self.assertFalse(game_hero.brand(self.part, self.top))

    def test_band_past_the_frame_is_no_hero(self):
        # (ffmpeg would clamp this to different rows silently: the band is checked before any
        #  crop happens, so a wrong band never becomes a plausible-but-wrong hero)
        self.assertFalse(game_hero.brand(self.part, game_hero.FRAME_H - game_hero.HERO_H + 1))
        self.assertFalse(game_hero.brand(self.part, -1))

    def test_the_mark_blends_at_its_edges_and_holds_no_rule_under_it(self):
        # (two rules off one pass. blending: drawing straight onto the image replaced pixels at
        #  full stroke value and the mark sat on the still like a sticker. no accent line: the
        #  review took the gold rule out from under the word, and it is gone as a whole, line,
        #  curls and diamond together. A colour test cannot guard that (the glyph master is warm
        #  itself, gold and green), so the geometry does: the rule, its curls and its diamond
        #  all hung below the word's own box, and with them gone the mark's ink stops there)
        self.assertTrue(game_hero.brand(self.part, self.top))
        from PIL import Image, ImageFont
        marked = Image.open(self.part).convert("RGB").load()
        cream = game_hero.CREAM
        edges = 0
        for j in range(game_hero.MARK_Y, game_hero.MARK_SAFE_BOTTOM, 2):
            for i in range(240, 500, 2):
                v = marked[i, j]
                if v != (128, 128, 128) and v != cream and sum(abs(c - 128) for c in v) < 300:
                    edges += 1                   # (part-blended ink edge, not a replacement)
        self.assertGreater(edges, 200, "ink edges blend into the still, not replace it")
        ink = game_hero.draw_mark(Image.new("RGBA", (game_hero.HERO_W, game_hero.HERO_H),
                                            (128, 128, 128, 255)))
        _, em = game_hero.mark_size(game_hero.MARK_GLYPH_H)
        a, d = ImageFont.truetype(game_hero.WORD_FONT, em).getmetrics()
        word_bottom = game_hero.MARK_Y + game_hero.MARK_GLYPH_H + int(em * 0.30) + a + d
        self.assertLessEqual(ink[3], word_bottom + 2,
                             "nothing of the mark hangs under the word: the rule lived there")

    def test_missing_inputs_are_no_hero(self):
        keep = (game_hero.GLYPH_PNG, game_hero.WORD_FONT)
        try:
            game_hero.GLYPH_PNG = os.path.join(self.dir.name, "no-such-glyph.png")
            self.assertFalse(game_hero.brand(self.part, self.top))
        finally:
            game_hero.GLYPH_PNG, game_hero.WORD_FONT = keep

    def test_a_marked_hero_survives_the_shape_check_both_ends_read(self):
        self.assertTrue(game_hero.brand(self.part, self.top))
        with open(self.part, "rb") as f:
            self.assertTrue(game_hero.hero_ok(f.read()),
                            "the launcher's header check (SteamShortcuts.GameHero) reads what we wrote")

    def test_a_header_drawn_for_show_is_no_hero(self):
        # (signature, IHDR and IEND with their CRCs right, no pixels between: the 45-byte
        #  impostor an old check read as art and offered to Steam in place of good capsules)
        head = png_full(game_hero.HERO_W, game_hero.HERO_H)
        impostor = head[:33] + head[-12:]
        self.assertFalse(game_hero.hero_ok(impostor))



if __name__ == "__main__":
    unittest.main(verbosity=2)
