"""The game's own banner, for what the launcher puts on the Steam tile's detail page.

    python -I nx2/game_hero.py <game folder>      make longshot_hero.png in the folder, or say why not

Steam draws the detail page's hero from a 1920x620 image. What suits it is the player's own
game's own footage: the build picks one still out of a movie in the player's romfs and writes
it as longshot_hero.png, beside longshot_title.txt and .longshot_icon.jpg (nx2/game_title.py
does the same for the window's title and icon). The still is the player's own game's and stays
in their folder: nothing game-derived ships in this repository, and the launcher's own tile
art stays generated (LongshotLauncher, scripts/make_artwork.py). The launcher prefers this
file for the hero slot when the folder has one, and its generated art when it does not. PNG,
like every slot the launcher writes: the tile's art is one shape end to end.

The recipe is a pointer, not the image: which movie, which frame, which band of it. Movies
differ between games and dumps, so an unknown title, a missing movie, no ffmpeg, or any decode
fault writes nothing and stops nothing: a build without a hero is a build as it was.

The banner lands branded: the still is composed with the project's own mark, drawn at build
time from files the repository already ships (assets/longshot.png and the Libertinus face the
start-up screen falls back to) — the same instruction-over-art rule as the launcher's capsule
script. Two kinds of pixels, one rule: the game's still is the player's own and never leaves
their folder; the mark is Longshot's own and is never stored, only redrawn from the recipe.
Either the hero comes out with its mark or nothing is written at all: the launcher's own
generated banner (which carries its own mark) stands instead, so a game frame never lands
without a brand on it.

The decoder is the FFmpeg the build's own tools carry (scripts/linux/deps.sh pins it, with
dav1d, for the game's AV1 movies): LONGSHOT_FFMPEG names its program; a plain ffmpeg on PATH
serves the same. The pinned static build has no program, so a real ffmpeg is what runs.
"""
import os
import shutil
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # (python -I leaves the script folder off)
import nup as _nup  # noqa: E402

HERO_FILE = "longshot_hero.png"   # (the banner, in the game folder: the launcher reads it for the grid's _hero slot)
MOVIE_DIR = ("Event", "Movie")    # (romfs' movies: webm; AV1 on the Switch 2 builds)
# (title id, from the .nup's own table (nx2/nup.py), to the recipe: the movie, the frame, and the
#  1920x620 band of it. Chosen on a real dump by eye over the whole two seconds around it, frame
#  by frame: the pedestal chamber's pull, where the sword, Link and Navi all sit inside the band,
#  which then runs 120 px above the middle to keep its bottom edge off the source's lower rows)
RECIPES = {
    0x0400486024DEC000: ("Dm_StaffCredit_0005.webm", 829, 110),
}
MAX_HERO_BYTES = 8 << 20          # (a hero PNG sits near 1 MB: well over this reads as broken output)
HERO_W, HERO_H = 1920, 620
FRAME_W, FRAME_H = 1920, 1080     # (every movie in this dump's romfs decodes at 1080p: the frame
                                  #  ffmpeg must hand over before the band is cut from it)

# ---- the mark on the banner: instructions, not stored art ----------------------------------
# (the still arrives bare from ffmpeg; the Longshot mark is drawn onto it here, from the files
#  this repository already ships: the start-up screen's glyph (assets/longshot.png, the same
#  picture vk_imgui.cpp uploads as a texture) and the Libertinus face the start-up screen falls
#  back to (third_party/fonts/libertinus; the game's own menu font cannot ship). Nothing
#  composed is committed anywhere: the mark exists only in the player's own folder, and only
#  ever over their own game's still. The proportions follow the emulator's start-up screen
#  (gpu/vk/vk_menu.cpp draw_startup) and the launcher's capsule recipe (LongshotLauncher
#  scripts/make_artwork.py): the word cream, spaced 0.14 of its size, the gold flourish under
#  it. Those three live in both repos on purpose; keep them in step by hand.)
GLYPH_PNG = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "assets", "longshot.png")
WORD_FONT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                         "third_party", "fonts", "libertinus", "LibertinusSerif-Semibold.ttf")
WORD = "LONGSHOT"
CREAM = (246, 232, 204)           # ui::kBannerInk's heading colour on the start-up screen
GOLD = (214, 170, 96)             # ui::kAccent
GAP_RATIO = 0.14                  # ui::spaced's gap as a share of the letter size
K_PER_EM = 42.0 * 0.86            # the start-up screen's own scale: 42*k of word per 0.86*s
GLYPH_HAZE = 60                   # (the master's soft edge: below this alpha it's glow haze, not mark)

