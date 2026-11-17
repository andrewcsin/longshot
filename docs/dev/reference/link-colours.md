# Link's colours: the tunic

Pick the colour of Link's tunic (the Kokiri tunic and cap, child and adult) in the Insert menu: Gameplay, **Link's colours**
([the page](../../user/link-colours.md)). The choice is saved in `longshot_options.ini` as `link_tunic` and applies while the game
runs. This page is for people who work on it; it says how it works, what it needs from the build, and how to read what it logs.

## How it works

The game keeps one texture for each name, and Link's tunic textures are plain compressed textures (BC1, BC3 and ASTC) that the
game copies into its memory as they are. The renderer recolours them when it uploads them:

1. **The recipe table.** The builder reads the player's own game files and writes `look/recipes.txt` in the game folder: one line
   for each texture of Link's tunic, with the hash (XXH64) of its image, its size, its format and which end colours of its
   blocks belong to the tunic (the format is in `gpu/vk/link_look_recipes.h`). It is made on the player's PC and never shared:
   the repository holds no hash and no byte of the game.
2. **Finding a texture.** `vk_texture.cpp` asks `link_look::wanted` for every texture it uploads (a table entry of that shape and
   size); only then are the texels hashed. A hash that is in the table names the texture. The whole lookup costs under 2 ms in a
   whole game (measured in the spike, 102 to 119 textures hashed).
3. **The recolour.** With a colour chosen, a copy of the texture's bytes is recoloured and laid over the game's bytes for that one
   upload (`guest_bytes`), and the texture takes the CPU route: no GPU unswizzle, no all-zero clear (they read the game's memory as
   it is). The game's memory is never written, so "the game's own colour" is simply the next upload without the copy. The
   recolour is [daurosk's](https://github.com/daurosk/oot-remake-multiplayer) block code (`gpu/vk/coop_look_paint.{h,cpp}`,
   GPL-3.0-or-later, taken as it is): it changes the two end colours of every block of the tunic's tones and keeps each block's
   weights, so the weave and the shading stay. The copy of a texture is kept for the choice it was made for, so a scene entered
   again does not paint again.
4. **A change while the game runs.** `link_look::set_tunic` counts up a generation; a texture made under an older one is
   uploaded whole again from the game's bytes the next time a draw uses it (`look_remake` in `vk_texture.cpp`), so there is no
   frame in the old colour after the next present.
5. **No copies are listed for reuse.** The decoded-ASTC reuse (`astc_reuse.h`) copies the image of a finalized texture to a new
   one with the same blocks; a texture of the table never takes part, since its colour is its own.

## What the builder makes

`nx2/link_look_assets.py` (called from `make_game.py`): the recipe table, and a private copy of every model that shares Link's
tile texture without being Link's (so that it stays in the game's colours): a model file and a texture file with the same
texels except one marked byte, in `mods/00-longshot-link-look/romfs`, with the resource size table entry the new file name needs
(merged into a later mod's table by the host as the button prompts' entries are). Link's own models, his tunic items and the
cutscene hat are not copied: they follow his colour. A game folder from before this feature has no table: nothing changes and the
page says "not found in this game".

## The log

`longshot_log.txt` says what happened, once each (`vk: Link's colours: ...`):

| Line | Means |
|---|---|
| `no recipe table (...)` | no `look/recipes.txt`: the game's own colours; the page says so |
| `N recipes from ...` | the table was read; N textures of the tunic are known |
| `<name> at 0x... (whole upload; NVN, ASTC, kept as BC, image VkFormat): #rrggbb, recoloured` | a texture was found and recoloured (the first three of each) |
| `... found, the game's own colour` | found, and no colour chosen: only marked, so a later choice can make it again |
| `a line that does not read skipped: ...` | a damaged line of the table |

`HOS_LINK_TUNIC=RRGGBB` sets the colour for one run over the options file (`off` or empty: the game's own).

## Limits

- A mod that replaces Link's textures or models makes the table match nothing (or fewer textures): the page says "not found".
- A texture the table does not name is never touched. Only the Kokiri tunic, child and adult, is a part in this version.
- The recolour changes block end colours, so a tone the tunic's textures share with another part of the same texture moves with
  it; the cap's embroidery loses some of its second hue (the spike's pictures).

## Credit and licence

`gpu/vk/coop_look_paint.{h,cpp}` and `tests/test_link_look_paint.cpp` are from daurosk's oot-remake-multiplayer
(https://github.com/daurosk/oot-remake-multiplayer, commit `39b98de2`, GPL-3.0-or-later as marked in each file). The idea of laying a
recoloured copy over the game's bytes for one upload is the one of his patch 0020; the table, the choice, the live change and the
page are written for Longshot.
