# The save editor: what a save has, and changing it

`scripts/longshot_save_editor.py` looks into your Ocarina of Time saves **outside the game** and changes them. It says,
slot by slot, what the slot has and what it is missing (by name and by area), and it makes the same kind of edits the
game's Debug tools do: set or clear a flag or a whole group, give an item, hearts or rupees, put Link at a named start place,
copy a slot. It is for finishing a save with nothing missing, for setting up a test, and for putting something right that went
wrong. It never runs the game.

It needs Python 3 and zstd (`python -m pip install zstandard`, or Python 3.14 or newer, which has it), and **your own game
folder**: the tool reads what the game has (its flag list, its items, its quests, where it places things, its names) from your
files, so it knows this game version and ships nothing of it. Keep the output private like your saves: the lists are made from
the game.

Saves are [where they always are](saves.md#where-longshot-keeps-them): the tool finds Longshot's, or takes `--save <folder>`
(a save folder, or one above it) and `--longshot <folder>` and `--profile <id>` as [the save script](../dev/reference/saves.md#the-script) does.

## Quick start

Close the game first. `GAME` is the folder you built the game in (the one that holds `romfs`), or the `romfs` folder itself;
`LONGSHOT_GAME` can name it once instead of `--game`.

```sh
python -I scripts/longshot_save_editor.py --game GAME report                  # every slot: what it has, what is missing
python -I scripts/longshot_save_editor.py --game GAME report 3 --missing      # slot 3: only what is not complete
python -I scripts/longshot_save_editor.py --game GAME report --json           # the same, for a program
python -I scripts/longshot_save_editor.py --game GAME give 3 hearts=10 rupees=500 hookshot
python -I scripts/longshot_save_editor.py --game GAME set 3 skulltulas/KakarikoVillage songs
python -I scripts/longshot_save_editor.py --game GAME start 3 KokiriForest/FrontDekuTree --age child
python -I scripts/longshot_save_editor.py --game GAME copy 3 4 --overwrite
```

(`--game`, `--save`, `--backup-dir`, `--dry-run` and `--force` go before or after the command's name.) A slot is `3`, `03` or
`slot_03`. `targets`, `items` and `places` list what `set`, `give` and `start` take.

## The report

One line for the slot (where Link is, hearts, rupees, the game's clock, when it was saved), then each category as
`have of total`. A category that is complete says so; one that is not lists the areas that are not complete, and every missing
entry with its **id** (the thing to give `set` or `clear`), what it is and where. `--missing` shows only those.

| Category | What is counted, and where the tool reads it |
|---|---|
| Equipment, Items, Masks, Upgrades, Songs, Quest items | the game's item table: every item the game lets Link keep, cut into groups by its kind; "have" is the game's own got-it flag. Counted items (bombs, arrows, seeds ...) have an amount, and a cap the bags, quivers and wallets Link has set |
| Hearts | the maximum life, against what the game can give: the hearts Link starts with, the heart containers it places and four heart pieces to a heart |
| Heart containers, Heart pieces | one entry for each the game marks on its map. A piece is told by a flag of its own, by the placed piece, or by the chest that holds it |
| Rupees | what Link carries against what his biggest wallet holds |
| Chests opened | every chest the game places: the game keeps a flag for each. The entry says what the chest holds and where |
| Gold Skulltulas | every one the game places (the child's and the adult's map share them, so each counts once) |
| Magic bean soils planted | every soil the game keeps a "bean planted" flag for (named by the soil's placement) |
| Big Poes defeated | every Big Poe the game places, by the flag its placement names |
| Gossip stones played to | every gossip stone whose "played the ocarina to it" flag the game lists: the flag names the stone's zone and number, the map does not, so a zone's stones are numbered as the game numbers them, not in the order they stand |
| Dungeon maps, compasses and boss keys; Small keys | the dungeons the game keeps a record for, and what each really has: a map, a compass or a boss key only where a chest drops one; the small keys found against the keys the dungeon places |
| Bosses beaten | the kill counter of each dungeon boss and of Ganondorf and Ganon (Koume and Kotake count as Twinrova) |
| Hall of Fallen Foes | the kill counter of every enemy the Hall has a statue and a counter for |
| Story, Side quests | the game's own quest list: done at its last step (`Complete`, or the last step the quest lists) |
| Mini-games | the quests the game gives no kind: they go back to the start each time, so they are listed but **never count toward 100%**, and `all` leaves them alone (name the category to set or clear them) |

A save is **100%** when every line is complete. The game itself has no percentage; this is the tool's, made from the lists
above, and it counts what the file can say. A real finished game can still lack entries (a chest that holds rupees may be closed
again by the game; Biggoron's Sword and the Giant's Knife exclude each other), so read what is missing before you chase it.

The files hold **no player name and no play time**: the Load screen shows a picture, the place, the date, hearts and rupees,
and the report shows the same, plus the world's clock (`day 3 10:59`), which is the game's time of day, not time played.

## Changing a save

Every change takes a **target**:

| Target | Means |
|---|---|
| `all` | everything in the report |
| `skulltulas` | a category (the names the report prints) |
| `skulltulas/KakarikoVillage` | one area of a category |
| `skulltulas/KakarikoVillage/2` | one entry (the id the report prints) |
| `Weapon_Sword_Master` | an item, by its name in the game's files or in its text |
| `flag:NAME` or `flag:NAME=VALUE` | one flag of the game's list by name (or `0x` and its hash); a Bool without a value; an enum value by name, a number as a number |

`set` makes the target done, owned or found; `clear` takes it away (a quest back to its first step, an item back to none, a
key out of the file). `give` is for amounts:

- `give 3 hookshot` an item (it matches the item's id or name in any case, and the plural); `give 3 bombs=20` a counted item:
  within the cap the bomb bags Link has set, and with no bag the tool says which to give first;
- `give 3 hearts=10` the maximum life (1 to what the game can give); `give 3 rupees=500` within his wallet, `rupees` alone fills it;
- `give 3 ForestTemple-keys=3` small keys in hand, up to the dungeon's.

A value that is not a number (`hearts=abc`), does not fit the flag (a 32-bit flag takes -2147483648 to 2147483647, a 64-bit one
its own range) or has the wrong shape (a vector is `x,y,z`, an array element `INDEX:VALUE`) is refused with the reason code
`bad_value` or `out_of_range`, and nothing is written.

`start 3 AREA/NAME` puts Link at one of the game's named start places (`places` lists them, with the area's age: give
`--age child` or `--age adult` for an area both ages have). The tool checks the place is inside the area and that the game has
the area's placement files, and says when the game will make Link the other age. The slot's picture on the Load screen stays
the old one; its place, hearts and rupees follow the edit.

`copy 3 4` copies a slot's files to another slot; it refuses to replace a slot that holds a save unless you say `--overwrite`.

**What an edit does not do.** It writes the flags the game's own lists name and nothing more, and the game does not check them
against each other. `set` on a boss writes the boss's kill counter, its heart container and its dungeon's boss key: it does not set what the boss
fight itself sets (its events, its door, its warp, the sage), so the boss may still be in its room. A quest set to its last step does not hand out what the quest
gives. Items are not equipped for you. A bigger bag, quiver or wallet keeps the smaller ones (as a real save has them), and the Load
card's songs, stones and medallions follow the edit.

**What follows an edit.** What the game itself writes when Link takes one of these is written with it, and said on a line of its
own (`and ...`, also in `--dry-run`): the **Gold Skulltula tokens** are the Gold Skulltulas killed; the **hearts** are the ones
Link starts with, one for each heart container and one for every four heart pieces, and the pouch keeps the pieces toward the
next (a heart won fills the hearts, as the game does); a **chest opened** gives the item it holds when it is an item Link keeps
and he has not got it (a chest closed again takes nothing away: he may have it from elsewhere). Only what the command changed is
followed: a count set by hand (`flag:...=N`, `give hearts=N`) stays as it is until a Gold Skulltula, a heart container or a
heart piece changes.
The edits write `progress.sav` and `caption.sav` of the slot only: `account.sav` (its "cleared once" mark and the rest) and `option.sav` are never changed. Songs and every other item are written to the file itself.
Edit what you mean to change and play on from a copy first.

## What keeps your save safe

Every command that changes a save:

1. **refuses to start while a game is running**: a running game writes its save again when it quits and would undo the edit
   (`--force` only when the check is wrong). It asks before it reads the slot, and again before it writes;
2. **refuses to write over a save that changed since it read it**: the edit is made from the bytes the command read (a copy's
   destination from what it held, or from holding nothing). Before the backup, and again after it, the files are compared with
   those bytes; a file that is different (a game saved and quit while the command worked, or another program wrote) stops the
   command with nothing written, and `--force` does not skip this: run the command again;
3. **copies the whole save folder first**, to `edit-<profile>-<date>-<time>` in the backup folder [the save script](../dev/reference/saves.md#the-script)
   uses (the [saves guide](saves.md#where-longshot-keeps-them) says where that is; `--backup-dir` changes it). To undo an edit, close the game and put the backup's
   files back;
4. writes each file **whole beside its place and swaps it in with a rename**, so a file is either the old one or the new one;
5. **reads every file back** and parses it again, and if that fails, or a later write fails, puts the files back and reads each
   of those back too. If a file cannot be put back (the disk is full, the file is locked) the command says which files are left
   changed and which backup holds them (`restore_failed`); it says the files were put back only when it has checked.

It also refuses a save of another game version (the flag list's revision is in the file) for any edit, a save folder that
holds a link, and a file that is damaged: one whose table points a string, a vector, a 64-bit number or an array outside the
data section (into the table or the keys, or past the end of the file), or two of them at the same bytes. Such a file is
refused when it is opened, so the report lists the slot as unreadable and no edit follows the offset. A command that finds
nothing to change writes nothing and makes no backup. `--dry-run` says what would change and writes nothing.

The save file's layout (what the tool reads and writes, from the table to the list of keys at the end) is in
[`scripts/oot_savefile.py`](../../scripts/oot_savefile.py)'s header.

## When something goes wrong

| What you see | What to do |
|---|---|
| `holds no game files` | `--game` is the folder with `romfs` in it, or the `romfs` folder (the one with `GameData`, `Banc` and `RSDB`) |
| `reading the game's files needs zstd` | `python -m pip install zstandard`, or use Python 3.14 or newer |
| `close Longshot first` | quit the game from its menu so it saves, then run again |
| `could NOT be put back` | the edit failed and so did undoing it: close the game, then copy the files the message names from the backup folder it names into the save folder |
| `was saved by another game version` | the save was written by a build with another flag list: edit it with that build's game folder |
| `no item called ...` / `... is N items` | `items` lists the names; give the id, or more of the name |
| `holds 0 to N now (no ... bag: give ... first)` | counted items need their bag, quiver or wallet: give it first |
| `is not a whole number` / `does not fit` / `is not a value ... takes` | the value was refused and nothing was written: give a number the flag can hold, in the shape above |
| the report's totals look wrong for your game | say which game version, without posting the save or the lists |

## What was tested

On Linux, with Python 3.12 and 3.14: `tests/test_longshot_save_editor.py` runs the format, the report and every command on a
made-up game and made-up saves (no game file is read): a file read and written unchanged is byte for byte what it was, every
command and its refusals, the backup, a running game, another version, a failed write put back. The report was also checked
against a real finished save: it says the same things the game's own data says about it (not published: it is a player's save).
One edited save was loaded in the game (see the pull request). **Not tested:** Windows, and a game version other than the one
the tool was written against.

## For programs: `--json`

Every command takes `--json` and then prints **one JSON object** on stdout and nothing on stderr; the text output without it is
unchanged. Every object has `"schema"` (now `1`: raised only when a key is removed or changes meaning, never for a key added),
`"command"` and `"ok"`.

| Command | Keys besides those three |
|---|---|
| `report` | `save`, `game_revision`, `slots` (as before: per slot `categories` with `have`, `of`, `areas`, `missing` ...; a slot that cannot be read is `{"slot", "unreadable": reason}`) |
| `set`, `clear`, `give`, `start` | `slot`, `dry_run`, `changed` (would change, with `dry_run`), `said` (the text lines), `changes` (data: `{"target", "entries", "changed"}` or `{"target", "before", "after"}` for a flag; `{"give", "value"}`; `{"start", "area", "position", "age"}`), `files` (what was or would be written, relative to the save folder), `backup` (the folder, or `null` when nothing was written), `read_back` (`{"complete", "missing_total"}`, or `null`) |
| `copy` | the same, with `from` and `to` |
| `items` | `items` (`id`, `label`, `category`, `counted`), `gives` (`hearts`, `rupees`), `small_keys` (`dungeon`, `of`: give `<dungeon>-keys=N`), `hearts` (`min`, `max`) |
| `places` | `places` (`area`, `name`, `default`, `spec` for `start`, `age`, `loadable`) |

A command that refuses exits 1 and prints `{"schema", "command", "ok": false, "error": {"code", "message"}}` (`error.games` for
`running`, `error.files` for `changed_meanwhile` (the files that are not what the command read), `error.backup` for `write_failed`
and `io_error`, whose files were put back; for `restore_failed`, `error.not_restored` lists the files, relative to the save
folder, that could not be put back and `error.backup` the backup that holds them). The code is for a program to switch on and is given where the tool refuses, never read from the words of the message, so a
rewording cannot change it: `running`, `nx2navi_pending`, `link`, `backup_inside_save`, `changed_meanwhile`, `write_failed`, `restore_failed`, `io_error`, `no_game`,
`no_zstd`, `no_language`, `unsupported_game_file`, `no_save`, `pick_profile`, `other_version`, `bad_slot`, `no_slot`,
`would_overwrite`, `same_slot`, `unknown_target`, `unknown_item`, `ambiguous_item`, `needs_bag`, `unknown_flag`,
`needs_value`, `out_of_range`, `bad_value`, `wrong_age`, `needs_age`, `not_loadable`, `unknown_place`, `damaged`,
`unsupported_save`; `error` is only the fallback for a refusal nobody thought of. A usage mistake (a missing
argument) is still argparse's own text.