# where the mark sits on the 1920x620 hero, and how big: set on the Deck's own screen, in Steam's
# own rendering, twice over (desktop and Gaming mode). Two bands decide it, both measured against
# the live page rather than assumed:
#   - Steam paints its Play-panel gradient over the hero's foot: the page holds its colour clean
#     down to about y 498 of 620 and darkens hard below, so the mark's foot stays above that.
#   - Gaming mode's pane is a wider, shorter window on the same file and Steam fits it by cutting
#     the hero's top and bottom alike; the mark must survive a cut of a couple of hundred px.
# The size that answers both, from the larger size Angela first chose, is 75% of it; and from the
# centred placement that then rode too high on the Deck's TV, twice the word's own text height
# down. The numbers are that result, and the comment above is why they are what they are.
MARK_GLYPH_H = 251                # (the glyph's tall side in px; its word is 0.15 of it)
MARK_EM_RATIO = 0.15
MARK_X, MARK_Y = 254, 180         # (the block's top-left: left third, foot inside the clean band)
MARK_SAFE_BOTTOM = 498            # (below this Steam's gradient starts: the mark must end above)


def ffmpeg():
    """the decoder's program: LONGSHOT_FFMPEG first, else the one on PATH, else None"""
    p = os.environ.get("LONGSHOT_FFMPEG") or shutil.which("ffmpeg")
    return p if p and os.path.exists(p) else None


def _crc(tag, data):
    import zlib
    return struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)


def hero_ok(b):
    """bytes that are a whole PNG whose IHDR says the hero's exact size: this step's shape, and
    the one shape the launcher's grid slots carry. Whole means whole: the IHDR where a PNG keeps
    it, with its own chunk length and CRC right, and the IEND at the end. A twenty-five-byte
    impostor that only draws the header reads as broken here, not as art, and neither end takes
    a file cut mid-chunk: a hero published half-written is a broken capsule on the tile"""
    if (b[:8] != b"\x89PNG\r\n\x1a\n" or len(b) < 45 or len(b) > MAX_HERO_BYTES
            or b[8:12] != b"\x00\x00\x00\x0d" or b[12:16] != b"IHDR"):
        return False
    ihdr = b[16:29]
    if struct.unpack(">II", ihdr[:8]) != (HERO_W, HERO_H) or b[29:33] != _crc(b"IHDR", ihdr):
        return False
    if b"IDAT" not in b[33:-12]:       # (pixels between the header and the end: a PNG that only
        return False                   #  draws its IHDR is an impostor, not a picture)
    # (the tail: 0x00 00 00 00 IEND + its CRC, the last 12 bytes of any PNG)
    return b[-12:] == b"\x00\x00\x00\x00IEND" + _crc(b"IEND", b"")


def title_id(nup_path):
    """the id of the title nup.py would extract from the .nup, or None for anything unreadable.
    SystemExit is caught too: nup names a bad package loudly and quits, and an optional banner
    step has no business taking a build down with it"""
    try:
        n = _nup.Nup(nup_path)
        try:
            return _nup.pick_title(n, None)["id"]
        finally:
            n.f.close()
    except (OSError, ValueError, KeyError, IndexError, struct.error, SystemExit):
        return None


def mark_inputs():
    """the repository's own mark inputs, or None with the reason: the start-up screen's glyph
    master and the face it falls back to. Both are files this repository already ships, and the
    mark is drawn from them at build time: no composed picture is stored in the repository"""
    for f, what in ((GLYPH_PNG, "the glyph master (assets/longshot.png)"),
                    (WORD_FONT, "the start-up screen's fall-back face (third_party/fonts/libertinus)")):
        if not os.path.isfile(f):
            print("%s is not in this checkout: the tile keeps the launcher's own banner" % what, flush=True)
            return None
    return True


def glyph_cut():
    """the glyph master on transparency, its glow haze dropped and its own box cropped: the same
    trim scripts/make_artwork.py makes of it for the launcher's capsules"""
    from PIL import Image
    g = Image.open(GLYPH_PNG).convert("RGBA")
    a = g.getchannel("A").point(lambda v: 255 if v >= GLYPH_HAZE else 0)
    g.putalpha(a)
    return g.crop(a.getbbox())


