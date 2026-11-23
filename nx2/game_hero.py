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


def ffmpeg():
    """the decoder's program: LONGSHOT_FFMPEG first, else the one on PATH, else None"""
    p = os.environ.get("LONGSHOT_FFMPEG") or shutil.which("ffmpeg")
    return p if p and os.path.exists(p) else None


def hero_ok(b):
    """bytes that start as a PNG whose IHDR says the hero's exact size: this step's shape, and
    the one shape the launcher's grid slots carry"""
    return (b[:8] == b"\x89PNG\r\n\x1a\n" and len(b) > 24 and b[12:16] == b"IHDR"
            and struct.unpack(">II", b[16:24]) == (HERO_W, HERO_H))


def title_id(nup_path):
    """the id of the title nup.py would extract from the .nup, or None for anything unreadable"""
    try:
        n = _nup.Nup(nup_path)
        try:
            return _nup.pick_title(n, None)["id"]
        finally:
            n.f.close()
    except (OSError, ValueError, KeyError, IndexError, struct.error):
        return None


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
    then stands on the tile."""
    dst = os.path.join(out, HERO_FILE)
    try:            # (a whole one already there is kept first, rebuild and update alike: an
                    #  update whose dump lacks the movie keeps the banner the first build made)
        with open(dst, "rb") as f:
            if hero_ok(f.read(MAX_HERO_BYTES + 1)):
                return True
    except OSError:
        pass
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
        # (one frame, counted over the whole file as the game counts its frames, then its band
        #  cut. Never written in place: a fault leaves the old hero whole and this part, removed
        #  below, never becomes the hero)
        got = subprocess.run(
            [ff, "-loglevel", "error", "-i", src,
             "-vf", "select=eq(n\\,%d),crop=%d:%d:0:%d" % (frame, HERO_W, HERO_H, top),
             "-fps_mode", "passthrough", "-frames:v", "1", "-compression_level", "9",
             "-update", "1", part],
            capture_output=True, timeout=600)
        if got.returncode != 0 or not os.path.isfile(part):
            why = got.stderr.decode("utf-8", "replace").strip() or ("ffmpeg exit %d" % got.returncode)
            print("the hero's movie would not decode (%s): the tile keeps the launcher's own banner" % why, flush=True)
        else:
            with open(part, "rb") as f:
                b = f.read(MAX_HERO_BYTES + 1)
            if not hero_ok(b):
                print("the hero's still came out the wrong shape or size: the tile keeps the launcher's own banner", flush=True)
            else:
                os.replace(part, dst)
                print("the game's banner: %s, from %s's frame %d" % (HERO_FILE, movie, frame), flush=True)
                return True
    except (OSError, subprocess.TimeoutExpired) as e:
        print("the hero's still was not made (%s): the tile keeps the launcher's own banner" % e, flush=True)
    finally:
        try:
            os.remove(part)
        except OSError:
            pass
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
