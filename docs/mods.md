# RomFS mods: the existing file contract

This is the file-replacement path Longshot already implements, the first tier proposed in
[issue 42](https://git.magicbean.dev/MagicBeanDev/Longshot/issues/42). It is not a new manifest format or a promise of
chest tables, item/check events, native modules or Archipelago support. The example below uses invented text files,
not a dump, a seed or a playable mod.

## What a file mod contains

A mod is a folder with a `romfs` subfolder. Paths below it replace or add to the game's RomFS; the game still has to
understand their contents. There is no file-extension allowlist or format validator. A file mod does not supply host
code or callbacks. An `exefs` folder's patches (`.ips`, IPS32, `.pchtxt`) are not applied by this loader: Longshot
compiles the game's instructions ahead of time, so they are applied when the game is built and only reported at a
start (the [README's Mods section](../README.md#mods)); any other file in `exefs` is ignored. A `cheats` folder holds
Atmosphere cheats, listed on the Mods tab. Scripts, native libraries and a manifest beside `romfs` are not executed or
read as a mod interface. This is not a security sandbox or a guarantee that a mod cannot damage a save.

Generate game-derived files from the player's own supported dump and keep them local. A recipe or an authored
example can be shared; generated game files cannot. Use separate copied saves when trying a real mod. Removing a
mod does not undo progress already saved with it, and this loader does not create per-mod or per-seed save profiles.

## Discovery, ordering and disabling

`host/mods.c` implements these rules in `hos_mods_init`, `find_mods`, `mod_cmp`, `read_state` and `index_romfs`:

- The default root is `mods` beside the game executable. `HOS_MODS` selects another root; it points at the folder
  **containing mods**, not a mod's `romfs` folder. Nothing is downloaded or unpacked.
- A directory with `romfs`, `exefs` or `cheats`, from one to four levels below that root, is a mod. For example,
  `mods/contents/<title id>/<name>/romfs` works. Discovery stops below a directory recognized as a mod. A `romfs`
  folder directly in the root is not itself the usual `<name>/romfs` layout.
- During discovery a directory starting with `.`, `-` or `_` is skipped, including all mods below it. Rename
  `02-example` to `_02-example` while the game is stopped to disable it. These prefixes do not disable files or
  folders *inside* an already discovered `romfs` tree.
- Mods are sorted by their **whole path relative to the root**, ignoring case, not just by their last folder name.
  The last mod supplying a path wins. Use distinct numbered names at the same level (`01-...`, `02-...`) when you
  need an obvious order. Avoid names that differ only by case: their order is not defined.
- That is the order out of the box. The Insert menu's Mods tab can move a mod in the list and switch it off; it keeps
  both in `mods.json` (below). At a start the mods that file names come first, in its order and with its switches,
  and the others follow by path, on. The mod lower in the list still wins. Without that file nothing changes from the
  rule above.
- RomFS lookup normalizes slashes and case. Do not ship two file paths that differ only by case; which is indexed
  last within one mod is not defined. Use the game's exact spelling for portable files and directory listings.
- Directory links inside a mod's RomFS, including a linked `romfs` root, are not followed. File links are supported;
  they are not a containment boundary. Keep paths short and the tree shallow: the loader has fixed path buffers and
  stops descending beyond 32 RomFS directory levels. These limits are not a package-validation service.
- Discovery and indexing happen once at startup. Stop the game before adding, removing, renaming or editing a mod,
  then restart; there is no hot-reload contract.

One exception to "the last mod supplying a path wins": a path several enabled mods supply that is a SARC archive of
the game's in a `.zs` file (an actor pack, a layout archive, a text archive). `merge_archives` serves one archive made
of the mods' copies (`restbl_sarc_merge`), from `modcache/archives` beside the executable: each member from the mod
whose copy differs from the game's for it, the last such mod where several do (named in the log and counted on the
Mods tab), members a mod adds included, and a member of the game's left out only when the last mod leaves it out. A
member that is itself an archive is taken whole. When a copy, or the game's own, cannot be read as such an archive,
the last mod's whole file is served as before and the log names the copy. The archive is made again when a copy, the
order or the game's file changes; mod files are only read. `tests/test_mods_archives.py` checks this on made-up
archives. Files that are not archives (a `.byml` table, a `.bntx` texture file) are not merged. The same fallback holds
when the one archive would be larger than the copies together or than 256 MiB. Every copy is compared with THIS game
version's archive: a mod's copy made from another version's archive counts each member that version differs in as that
mod's change, as it does when the mod is used alone. The merged archive is a few percent larger than the copies
(padding: each member keeps the alignment its own archive gave it) and is kept uncompressed.

`hos_mods_romfs` selects the winning file; `host/nn_fs.c` uses it for read-only mounts and adds mod-only directory
entries through `hos_mods_dir_extras`. A missing replacement falls back to the game's file. A directory cannot be
opened as a replacement file. The testing-only `HOS_FS_OVERLAY` can override this selection; leave it unset when
checking a mod's order.

## The list: `mods.json`

One file says which mods are on and in which order. The Mods tab writes it, a launcher may write it, and the game and
the build (`nx2/exefs_patches.py`, for the mods' ExeFS patches) read it by the same rules:

```json
{ "mods": [ { "id": "local/02-override", "enabled": true },
            { "id": "local/01-example", "enabled": false } ],
  "cheats": { "cheat_0badf00d": true } }
```

- **Where:** beside the player's settings file, `longshot_options.ini` (`host/options_path.c`): the user folder the
  game is started with (`--user`, which the launcher passes), else the game folder; with `HOS_OPTIONS_FILE`, beside
  that file. `host/mods.c` `state_file`. When the user folder has no list and the game folder has one (the game was
  started by itself before), the game copies it there once and says so in the log, as it does the settings; the game
  folder's copy is left, and is the list whenever the game is started by itself.
- **The build** is given the game folder only. Tell it the user folder (`make_game.py --user <folder>`: a launcher
  should). Without that it reads where the game last read its list, which the game notes in `modcache/mods_json.txt`
  whenever that is not the game folder; the build follows the note only when it holds a whole path to a file that is
  there, and its log says which list it read and why (`exefs_patches.list_file`).
- **`mods`:** the array's order is the list's order, and a mod lower in it wins a file two mods have. An entry's `id`
  is `local/` and the mod's path under the mods folder, with `/` between folders (`local/contents/demo-title/00-nested`),
  until mods have manifests. It is the folders' names exactly as the disk has them: ids are compared byte for byte, on
  Windows too, so `local/A` does not name a folder `a`. `enabled` is `true` or `false`; without it the mod is on. A
  mod in the mods folder that no entry names is on and comes after the named ones, by path, and gets an entry at the
  Mods tab's next change. An entry whose mod is not there stays in the file, in its place. An id twice: its first
  entry is the mod's.
- **`cheats`:** a cheat's key and `true` or `false`.
- **What the game does not know is kept** when it writes the file: other keys beside `mods` and `cheats`, other keys
  in an entry (they move with their mod), values as they are written.
- **The game writes only what the Mods tab changed in this run**, onto the file as it is at that moment: a switch the
  tab changed is the tab's and every other switch stays the file's; the order is the tab's when the tab moved a mod,
  else the file's. So a launcher's change while the game runs stays; a mod both changed takes the tab's, and a move
  on the tab takes the whole order. The file is replaced whole (a new file moved over it). When it cannot be written
  (another program has it open), the game tries again for a moment, then keeps the change, says so in the mod's note
  on the tab, and writes it with the next change.
- **Strict:** the file is one JSON object in UTF-8 (a byte order mark is allowed). `mods` is an array of objects, each
  with one `id` that is a string; `cheats` is an object; neither is there twice; the file is under 1 MB. A file that
  breaks a rule is not a list: nothing of it is used, every mod is on in the order out of the box, the log says why,
  the mods' notes on the tab say so, and the file is left as it is. The Mods tab's next change keeps it as
  `mods.json.bad` and writes a new list.
- **Before `mods.json`:** `longshot_mods.txt` in the game folder (lines `on <name>`, `off <name>`,
  `cheat <key> on`). When there is no `mods.json`, the game reads it once, writes `mods.json` from it, renames it
  `longshot_mods.txt.imported` and says so in the log; nothing reads the renamed file. The build reads the old file
  too until then, and writes and renames nothing.

`host/mods_list.c` is the reader and writer. `tests/test_mods_list.py` runs it and the build's reader over the same
files, on Windows and Linux, without the game.

## Resource sizes and prompts

A replacement that needs more memory must also have a suitable resource size table, or the game may reject it or
wait at a loading screen. With the game's own table at hand the loader makes one table at each start: the game's, with
the table of every mod that is on merged in (the larger entry wins) and the entry of every file a mod serves raised
to fit, written to `modcache/rsizetable.zs` beside the executable. The files inside a pack a mod serves have entries of
their own and are raised the same way (`restbl_pack_raise`); `tests/test_mods_packs.py` checks that on made-up packs.
When that table cannot be made, **one** mod's
table is used as before, the last one's in the same order.

`host/prompts.c` merges the button prompts' entries into the table that is served, taking the larger size for each entry.
It uses the table name belonging to the game's own RomFS, not a different version's table in a mod. If the table
cannot be merged, it is used unchanged with the game's icons. The [README's Mods section](../README.md#mods) gives
the file and size details. `tests/test_mods_size_table.py` exercises this with made-up tables, including both open
orders, two versions and malformed tables. A successful fixture does not certify a real mod's assets or progression.

## An example exercised without the game

The JSON block is a readable recipe: each key is a relative file path and each value is its UTF-8 contents. It is
**test input, not a manifest understood by Longshot**. `tests/test_mods_size_table.py` copies these exact authored
files into a temporary folder, runs the real `host/mods.c` and `host/prompts.c` through the existing Linux filesystem
fixture, and reads the selected files. The fixture never starts the game or touches a player's folders.

<!-- romfs-example -->
```json
{
  "mods/01-example/romfs/Example/message.txt": "first mod\n",
  "mods/01-example/romfs/Example/only-first.txt": "kept from the first mod\n",
  "mods/02-override/romfs/Example/message.txt": "second mod\n",
  "mods/_disabled/romfs/Example/off.txt": "not enabled\n",
  "mods/contents/demo-title/00-nested/romfs/Example/nested.txt": "nested mod\n",
  "mods/contents/demo-title/00-nested/romfs/Example/message.txt": "nested mod wins by its full path\n",
  "mods/03-code-only/exefs/ignored.txt": "not a real patch; not loaded\n"
}
```
<!-- /romfs-example -->

`demo-title` and every `Example/...` path are invented. Installing these files in a real game does not demonstrate
randomized rewards or visible changes: the game does not request them.

Run from a source checkout on Linux with a C compiler:

```sh
python -I -B tests/test_mods_size_table.py
```

The example has these independently checked results:

| Operation | Expected result |
|---|---|
| Open `Example/message.txt` | The nested mod wins: `contents/demo-title/00-nested` sorts after `02-override`, despite `00-nested` |
| Open `Example/only-first.txt` | The first mod's non-conflicting file remains |
| Open `Example/nested.txt` | A nested mod is discovered |
| Open `Example/off.txt` or `ignored.txt` | No replacement: disabled mods are not loaded, and a file in `exefs` is never a RomFS file |
| Open `example\\MESSAGE.TXT` | The same winner after slash/case normalization |
| Open `Example` or `Example/missing.txt` | No replacement file |
| Use the same files beside a fake game executable, with `HOS_MODS` unset | The same results from the default `mods` root |
| Disable `contents` and start a fresh fixture | `second mod` wins; the nested mod is absent |
| Also disable `02-override` and start a fresh fixture | `first mod` wins |
| Also disable `01-example` and start a fresh fixture | No replacement; the original game file would be used |

A final negative case points `HOS_MODS` at a single mod instead of the collection and checks that it does not load
that mod. The existing size-table checks still run afterwards. On Windows and macOS this driver's filesystem
fixture is explicitly skipped; its table-merge checks are separate. Native Windows filesystem behavior and a real
Clawshot seed with controller prompts still need their own tests.

## What this does not decide

There is no compatibility/version field, dependency solver, catalog, per-seed profile, chest-table format,
item/check service or loadable native-module ABI in this contract. Those are separate decisions in issue 42. In
particular a checked location must not be treated as a successful local item grant. Co-op's internal session hooks
are not a mod-loading interface. Documenting the working file route does not choose core-first versus module-first
co-op, and does not require either of the unmerged text-field or co-op changes.
