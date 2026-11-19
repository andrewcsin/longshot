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
