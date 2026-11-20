# Mods

Longshot loads mods that replace or add the game's files: textures, models, texts, sounds and other data. Mods that
change the game's code with patch files work too, once you accept their warning and the game has been built again with them
([below](#mods-that-change-the-games-code)). This page covers installing mods, turning them off, their order and
checking that they loaded.

## Before you start

- **Back up your saves.** A mod can change what gets saved, and removing it later doesn't undo progress made with it.
  See [where Longshot keeps them](saves.md#where-longshot-keeps-them).
- **Stop the game.** Mods are found once, when the game starts: add, remove, rename or edit them with the game
  closed, then start it again.

## Install a mod

1. **Open the game folder.** In the launcher, select the version and choose **Open folder**. Each version has its
   own game folder, so each has its own mods.
2. **Make a `mods` folder** there, beside `bin`, if there isn't one yet.
3. **Put each mod in a folder of its own** inside `mods`, with the mod's `romfs` folder in it (and its `exefs` and
   `cheats` folders, when it has them):

   ```text
   mods/
     01-hd-textures/
       romfs/
         ...
     02-new-music/
       romfs/
         ...
   ```

   Most mods made for emulators already come in this layout: unpack them into `mods` as they are. Their deeper
   layouts work too, such as `mods/contents/<title id>/<name>/romfs`.
4. **Start the game.**

An update of the game keeps your `mods` folder. A mod made for an older version of the game files may need an update
of its own.

## Turn a mod off

Open Longshot's menu in the game (<kbd>F1</kbd>) and go to the **Mods** tab (it is there when you have mods). It
lists your mods, each On or Off: Left and Right switch the selected one. When the switch takes effect depends on the
mod, and the selected mod's help says which:

- **A script mod** (a mod with a script and nothing else: no files of the game's, no textures) switches **at once**,
  while you play. Off stops it within the frame: everything it shows goes, its camera and controller go back to the
  game, and what it made ends. On starts it again from the beginning, asking first for the permissions it lacks. Its
  storage and settings are kept either way. Its line in the tab says what it is doing: running, starting, waiting
  for your permission, not loaded (and why), or stopped.
- **Every other mod** (files, texture packs, a script mod that also brings files, and a mod one of those needs) says
  **"Takes effect when you restart"**: its files are put together when the game starts. A code mod whose code is new
  says **"Needs a rebuild"**: its files go in at the restart and its code at the next build
  ([below](#mods-that-change-the-games-code)).

For a switch that waits for a restart, **Restart now** appears under the mods (Enter restarts the game), and closing
the menu offers the restart too: its question lists each mod switched, with On or Off, and the order when it
changed. The menu's "Restart needed" line names one switched mod and counts more ("2 mods", or "2 mods (1 needs a build)" with a code
mod whose code waits for a build, [below](#mods-that-change-the-games-code)), and a mod switched since
the start has the gold mark a changed setting has. A script mod switched at once is never in that list.

**Mods that need another mod.** A script mod can need another one (a library). Turning the library off stops the
mods that need it too, so the tab asks first: its help names them, and Left again within five seconds turns them all
off. They stay On in the list and say "Not loaded: a mod it needs is off"; turning the library back on starts them
again by themselves. A mod turned on while a mod it needs is off says the same, and starts once that one is on.

**A mod stopped by its faults.** A script mod that keeps failing (three errors in a minute) is stopped for the
session, and its line says why. **Start <name> again**, under the mods, starts it afresh; if it fails again it stops
again. The log names what went wrong.

With the game closed you can also rename a mod's folder so that it starts with `_` or `-`, for example
`_02-new-music`. Everything inside it is then left out, and the mod is not on the tab. Remove the `_` to bring it
back. Delete the folder to remove the mod for good.

The tab's switches and order are kept in `mods.json`, beside your settings file (`longshot_options.ini`),
so an update of the game keeps them.

## When two mods change the same file

The one lower in the Mods tab's list wins. On the tab, Enter picks the selected mod up and Up and Down move it; the
new order applies at the next start (for script mods too). Until you move something, the list is in the order of the mods' paths inside
`mods`, ignoring case, so numbering the folders (`01-...`, `02-...`) still sets it: here `02-new-music` wins over
`01-hd-textures` for any file they both have. Files that only one mod has are used either way, and the tab says
how many of a mod's files a lower mod takes.

Many of the game's files are archives: one file that holds many (an actor's pack, the menus' layouts, a
language's texts). When two mods each change such an archive, Longshot serves one archive with each mod's changes
in it, so both mods work; only where both changed the same file inside it does the lower mod win. The tab says
how many of a mod's archives are served that way.

## Mods that make files bigger

The game sets aside a fixed amount of memory for each of its files, in a resource size table
(`System/Resource/ResourceSizeTable.Product.111.Nin_Ounce_NVN2.rsizetable.zs`). A mod with larger files, such as HD
textures, ships that table with its entries grown. Without it the game leaves the mod's file out, or a loading screen
waits forever.

You don't have to combine tables yourself. At each start Longshot makes one table from the game's and every enabled
mod's (the larger entry wins), and raises the entry of any mod file that is bigger than its entry says, so mods that
each make files bigger load together. The files inside an actor pack (`Pack/Actor/*.pack.zs`) have entries of their own too:
any of them that a mod's pack makes bigger, or adds, gets its entry raised the same way. The button prompts' sizes are in it too, so your controller's icons keep
working. The first start after you add large mods can take a few seconds longer while their files are measured.

## Check that a mod loaded

Open `longshot_log.txt` in the game folder's `logs` folder after a start:

| The log says | It means |
|---|---|
| `mods: 2 mods from ...` | The mods found, and the folder they came from |
| `mods: the list (the order and the switches) is ...` | Which `mods.json` this start read |
| `mods: 01-hd-textures: 154 RomFS files (...)` | That mod is on, with this many files |
| `mods: ... <- ...` | The game read that file from a mod |
| `mods: none in ...` | A `mods` folder with no mod in it: check that each mod has its `romfs` folder |
| `mods: ...: off (the Mods tab)` | A mod you switched off on the tab |
| `mods: ... is off (its name starts with _)` | A folder you turned off by its name |
| `mods: ... switched off (at once)`, `script runtime: ... turned off in the Mods tab` | A script mod you turned off while you played |
| `mods: ...: turned on in the Mods tab`, then `script runtime: started ...` | A script mod you turned on while you played |
| `mods: resource size table: ...` | The one size table made from your mods' tables |
| `mods: ...: ExeFS ...: built into the game` | That code patch is in this build of the game |
| `mods: ...: ExeFS ...: not in the game yet: ...` | That code patch waits for a build (below) |

No `mods:` lines at all means there is no `mods` folder in this version's game folder.

## Mods that change the game's code

Some mods have an `exefs` folder with patch files (`.ips`, `.pchtxt`): a new menu page, a gameplay change, a frame
rate patch. Longshot builds the game's code ahead of time, so such a patch is not read at a start. It goes in when
the game is built:

1. Put the mod in `mods` as any other. **It is off when the game finds it** (its files too), because of what such a
   mod can do: see the warning below.
2. On the Mods tab, turn it on. The tab shows its warning instead; **Enter accepts** it and turns the mod on, Esc
   leaves it off.
3. **Build the game again** into the same folder with Longshot Builder. The build reads your mods and their order,
   and builds the patches of the mods that are on, and that you accepted, into the game.
4. Start the game. The Mods tab says for each mod whether its patches are built into the game or still wait for a
   build.

**The warning, and why.** A patch to the game's code, or a code module (`exefs/subsdk*`), is not checked or limited by
Longshot in any way: once built in, it runs with everything the game can do. It can crash the game or damage a save,
and a mod from somewhere you don't trust could do worse. So Longshot asks before it builds a mod's code in: the
warning says what the mod has (how many patch files and code modules), and accepting it is your choice. Longshot
remembers what you accepted by the contents of the mod's code files: if they change (a new version of the mod, or
anything else), the mod is off again and the tab asks again. Mods without code are on when found, as always.

**From an earlier version of Longshot:** a code mod whose patches your last build already put into the game is taken
as accepted once, without asking, and the log says so: you were already running its code. A code mod that was on but
not built yet, or whose files changed since that build, asks first.

Until that build, none of the mod is used: not its code, and not its files or cheats either, for a mod with its files
and without its code (or the reverse) is a broken mod. The Mods tab says it waits for a build. The same holds for a code
mod whose files changed since the build. Once a build has taken a mod's patches in, switching the mod is as for any other: Off on the Mods tab and
a restart gives the game's own code back, On and a restart the mod's, with no build. That holds for a mod that was
off at the build too. The state your mods were in at the build runs a little faster than the others, so if you
switch a code mod for good, the next build (for any reason) is a good moment; it does not translate the game again
for it. Build again after adding or removing a mod with patches, or after changing its files; the tab says when a
mod waits for one. Mods without an `exefs` folder never need a build.

Some code mods are switched only by a build, and the tab says so in the mod's line ("switched only by a build"):
a mod with a code module (`exefs/subsdk*`), and, where three or more mods change one function of the game, the extra
ones. A mod with a patch that changes a place where Longshot itself hooks the game's code (widescreen, the field of view, the
upscalers' camera jitter) is left out whole, its files and cheats too: the tab names the place and the file, and
Longshot's own change stays. Off on the tab then leaves its code in the game until the
next build. And when two code mods write the same bytes (most often the free space after the game's code), the one
lower in the list wins; if you swap them, the game keeps the old winner and both mods say they wait for a build.

When you close the menu after switching mods, the restart question lists each one with On or Off. A code mod whose code
the restart does not switch is listed as "(On, its code needs a build)" or "(Off, its code needs a build)": turned on,
none of it is used until the next build; turned off, its files go at the restart and its code at the next build. A mod listed with only On or Off is switched whole by the restart. A
mod whose warning you have not accepted stays off and is not listed until you accept it.

A patch made for another version of the game is left out, and the tab says so.

**Unsafe mods.** A script mod that reads or writes the game's memory, reads its files, or hooks the game's code at places
of its own (a `sites.toml` in its folder) is marked **Unsafe** on the Mods tab: "full access to the running game, only
for mods you trust". One with its own hook sites asks for your acceptance like a patch, and goes in at the next build
("Rebuild for mods"); until then it waits, and on a game version where its sites are not found it says "not available
for your game version". [Unsafe mods](../modding/unsafe.md) says what each permission lets such a mod do.

**Cheats** in a mod's `cheats` folder (Atmosphere's text format) are listed under the mod on the Mods tab and
switched there, at once. Cheats that change the game's code are not supported and are listed as such.

## Script mods run in a sandbox

A mod with scripts (its `mod.json` names a `runtime`) asks for what it may do when you turn it on (the permissions). While
one is on, the game also confines itself at its start, on Linux and on Windows: it can read its own folder and write its
own folders (saves, caches, logs), and nothing else of yours, and it has no network of its own. What needs the network
or your desktop (Discord's status, sending a crash report, opening a link, a mod's granted servers) goes through a small
helper process beside the game. The log's `sandbox:` lines say what was done. A game with no script mod runs as before.

On Windows the game starts itself again for this, and the first start with a script mod takes a few seconds longer while
Windows notes which folders the game may use. If something stops working only while a script mod is on (a controller,
the overlay, the sound), start once with the environment variable `HOS_SANDBOX=0` to check, and report it with both logs.
Details: [the process sandbox](../dev/reference/sandbox.md).

## What doesn't work

- **Some code modules.** A mod whose `exefs` folder holds a `subsdk` file brings its own program code. Such a
  module is built into the game as a code patch is: accept the mod's warning on the Mods tab, then build the game
  again. One kind is left out, and the Mods tab says so with the reason (as does `exefs_patches.txt` in the game
  folder): a module that rewrites the game's code while it runs (many hook frameworks do), or one that needs
  something of the console Longshot does not have. A mod that replaces the game's own `main`, `sdk` or `rtld` cannot
  be loaded at all.
- **Installers.** Nothing downloads or unpacks mods for you: you put them in the `mods` folder, and the Mods tab
  switches and orders what is there.

Longshot rewords one of the game's texts for a PC (a hint that names the console's built-in microphone). A mod that
has its own copy of that text file wins over the rewording.

## For mod authors

The [file mod contract](../dev/reference/mods.md) covers discovery, the order, conflicting files, the size table,
disabling and what the loader does not provide, with an example checked without the game. Also:

- **Code patches** apply when their file's name (IPS) or its `@nsobid` line (pchtxt) is the game code's build id,
  `E0F3CCFAF50065AE4EA01EB5AEB13B1A45DA3348`. `exefs_patches.txt` in the game folder lists what the build applied.
  Bytes a patch writes into a word the game's loader relocates are left out, and that file says how many.
- **Cheats** run as Atmosphere runs them, every frame (opcodes 0 to A and C0 to C3), from
  `mods/<name>/cheats/E0F3CCFAF50065AE.txt`. `{Master}` codes are always on.
- **The size table** Longshot makes at each start is written to `modcache/rsizetable.zs` in the game folder.
- **Elsewhere:** `HOS_MODS=<folder>`, set in the game's environment (a shell, a script or a launcher), names the
  folder that holds the mods, not one mod's `romfs`. The game does not take `HOS_MODS` from `longshot_env.txt`, as it
  takes no switch there that names a folder or a file.
  `HOS_TEXTS=0` shows the game's own texts instead of the ones reworded for a PC.