def bez(pts, n=40):
    """ui::flourish's cubic through four points, sampled: scripts/make_artwork.py's same helper"""
    out = []
    for i in range(n + 1):
        t = i / n
        u = 1.0 - t
        (x0, y0), (x1, y1), (x2, y2), (x3, y3) = pts
        out.append((u*u*u*x0 + 3*u*u*t*x1 + 3*u*t*t*x2 + t*t*t*x3,
                    u*u*u*y0 + 3*u*u*t*y1 + 3*u*t*t*y2 + t*t*t*y3))
    return out


def flourish(d, x0, x1, y, em):
    """ui::flourish (gpu/vk/vk_ui.h): a line, two mirrored curls, a diamond at the middle, under
    the word only (x0..x1 is the word's own width, not the capsule's span). Its faint connector
    is stronger than the start-up screen's 0.35: over the game's own stone wall a 0.35 line goes
    invisible and the flourish reads as two disconnected curls instead of one rule"""
    s = em / K_PER_EM
    m = (x0 + x1) / 2.0
    t = max(1.0, 0.8 * s)
    line = [(int(round(x0)), int(round(y))), (int(round(x1)), int(round(y)))]
    d.line(line, fill=tuple(GOLD) + (120,), width=int(round(t)))
    curl = tuple(GOLD) + (int(0.8 * 255),)
    for side in (-1, 1):
        k = float(side)
        d.line([(int(round(px)), int(round(py))) for px, py in
                bez([(m + k * 4 * s, y), (m + k * 11 * s, y - 7 * s),
                     (m + k * 21 * s, y - 6 * s), (m + k * 19 * s, y)])],
               fill=curl, width=max(1, int(round(1.3 * s))))
        d.line([(int(round(px)), int(round(py))) for px, py in
                bez([(m + k * 19 * s, y), (m + k * 17 * s, y + 5 * s),
                     (m + k * 11 * s, y + 4 * s), (m + k * 12 * s, y + 1 * s)])],
               fill=curl, width=max(1, int(round(1.3 * s))))
    r = int(round(2.2 * s))
    mi, yi = int(round(m)), int(round(y))
    d.polygon([(mi, yi - r), (mi + r, yi), (mi, yi + r), (mi - r, yi)], fill=curl)


_GLYPH = []


def _glyph_cache():
    """the trimmed glyph, decoded once per run (its aspect sets the block's width)"""
    if not _GLYPH:
        _GLYPH.append(glyph_cut())
    return _GLYPH[0]


def mark_size(gh):
    """the block's width and word size at a glyph of gh tall: the start-up screen's stack, the
    word 0.15 of the glyph, letters 0.14 of the word apart, and the block as wide as the wider
    of glyph and word. No height here: draw_mark reports where the ink actually landed, and the
    tests hold that to the band rather than this arithmetic"""
    from PIL import ImageFont
    em = max(8, int(gh * MARK_EM_RATIO))
    font = ImageFont.truetype(WORD_FONT, em)
    gap = em * GAP_RATIO
    word_w = int(round(sum(font.getlength(ch) for ch in WORD) + gap * (len(WORD) - 1)))
    g = _glyph_cache()
    gw = max(1, int(gh * g.size[0] / g.size[1]))
    return max(gw, word_w), em


