# Files in a mod: the RomFS layers

This page is for mod authors. It says how Longshot serves the files of the mods that are on, and what happens when
several mods have the same file. [The mods reference](../dev/reference/mods.md) has the rest of the file contract: where mods live, the
list and its order, the size table and the code mods.

## Layers

The game's data is a read-only file system, the RomFS. Longshot serves it as layers:

- **Layer 0** is the game's own RomFS, extracted from your dump. A mod never ships it.
- **Each mod that is on is a layer above it**, in the order of the Insert menu's Mods tab (`mods.json`). The mod lowest
  in the list is the top layer.
- A path that no mod has is the game's own file.
- A path that several mods have is served **the last layer's copy** (the mod lowest in the list), whole. The Mods tab
  says how many of a mod's files are taken by a mod lower in the list.

A mod's files are the ones under its `romfs` folder, at the path they have there:

```
mods/
  01-brighter-ui/romfs/UI/Some/File.bntx.zs      replaces the game's UI/Some/File.bntx.zs
  02-other/romfs/UI/Some/File.bntx.zs            lower in the list: this one is served
```

The layers are built once at each start, before the game opens its first file. Stop the game before you add, remove or
edit a mod's files, then start it again.

With no mod on, nothing is indexed and nothing is written: every file is the game's own.

## The resource size table

The game sizes the memory it loads a file into from its entry in the resource size table
(`System/Resource/ResourceSizeTable.*.rsizetable.zs`). A file larger than the game's own needs a larger entry, and a file
the game does not have needs one of its own, or the game can wait at a loading screen for ever.

**Do not count on shipping a table.** Longshot computes the table from the final files at each start that needs it: the
game's entries, each served file's entry raised to fit its size, and each file inside a pack (`Pack/.../*.pack.zs`) the
same. A table a mod ships is still read: its entries are a floor (the larger entry wins), so an emulator mod made with
its own table keeps working. A table for another game version gives only the entries of its own mod's files.

The table is kept in `modcache/` with a record of the files it was made of, by their content: a start with the same mods
serves the table made before and does no work. Changing a file, the order or a switch makes it again.
