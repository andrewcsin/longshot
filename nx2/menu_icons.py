"""(longshot) The Insert menu's icons (the Debug tab's Progress page, gpu/vk/menu/progress.cpp): the game's own pictures of
its items, songs and map markers, from the player's RomFS, made smaller into one image the menu draws from.

    python -I nx2/menu_icons.py --romfs <dir> --out <game folder>/menu_icons.bin

Read: every item's icon the pause menu shows (UI/Tex/Icon/<pouch name>.bntx.zs, its one texture), and from the game's common
UI textures (UI/Layout2Archive/Common.*.bntx, nx2/prompt_assets.py TEXTURES) the songs' symbols (OcarinaMelodyIcon_00..12,
the pause menu's order: named here by the songs' pouch names, Item_Melody_*), a heart container, and the map's markers (a chest,
a boss, a door, the Great Fairy, the mini-games, the shops). Each is made CELL pixels square (its shape kept, centred) and
put in a grid. A BC4 texture (one channel) is a white shape, its value the alpha.

The file (little-endian): "LSIC", the version (1), the cell's size, the count, the image's width and height (u32 each); then
for each icon its name (64 bytes, NUL-padded) and its cell's x and y (u16 each); then the image, RGBA, 8 bits a channel,
straight alpha. Made from the player's game files: it stays in the game folder, as the prompts do, and is never committed.

Made again only when this file or the textures it reads changed (<out>.stamp). Needs Pillow and texture2ddecoder (as
nx2/prompt_assets.py); without them, or without the files, no icons: the page draws its lines without them.
"""
import argparse
import hashlib
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

CELL = 64
COLUMNS = 16
VERSION = 1

# the songs' symbols in the common textures (the pause menu's order), by the songs' pouch names
MELODIES = ["Item_Melody_ZeldaLullaby", "Item_Melody_EponaSong", "Item_Melody_SariaSong", "Item_Melody_SunSong",
            "Item_Melody_TimeSong", "Item_Melody_StormSong", "Item_Melody_Scarecrow", "Item_Melody_ForestMinuet",
            "Item_Melody_FireBolero", "Item_Melody_WaterSerenade", "Item_Melody_SpiritRequiem", "Item_Melody_ShadowNocturne",
            "Item_Melody_LightPrelude"]
# other common textures, by the name the page asks for
COMMON = {"Heart": "CollectHeartBase_00", "MapIconTreasure": "MapIconTreasure_00", "MapIconBoss": "MapIconBoss_01",
          "MapIconDoor": "MapIconDoor_01", "MapIconGreatFairy": "MapIconGreatFairy_00", "MapIconRunningRace": "MapIconRunningRace_00",
          "MapIconDiving": "MapIconMiniGameDiving_00", "MapIconFishing": "MapIconMiniGameFishing_00",
          "MapIconTarget": "MapIconMiniGameTarget_00", "MapIconEpona": "MapIconMiniGameEpona_00", "MapIconTraining": "MapIconTraining_00",
          "MapIconMaskShop": "MapIconShopMask_00", "MapIconGhostShop": "MapIconGhostShop_00", "MapIconSkullKid": "MapIconSkullKid_00"}
COMMON.update({m: "OcarinaMelodyIcon_%02d" % i for i, m in enumerate(MELODIES)})


def item_files(romfs):
    """the item icons' files, by name (a pouch icon's _PouchIcon variant left: the menu shows the item's own)"""
    folder = os.path.join(romfs, "UI", "Tex", "Icon")
    out = {}
    for f in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        if f.endswith(".bntx.zs") and not f[:-8].endswith("_PouchIcon"):
            out[f[:-8]] = os.path.join("UI", "Tex", "Icon", f)
    return out


def stamp(romfs, pa, items):
    """what the icons are made from: this file, the reader, and each texture file's size and time"""
    h = hashlib.sha256()
    for f in (__file__, pa.__file__):
        with open(f, "rb") as fh:
            h.update(fh.read())
    for rel in sorted(items.values()) + [pa.TEXTURES]:
        st = os.stat(os.path.join(romfs, rel))
        h.update(("%s %d %d\n" % (rel, st.st_size, st.st_mtime_ns)).encode())
    return h.hexdigest()


def cell(im):
    """an image made CELL square: its shape kept, centred, RGBA"""
    from PIL import Image
    if im.mode == "L":   # (BC4: a white shape, its value the alpha)
        white = Image.new("L", im.size, 255)
        im = Image.merge("RGBA", (white, white, white, im))
    im = im.convert("RGBA")
    box = im.getbbox()   # (the empty margin cut first, so a small icon in a large texture fills its cell)
    if box:
        im = im.crop(box)
    im.thumbnail((CELL, CELL), Image.LANCZOS)
    out = Image.new("RGBA", (CELL, CELL), (0, 0, 0, 0))
    out.paste(im, ((CELL - im.width) // 2, (CELL - im.height) // 2))
    return out


def make(romfs, path):
    import prompt_assets as pa
    from PIL import Image
    items = item_files(romfs)
    if not items or not os.path.isfile(os.path.join(romfs, pa.TEXTURES)):
        raise SystemExit("no item icons in %s" % romfs)
    key = stamp(romfs, pa, items)
    try:
        with open(path + ".stamp", encoding="utf-8") as f:
            if f.read().strip() == key and os.path.isfile(path):
                print("the menu's icons are the ones the last build made from the same files: not made again", flush=True)
                return
    except OSError:
        pass
    dictionary = pa.zs_dictionary(romfs)
    icons = []
    for name, rel in items.items():
        b = pa.read_zs(romfs, rel, dictionary)
        tex = pa.bntx_textures(b)
        if tex:
            icons.append((name, cell(pa.decode(b, next(iter(tex.values()))))))
    common = pa.read_zs(romfs, pa.TEXTURES, dictionary)
    tex = pa.bntx_textures(common)
    for name, texture in COMMON.items():
        if texture in tex:
            icons.append((name, cell(pa.decode(common, tex[texture]))))
    rows = (len(icons) + COLUMNS - 1) // COLUMNS
    atlas = Image.new("RGBA", (COLUMNS * CELL, rows * CELL), (0, 0, 0, 0))
    table = b""
    for i, (name, im) in enumerate(icons):
        x, y = i % COLUMNS * CELL, i // COLUMNS * CELL
        atlas.paste(im, (x, y))
        table += name.encode()[:63].ljust(64, b"\0") + struct.pack("<HH", x, y)
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(b"LSIC" + struct.pack("<5I", VERSION, CELL, len(icons), atlas.width, atlas.height))
        f.write(table)
        f.write(atlas.tobytes())
    os.replace(tmp, path)
    with open(path + ".stamp", "w", encoding="utf-8", newline="\n") as f:
        f.write(key + "\n")
    print("the menu's icons: %d from the game's textures, %dx%d" % (len(icons), atlas.width, atlas.height), flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--romfs", required=True)
    ap.add_argument("--out", required=True, help="the file to write (the game folder's menu_icons.bin)")
    a = ap.parse_args()
    make(a.romfs, a.out)


if __name__ == "__main__":
    main()