def draw_mark(canvas):
    """the mark drawn onto the hero's RGBA image at the recipe's place through its own transparent
    layer, then composited: the gold's alphas then mean what they say (the curls 0.8, the
    connector 120/255 over the game's stone, as the review samples had them), where drawing
    straight onto the image would replace pixels instead of blending them. It returns the box the
    ink really covers, (x0, y0, x1, y1) exclusive, from the layer's own alpha: nothing has to
    trust arithmetic about where a pen landed. The block is pulled up when the ink would cross
    the band Steam paints clean, at any glyph size, and that guarantee is on the ink, not on the
    box's maths."""
    from PIL import Image, ImageDraw
    g = _glyph_cache()
    gh = MARK_GLYPH_H
    gw = max(1, int(gh * g.size[0] / g.size[1]))
    glyph = g.resize((gw, gh), Image.LANCZOS)
    bw, em = mark_size(gh)
    x, y = MARK_X, MARK_Y
    layer = Image.new("RGBA", canvas.size, (0, 0, 0, 0))
    layer.alpha_composite(glyph, (x + (bw - gw) // 2, y))
    d = ImageDraw.Draw(layer)
    from PIL import ImageFont
    font = ImageFont.truetype(WORD_FONT, em)
    gap = em * GAP_RATIO
    wy = y + gh + int(em * 0.30)
    total = sum(font.getlength(ch) for ch in WORD) + gap * (len(WORD) - 1)
    px = float(x + (bw - total) / 2.0)
    for ch in WORD:
        d.text((px, wy), ch, font=font, fill=tuple(CREAM) + (255,))
        px += font.getlength(ch) + gap
    ascent, descent = font.getmetrics()
    flourish(d, x + (bw - total) / 2.0, x + (bw + total) / 2.0,
             wy + ascent + descent + int(em * 0.18), em)
    ink = layer.getchannel("A").getbbox()               # (the honest box: where ink is)
    if ink is None:                                     # (no ink at all: an empty master, which
        return (0, 0, 0, 0)                             #  glyph_cut's own checks are for)
    if ink[3] > MARK_SAFE_BOTTOM:                       # (the band Steam paints clean wins, in px)
        dy = ink[3] - MARK_SAFE_BOTTOM
        shifted = Image.new("RGBA", canvas.size, (0, 0, 0, 0))
        shifted.paste(layer, (0, -dy))
        layer, ink = shifted, shifted.getchannel("A").getbbox()
    canvas.alpha_composite(layer)
    return ink


def recipe_in(romfs):
    """the title id whose recipe's movie stands in this romfs (a folder built without its .nup
    at hand: the game says which it is by the movies it has), or None"""
    for tid, (movie, _, _) in RECIPES.items():
        if os.path.isfile(os.path.join(romfs, *MOVIE_DIR, movie)):
            return tid
    return None


def make(out, romfs, tid):
    """longshot_hero.png in the game folder out, from its romfs: True when the folder has a whole
    one after this (made now, or already there), False having touched nothing else. Nothing here
    stops a build: every fault ends False with its reason printed, and the launcher's own banner
    then stands on the tile.

    The still is decoded whole and cut here, not by ffmpeg's crop filter: ffmpeg clamps an
    out-of-bounds band silently and crops the wrong rows, and a hero off the wrong rows looks as
    right as one off the right ones. The decode's exact size is checked, then Pillow (already
    needed for the mark) cuts the band. The frame number is ffmpeg's: it counts over the whole
    file as the game counts its frames, and a file with fewer frames than that writes nothing at
    all, which is said rather than papered over."""
    dst = os.path.join(out, HERO_FILE)
    try:            # (anything already at that name is left exactly as found, whole or broken:
                    #  a banner the player put there themselves is theirs, and one this step made
                    #  before keeps the recipe it was made under; a broken one is said so and
                    #  hands the tile back to the launcher's own banner rather than being
                    #  replaced over an owner nobody asked)
        with open(dst, "rb") as f:
            if hero_ok(f.read(MAX_HERO_BYTES + 1)):
                return True
            print("a %s is already in the game folder and is not a whole hero: left as it is, "
                  "the tile keeps the launcher's own banner" % HERO_FILE, flush=True)
            return False
    except FileNotFoundError:
        pass
    except OSError:
        return False
    r = RECIPES.get(tid)
    if r is None:
        print("this title has no hero recipe: the tile keeps the launcher's own banner", flush=True)
        return False
    movie, frame, top = r
    src = os.path.join(romfs, *MOVIE_DIR, movie)
    if not os.path.isfile(src):
        print("the hero's movie %s is not in this dump: the tile keeps the launcher's own banner" % movie, flush=True)
        return False
    ff = ffmpeg()
    if ff is None:
        print("no ffmpeg to read the hero's movie (LONGSHOT_FFMPEG, or one on PATH): "
              "the tile keeps the launcher's own banner", flush=True)
        return False
    part = os.path.join(out, ".longshot_hero.part.png")   # (staged with a real extension: ffmpeg
    try:                                                  # picks its muxer by the name it ends in)
        # (one frame, whole, counted over the file as the game counts its frames. The stage is
        #  removed first: ffmpeg writes nothing for a frame past its end and exits 0, and a part
        #  left from an older run would pass for a fresh one and be branded and published. It is
        #  never a link either: an existing one is unlinked, not followed)
        try:
            os.remove(part)
        except FileNotFoundError:
            pass
        got = subprocess.run(
            [ff, "-loglevel", "error", "-i", src,
             "-vf", "select=eq(n\\,%d)" % frame,
             "-fps_mode", "passthrough", "-frames:v", "1", "-compression_level", "9",
             "-update", "1", part],
            capture_output=True, timeout=600)
        if got.returncode != 0 or not os.path.isfile(part):
            why = got.stderr.decode("utf-8", "replace").strip()
            if not why and got.returncode == 0:
                why = ("frame %d is past the end of %s: it holds fewer frames" % (frame, movie))
            print("the hero's movie would not give up frame %d (%s): the tile keeps the launcher's own banner"
                  % (frame, why), flush=True)
        elif brand(part, top):         # (cuts the band, checks the shape, draws the mark: see brand)
            with open(part, "rb") as f:
                b = f.read(MAX_HERO_BYTES + 1)
            if not hero_ok(b):
                print("the hero came out the wrong shape or size: the tile keeps the launcher's own banner", flush=True)
            elif os.path.exists(dst):   # (filled between the look above and this one: theirs stands)
                print("a %s arrived in the game folder while this one was being made: theirs stands" % HERO_FILE, flush=True)
            else:
                os.replace(part, dst)
                print("the game's banner: %s, from %s's frame %d, with Longshot's mark drawn from the repository's own glyph and face"
                      % (HERO_FILE, movie, frame), flush=True)
                return True
    except (OSError, subprocess.TimeoutExpired) as e:
        print("the hero's still was not made (%s): the tile keeps the launcher's own banner" % e, flush=True)
    finally:
        try:
            os.remove(part)
        except OSError:
            pass
    return False


def brand(path, top):
    """the still at path (staged, not yet the hero) cut to the recipe's band and marked: True
    when the file now carries both. The band is cut here, from the frame ffmpeg decoded whole,
    after checking that frame's exact size: ffmpeg's own crop filter clamps an out-of-bounds
    band silently and crops the wrong rows, which no after-the-fact shape check can see. A mark
    that cannot be drawn (no Pillow in this Python, a master or face missing from the checkout,
    a file that will not decode, a frame that is not the movie's whole size) leaves NO hero
    rather than a bare game frame on the tile: the launcher's own banner, which carries its own
    mark, stands instead. Nothing here stores a composed picture: the mark is drawn fresh from
    the repository's inputs every build, and the result lives only in the player's own game
    folder"""
    if mark_inputs() is None:
        return False
    try:
        import io
        from PIL import Image
        with open(path, "rb") as f:
            src = f.read(MAX_HERO_BYTES + 1)
        im = Image.open(io.BytesIO(src))
        im.load()
        if im.size != (FRAME_W, FRAME_H):
            print("the hero's frame is %s here, not the movie's %s: the tile keeps the launcher's own banner"
                  % (im.size, (FRAME_W, FRAME_H)), flush=True)
            return False
        if not 0 <= top <= FRAME_H - HERO_H:
            print("the hero's band top %d lies outside the movie's %d rows: the tile keeps the launcher's own banner"
                  % (top, FRAME_H), flush=True)
            return False
        canvas = im.convert("RGBA").crop((0, top, HERO_W, top + HERO_H))
        ink = draw_mark(canvas)
        canvas.convert("RGB").save(path, format="PNG", compress_level=9)
        print("the mark: %dx%d to %dx%d (the hero's own pixels left whole)"
              % (ink[2] - ink[0], ink[3] - ink[1], ink[2], ink[3]), flush=True)
        return True
    except ImportError:
        print("no Pillow in this Python (nx2/make_icon.py needs it too): the tile keeps the launcher's own banner", flush=True)
        return False
    except Exception as e:      # (Pillow faults are many kinds: a hero that cannot be marked is no hero)
        print("the mark could not be drawn (%s: %s): the tile keeps the launcher's own banner"
              % (type(e).__name__, e), flush=True)
        return False


def hero(out, romfs, nup_path=None):
    """the folder's banner, picking the title from its .nup when it has one and from its movies
    otherwise; True when the folder ends with a whole hero"""
    tid = title_id(nup_path) if nup_path else None
    if tid is None:
        tid = recipe_in(romfs)
    return make(out, romfs, tid)


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: python -I nx2/game_hero.py <game folder>")
    out = sys.argv[1]
    sys.exit(0 if hero(out, os.path.join(out, "romfs")) else 1)


if __name__ == "__main__":
    main()
