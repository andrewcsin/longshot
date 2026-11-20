# The text form of a save

A save as one JSON file (`*.ootsave.json`): every flag of its slots, with nothing of the game in it. It is for moving a save
between Longshot, Hookshot, ReLink, NX2navi and the emulators, which keep the game's own files in different places, and for
handing a save to a person you choose without handing over the game's own files. It is still a save: where it may be posted
(an issue, a pull request, a chat) is what [CONTRIBUTING.md's rule](../../CONTRIBUTING.md#the-rule-with-no-exceptions) says about
saves, and this page does not change that rule. The commands
are in [`scripts/longshot_saves.py`](../../scripts/longshot_saves.py); the reader and writer are
[`scripts/oot_save_text.py`](../../scripts/oot_save_text.py), on the editor's
[`oot_savefile.py`](../../scripts/oot_savefile.py). Python 3 and nothing else: no game files are read.

The game's own files are described in [Saves: the files, the script and the emulators](../dev/reference/saves.md#the-files). This page
is the text form, version 1.

## Use

```sh
python -I scripts/longshot_saves.py to-text --out my-save.ootsave.json              # Longshot's save, every slot
python -I scripts/longshot_saves.py to-text hookshot --slot 3 --out slot3.ootsave.json
python -I scripts/longshot_saves.py to-text relink --settings --keep-date --out all.ootsave.json
python -I scripts/longshot_saves.py check-text slot3.ootsave.json                    # what is in it, and that it can be used
python -I scripts/longshot_saves.py from-text slot3.ootsave.json                     # into Longshot (slot_03 replaced, the rest kept)
python -I scripts/longshot_saves.py from-text slot3.ootsave.json relink --dry-run    # say what would happen, change nothing
python -I scripts/longshot_saves.py from-text slot3.ootsave.json --to ~/new-folder   # the files, made in a new or empty folder
python -I scripts/longshot_saves.py to-text --from-zip NX2navi-save-2026-11-12_10-00-00.zip --out theirs.ootsave.json
python -I scripts/longshot_saves.py from-text slot3.ootsave.json --to-zip for-nx2navi.zip
```

`NAME` is any program [`import` and `export` take](../dev/reference/saves.md#the-script): `longshot` (the default), `hookshot`,
`relink`, `nx2navi` or an emulator; `--from DIR` and `--to DIR` name any folder instead, as there. `from-text` has the
guards every copy has: it refuses while a game runs and while NX2navi has a save waiting, backs up what it replaces
(`from-text-<name>-<date>-<time>`, in [the save script's backup folder](../dev/reference/saves.md#the-script)), writes beside the target and swaps in, and `--dry-run` changes nothing.

| Option | What it does |
|---|---|
| `--slot N` | only slot N (`3`, `03` or `slot_03`), as often as needed |
| `to-text --out FILE` | where the text goes; `--overwrite` replaces a file that is there |
| `to-text --settings` | add `account.sav` and `option.sav` (the game's settings), off unless asked |
| `to-text --keep-date` | keep the date each slot was saved; without it the date is the scrubber's, 2026-01-01 00:00:00 |
| `to-text --names FILE`, `--no-names` | flag names to try, one a line (each is kept only when its hash is in the save), or none at all |
| `to-text --source-project`, `--source-version` | what made the save, for the file's provenance (the name given is the default) |
| `to-text --from-zip ZIP`, `from-text --to-zip ZIP` | NX2navi's share zip ([below](#nx2navis-share-zip)) instead of a save folder |
| `from-text --replace-all` | replace every slot of the target, not only the slots the file has |
| `from-text --keep-settings` | leave the target's `option.sav` alone |
| `from-text --other-version`, `check-text --other-version` | accept a game version this tool does not know (below) |

## What is in it, and what is not

The text holds what the game wrote into the player's own save files, as numbers and identifiers: each flag by the hash
of its name and its value, the key run of the placed objects the player has taken (chests, Gold Skulltulas, heart pieces),
and each slot's Load-screen fields (hearts, rupees, place, the saved date). It is made with the same care as the
[scrubber](../dev/reference/saves.md#saves-in-the-repository), and a little more:

| | The scrubber (`scrub`) | The text form |
|---|---|---|
| The Load-screen picture (the game's rendering of the screen) | made mid-grey | **not kept**; a mid-grey one of the same size is made when files are made from the text |
| The date the slot was saved | set to 2026-01-01 00:00:00 | the same, unless `--keep-date` |
| `account.sav` and `option.sav` | never shipped | left out unless `--settings` |
| File times, the folder, the profile or user id | file times reset | **never in the text**: no path, no id, no time |
| A player's name | none exists in these saves | none exists |
| Play time | none exists in these saves | none exists: the plain fields have the world's clock instead |
| What is kept | `progress.sav` as it is | every flag, as numbers and the identifiers the game wrote in the save |

The identifiers are the strings the game keeps in a save (the name of the area Link is in, of items he holds): short
names the save itself carries, not text read from the game's files. **Nothing is read from the game's files**: the tool
needs no game folder, and the text holds no flag list, no table and no name the game does not keep in the save. Flag
names are the one thing that comes from the game's data (a name is the preimage of the flag's hash, found by hashing
guesses against the player's own copy): the text carries only the names this tool reads itself (`PlayerStatus.CurrentRupee`
and about a dozen more, which are in Longshot's source already) and the names you give it with
`--names`, and `--no-names` leaves them all out. **The hashes are what count**: a reader never needs a name.

A text file is still a save. Keep it where you keep your saves, and read
[the rule](../../CONTRIBUTING.md#the-rule-with-no-exceptions) before attaching one anywhere: it does not make a save fit for the
repository (only `scrub` does, for a Test Farm save).

## The format, version 1

```json
{
 "format": "oot-save-text",
 "version": 1,
 "game": {"title_id": "0400486024DEC000", "flag_list_revision": 2982123, "version": "1.1.1", "build": "e0f3ccfa"},
 "provenance": {"source_project": "hookshot", "source_project_version": null,
                "converter": "longshot_saves.py", "converter_version": "1",
                "left_out": {"picture": true, "date": true, "settings": true, "names": false}},
 "names": {"a77921d7": "PlayerStatus.CurrentRupee"},
 "slots": [
  {"slot": 3,
   "summary": {"place": {"scene": "KokiriForest", "map": "KokiriForest/KokiriForest_Child"}, "area": "KokiriForest",
               "age": "child", "hearts": {"max": 3.0, "current": 3.0}, "rupees": 12, "position": [1.5, 142.25, -24.5],
               "world_clock": {"day": 1, "time": "07:30"}, "cleared": false, "saved": "2026-01-01 00:00:00"},
   "progress": {"tail": "a3db7114", "flags": {"Bool": [["9dc9d979", false], ["32eeccea", true]], "Int": [["a77921d7", 12]]},
                "keys": ["0000000000000005", "0123456789abcdef"]},
   "caption": {"tail": "26f3523b", "flags": {"Binary": [["70d7c5cb", {"picture": {"width": 543, "height": 306}}]]}}}
 ]
}
```

- **`format`, `version`**: always `oot-save-text` and a whole number. A reader refuses a version above the one it knows;
  members it does not know are ignored, so version 1 can grow.
- **`game`**: the title id and the `flag_list_revision`, the number at byte 4 of every save file (the version of the game's
  flag list the save was written with). `version` and `build` are there when the tool knows that revision.
- **`provenance`**: what made the save (`source_project`: `longshot`, `hookshot`, `relink`, `nx2navi`, an emulator's name or
  `null`) and what turned it into text. `left_out` says what was left out on purpose (`false` for `settings`, `date` and
  `names` when they were asked for).
- **`names`**: optional, hash to name. Advisory: a name is right when its hash is the flag's, and `check-text` says when it is not.
- **`slots`**: one object per slot, numbered from 0 (`slot_00`). `progress` and `caption` are the text forms of the slot's
  `progress.sav` and `caption.sav`; `summary` is informational (below).
- **`account`, `options`**: optional, the same kind of object for `account.sav` and `option.sav`.

### A file

A save file is a table of flags in the game's 32 type groups, then a data section for the values that do not fit a word,
then, in `progress.sav`, the sorted keys of the placed objects the player took (the layout is in
[`oot_savefile.py`](../../scripts/oot_savefile.py)'s header). The text keeps the table's order and each flag's value:

| Member | Meaning |
|---|---|
| `tail` | the file's own type hash, 8 hexadecimal digits: `a3db7114` for `progress.sav`, `26f3523b` caption, `be9f04bd` account, `a60ba395` options. Checked: a file of another kind is refused |
| `header_extra` | only when the 28 bytes after the header's third word are not all zero: them, in hexadecimal |
| `flags` | type name to a list of `[hash, value]`, in the file's order. A hash is 8 hexadecimal digits (a reader accepts either case) and is in a file once |
| `keys` | `progress.sav` only: the 64-bit keys, 16 hexadecimal digits each, sorted. A reader sorts them: only the set counts |

Values, by type of flag:

| Type | In JSON |
|---|---|
| `Bool` | `true` or `false` (a word other than 0 and 1 stays a number) |
| `Int`, `UInt` | a whole number (32 bits, signed or not) |
| `Float` | the shortest number that is the same 32-bit float; `{"f32": "7fc00000"}` for NaN and infinities |
| `Enum` | the value's hash, 8 hexadecimal digits (a name is its preimage: `names` may give it) |
| `Int64`, `UInt64` | **text** (`"-5"`): a JSON number keeps only 53 bits in many readers |
| `Vector3` | three floats |
| `String32`, `String64` | text. A string with old bytes the game left after its end is `{"string": "...", "residue": "hex"}` |
| `BoolArray`, `IntArray`, `UIntArray`, `FloatArray`, `EnumArray`, `Int64Array`, `UInt64Array`, `String64Array`, `WString16Array` | a list of the type's values |
| `Binary` | `{"base64": "..."}`; in a caption, the game's picture is `{"picture": {"width": 543, "height": 306}}` and not kept |
| `BinaryArray` | a list of `{"base64": "..."}` |
| `Group09` and the other groups no file has had an entry in | `{"raw": "hex"}`: the bytes as they are |

Any other value that is not laid out exactly as the type is written (a string with no end, bytes that would not come back the
same) is kept as `{"raw": "hex"}` too, so a file this tool does not fully understand still comes back byte for byte. Nothing
is guessed: a value that is neither is refused.

### The summary

`summary` is what a person wants to see without the game: `place` (the Load screen's scene and map), `area`, `age`, `hearts`
(`max` and `current`, in hearts), `rupees`, `position`, `world_clock` (the world's day and time of day: **not** time played, no
save holds that), `cleared`, `saved`. A field the flags do not have is left out, and so is one they hold only as raw bytes (a
string the game left with no end is not text: it stays in the flags as `{"raw": "hex"}`, and the summary has nothing for it).
It is read **from the flags** when the text is made and **never trusted** when it is used: `check-text` says when it disagrees
with the flags, and the flags are what is written.

## Round trips

| | native → text → native |
|---|---|
| `progress.sav`, `account.sav`, `option.sav` | **byte for byte**, every file read so far (below). The key run is written sorted, as the game writes it (a file whose keys are not sorted is refused as not the game's) |
| `caption.sav` | the same file **except the picture**, which is the scrubber's mid-grey JPEG of the same size (the JPEG's length in its header follows), and **the date**, which is 2026-01-01 00:00:00 unless `--keep-date` |
| the files' times, the folder, the user or profile id | made new: the target's own |

`from-text` makes the files in the target's own layout ([where each program keeps them](saves.md#where-longshot-keeps-them)):
Longshot, Hookshot and ReLink `save/<user id>/` (the same id), an emulator's `<profile id>`, NX2navi's `profile/save/<account>`.
It replaces the slots the text has and keeps the target's others (`--replace-all` replaces all); the target's settings stay
unless the text has them (`to-text --settings`). A target with no save yet gets one made for Longshot, Hookshot and ReLink
(on Windows when their game folder is there); for the others start the game once and save, as for `import` and `export`.

## NX2navi's share zip

NX2navi's players send each other one zip (`NX2navi-save-<date>_<time>.zip`: a `manifest.json` and the save's files under `save/`,
its launcher's and its game's Export save write it, and a bug report attaches it). It is the game's own files, pictures
and all. `to-text --from-zip` reads it with the checks NX2navi's own import makes (the manifest's format, format version and
title id, every path inside `save/`, no link, 4,000 files and 256 MB at most, a save file in it, each file's CRC; key files are
left out), so what players send can become text. `from-text --to-zip` makes one NX2navi's **Import a Save** takes: the files
with a mid-grey picture, the manifest without an export time, every entry dated 2026-01-01; NX2navi replaces the whole save
with it, every slot. Both directions were checked against NX2navi's own `launcher/saves.py` (its `export_save` zip read here,
this tool's zip read by its `read_zip` and imported by its `import_zip`).

## Game versions

Every save file has the flag list revision of the game that wrote it. The text records it, and one text file holds one revision
(files of different revisions are refused when it is made). This tool knows revision 2982123 (game version 1.1.1, build
`e0f3ccfa`: NX2navi, Hookshot, Longshot and ReLink's). `from-text` refuses:

- a text file of another revision, unless `--other-version`;
- a target that keeps files of another revision (the slots it would keep, its settings), unless `--other-version`;
- a title id that is not the game's, a format or version it does not know, and any file that is not a file of its kind.

A newer game version needs its revision added to the tool; until then `--other-version` writes the files with the revision
the text says, which is what the game that wrote them had.

## What is refused

`from-text` and `check-text` check the whole text before anything is written, and say which slot and flag: a hash that is not
8 hexadecimal digits, a flag twice, a flag with a hash the table keeps for itself (`00000000`, which ends a group, or the hash
of a kind of file: `a3db7114`, `26f3523b`, `be9f04bd`, `a60ba395`), a value the type cannot hold (an `Int` of 2^31, a `Bool` of
`"yes"`, a string that does not fit), a `{"raw": ""}` with no bytes, a type that does not exist, a slot twice or with no
`progress` or `caption`, a caption without its picture entry, a `keys` member outside `progress`, text that is not JSON (or has
`NaN`, or a member twice), a file above 128 MB. Every file the text makes is also read back with the reader before anything is
written, so a text that would make a file this tool cannot read (whatever the reason) is refused too, not installed.

## For other programs

The format is plain JSON, so the launcher (C#) and the website (TypeScript) can read the summary, the game version and the
list of slots with their own JSON readers, and show a text file the way they show a save folder. Making the files from the
text, or the text from the files, needs the codec in `oot_save_text.py` (the table in 32 groups, 16 layouts for the data
section, the key run, the grey picture: a few hundred lines) ported to that language and held to this tool's output as the
website's scrubber is
held to `scrub`'s (`website/tests/save-scrub.test.ts`): the same made-up saves, the same bytes.

## What was tested

`tests/test_save_text.py` makes saves byte by byte (not with the code it tests) with every type of flag, and checks the round
trip, each type's value, every refusal above, the privacy points of the table (no picture, no id, no path), and the commands
on temporary folders for Longshot, Hookshot, ReLink, NX2navi and an emulator. Also run, on copies and with nothing posted:
a real finished save (six slots) and six saves from the team's library, from Hookshot, NX2navi and Longshot, in both directions:
every `progress.sav`, `account.sav` and `option.sav` came back byte for byte, and every `caption.sav` identical up to its
picture. **Not tested:** Windows; a save loaded in the game after `from-text` (the files are the game's own bytes with a
grey picture, as `scrub` makes them, which loads).
