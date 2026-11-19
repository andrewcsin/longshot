# New Game+

A New Game+ that never touches the story. It is built into Longshot (it runs code during play, which mods can't do:
[mods.md](mods.md)), it's **off by default**, and it lives in `host/oot_ngplus.c`, three Gameplay rows of the Insert menu
and `user/ngplus.json`. It adds no patch point to the game's code.

## A switch on the save

**Gameplay → New Game+** is a switch on your save, and turning it on can't be undone. A Longshot user folder holds one
save: its `slot_NN` folders are the game's own autosaves.

1. **On asks first.** A warning says it can't be undone: *Make this save New Game+?*, with Cancel and *Make it New
   Game+*.
2. **The save is backed up.** With a file loaded, the save folder is copied to `user/ngplus-backup/<date>_<time>/`
   before anything else is written. If the copy fails, the save is left as it is and the row goes back to Off. Turned on
   at the title, it waits for a file.
3. **The save becomes New Game+, for good.** `user/ngplus.json` gets `"locked":1`. The row then reads *On, for good*,
   and Off does nothing. Only restoring the backup by hand, and removing `"locked":1`, goes back.
4. **What it gets depends on the file loaded:**
   - **A finished save** (the credits seen, or the save the ending goes back to, Ganon's Castle's barriers cleared) is
     recorded. Its gear goes to your next new game on this save.
   - **Any other file** gets the record's gear at once, up to what it has: the bigger wallet, hearts and rupees up to the
     record's. Nothing is taken.
   - **With no finished game recorded,** and no finished save loaded, the save is left as it is and the row goes back
     to Off: there is nothing to carry.

## The rule

The game gates its story on items and flags: an ocarina, a song, a sword or a dungeon item given early can skip a
scene, make a chest or a character give it twice, or leave an event half done. So New Game+:

1. never gives a story item, song, medallion, stone or dungeon item, and never writes a flag of any kind;
2. gives only through the game's own item event (`oot_pouch_change`), so everything arrives as a pickup does: heart
   containers, a wallet, rupees, bags;
3. grants once, and backs up first: the saves are copied to `user/ngplus-backup/<date>_<time>/`, then the record
   says which cycle's grant was taken, both *before* the grant (if either fails, nothing is granted);
4. takes nothing back: what it gave is ordinary inventory, and a save that is New Game+ stays one. A save it was never
   turned on for is never touched.

How the code keeps it:

- `NgOps` (`host/oot_ngplus.h`) is the module's only way into the game. It reads flags and has no writer of any flag,
  Bool or Int.
- Every pouch change goes through `ng_give`, which refuses any name not in `ngplus_carry`.
- `tests/test_ngplus.py` checks all of this without the game.

An earlier version wrote `PlayerStatus.MaxLife` and `CurrentRupee` directly. In the game, both turned out to be copies:
max hearts were back to 12 at Link's next update, and rupees stayed live but were saved as 0. The item event is the
game's own path, and the game saved what it gave.

## What carries over

| When | What | How |
| --- | --- | --- |
| At a new file's first control, or when turned on with a file in play (up to what it has) | Max hearts (whole hearts, at most 20) | one `Obj_Heart_Container` an event, as a boss's |
| | Wallet (Adult's or Giant's) | `Item_Wallet_Medium` / `Item_Wallet_Large` |
| | Rupees, at most what that wallet holds | real rupees, the largest first: `Obj_Rupee_Gold` (200), `Purple` (50), `Red` (20), `Blue` (5), `Green` (1) |
| When the story gives the bag | Big or Biggest Bomb Bag, Quiver, Bullet Bag, filled | `Item_*_Medium` / `Item_*_Large`, then the ammo |
| Never | Story and dungeon items, ocarinas, songs, swords, shields, tunics, boots, magic, arrows, masks, trade items, bottles, stones, medallions, keys, maps, tokens, stick and nut capacity | not in `ngplus_carry` |

Each heart container and each rupee is one event. The event takes a container as one get whatever its count: in the
game, +17 gave one heart.

A bag's size waits for the story. The host samples the pouch twice a second. When the bag (`Item_BombBag_Small`,
`Item_Quiver_Small`, `Item_BulletBag_Small`) or the weapon it comes with (`Weapon_Range_Bow`, `Weapon_Range_SlingShot`)
goes from 0 to 1, the host gives the carried size and fills it. A file loaded with the bag already in it isn't a change
from 0, so it gets nothing. After two seconds without Link updates (the title, the file select, a load), what was seen
is forgotten, so switching to another file is never taken for a change, nor for a clear.

Stick and nut capacity (`Item_StickBag_*`, `Item_NutBag_*`) aren't carried yet: where the story gives them is for the audit.

## The cycle

- **Recording a clear:** after the ending the game goes back to the title and to the save made before the final battle.
  That save keeps `IsGameClear` (a finished game's six slots all had it: see "How the flags were found"), so loading it
  is enough. The clear is also caught while the ending plays: `Sequence_ToTitleFromGameClear` (set by the
  ending's flow, not saved) or `IsGameClear` going from false to true while Link is updated records the file's gear in
  `user/ngplus.json`. It is checked at every update of Link, not only twice a second, so a flag up for one update is
  enough. Loading a file with `IsGameClear` saved, on a New Game+ save with nothing recorded yet, records it too.
- **Turning it on with a finished save loaded** records that save first (above, "A switch on the save").
- **Record New Game+ gear** works on a file with Ganon's Castle's barriers cleared
  (`InsideGanonCastle_IsAllBarrierClear`), which is the save the ending goes back to. The row works with New Game+ off.
- **Gear kept:** each value keeps the larger of the record's and the file's.
- **Counting cycles:** a clear starts the next cycle only once the last cycle's grant was taken, so finishing two old
  files in a row doesn't count twice.
- **A fresh file** is one that:
  - is the child, with 12 quarter hearts and 0 rupees;
  - has no Kokiri Sword, Deku Shield, Fairy Ocarina or bigger wallet;
  - hasn't seen the credits.
  After a later clear, only a fresh file gets the next cycle's grant. Turning New Game+ on is the one time a file in play
  gets gear.
- **A New Game+ file** is any file on a New Game+ save that hasn't seen the credits, once a grant has been taken.
  To play an ordinary file, use another user folder (`--user`).
- **Difficulty:** on a New Game+ file, **New Game+ difficulty** Auto doubles the damage taken at New Game+ 1 and
  quadruples it from New Game+ 2. Normal, Double or Quadruple override that. The Debug tab's Damage taken, when not
  Normal, and heart protection take priority (`host/oot_damage.c`).
- **Timer:** the run's play time counts while Link is updated, so pauses and loads aren't counted. It is saved every 30
  seconds. At the clear it becomes the best run if it's faster.
- **Splits:** the run's time when each dungeon is first entered: the Deku Tree, Dodongo's Cavern, Jabu-Jabu, the five
  temples, the Well, the Ice Cavern, the Gerudo Training Ground and Ganon's Castle.
  - A map counts when its name (`Sequence_CurrentBanc`) is the dungeon's, or starts with it followed by `_`. The list is
    `OOT_NGPLUS_DUNGEONS` in `gpu/vk/oot_ngplus.h`, from the teleport's destinations.
  - At the clear, each dungeon keeps its best split.
- **Status line:** the rows' status line shows the cycle, this run, the best run, and the latest split against its best.

## user/ngplus.json

```json
{"version":1,"cycle":1,"granted":1,"max_life":80,"wallet":2,"rupees":1000,"bomb_bag":3,"quiver":3,"bullet_bag":3,"run_ns":25142768746,"best_ns":0,"locked":1}
```

- **Splits:** `splits` and `best_splits` are 12 seconds each, in `OOT_NGPLUS_DUNGEONS` order (0 not reached). They
  are optional: a record from before them reads, with no splits.
- **Fields:** `cycle` is the clears recorded and `granted` the cycle whose start grant a new file took. A bag is 0 (none)
  to 3 (biggest), and a wallet is 0 (child's) to 2 (Giant's). `locked` is 1 once the save is New Game+ (optional: a
  record without it reads as 0).
- **Validity:** every key appears once, and every value is a whole number in its range.
- **A file that doesn't fit** is left byte for byte, and nothing is granted or recorded until it's moved away.
- **Writing:** the file is written whole or not at all (`hos_atomic_write`), beside the saves.
- **Contents:** only counts and names already in Longshot's source, nothing from the game's files.

## How the flags were found

- **Names:** the game names its GameData by MurmurHash3 (x86, 32-bit, seed 0) of the name. `romfs/GameData/
  GameDataList.Product.110.byml.zs` (zstd with the game's dictionary, then a big-endian BYML) lists each one's hash, type,
  default, reset type and save file.
- **`IsGameClear` (0xb4962fee):** a Bool saved in `progress.sav` (`SaveFileIndex` 0), default false. No event flow
  names it, so the game's code sets it, if anything does.
- **`Sequence_ToTitleFromGameClear` (0x04d31e64):** set by `Defeat_Ganon`'s flow and not saved (`SaveFileIndex` -1).
  The same flow makes a temporary save (`EventSaveAndWaitTemporarySave`, `IsResetTemporarySaveAfterLoad`), and the game
  then reloads the save before the final battle. That's why no file on disk shows a clear.
- **`InsideGanonCastle_IsAllBarrierClear` (0x36aadc2d):** a saved Bool, true on the save the ending goes back to.
- **A finished game's saves:** in `progress.sav` each flag is a pair of (hash, value), 8-byte aligned. A player's
  finished game (six slots, a 100% file) has `IsGameClear` 1 and the barriers 1 in every slot, so the save the ending
  goes back to keeps the clear. It also has `MaxLife` 80, `CurrentRupee` 1000, and the adult. None of the 139 test saves
  made on this PC has either flag.
- **Limits:** each upgrade's actor pack (`Pack/Actor/<item>.pack.zs`, zstd with `pack.zsdic`) has an
  `ExpansionMaxNumActor` with its `MaxNum`. Wallets hold 500 (Adult's) and 1000 (Giant's). Bomb bags hold 20, 30 and
  40; quivers and bullet bags 30, 40 and 50. The bigger bags are `IsItemStockMax`, so the game fills them when they're
  got.
- **`IsGet.<item>`:** every item has a saved Bool, set in that file for each wallet and bag. Whether the item event New
  Game+ uses sets it, and whether a reward (the Skulltula House's wallet) checks it, is for the safety audit.
- **Stick and nut capacity:** these are `Item_StickBag_*` and `Item_NutBag_*`. They aren't carried yet, until the audit
  says where the story gives them.
- **The Ints:** `PlayerStatus.MaxLife` (default 12), `Life` (12) and `CurrentRupee` (0) are saved Ints. The control
  bridge reads the same ones (`host/oot_state_tap.c`). Their container is at GameDataMgr+0xc8 (40-byte entries, the
  value at +28). New Game+ only reads them.
- **The pickups:** `Obj_Heart_Container` is pouch content "got many times" (`HeartUtuwa`). Each rupee's
  `PouchContentParam` has its value as `BundleActorNum`.

## Checked in the game (2026-11-18)

Runtime: `main` at 9dff58e6 with this change as a pack, on Linux (RTX 4070 Ti, NVIDIA 595.99.02). Each run had its own `--user` folder,
copies of the saves, and the options file with Skip title screen and New Game+ on. The runs were driven through the
control bridge (`scripts/longshot_ctl.py`).

| Check | Seen |
| --- | --- |
| Loading a slot of a finished 100% game | `ngplus: recorded cycle 1: max life 80, wallet 2, rupees 1000, bags 3 3 3` |
| A new file (`assets/saves/kokiri-start`) | `new file, New Game+ 1`; 17 `Obj_Heart_Container`, `Item_Wallet_Large` and 5 `Obj_Rupee_Gold`, each event status 2. The bridge read life 80 of 80 and 1000 rupees |
| The HUD | 20 containers at once, full after Link left the house (the containers come empty, as the game's own pickup fills them) |
| The story | Leaving the house played Saria's meeting as on any new file |
| Map changes | Hearts and rupees stayed through two debug teleports |
| The autosave (run with direct writes) | slot_01: `MaxLife` 80, `Life` 80, `IsGet.Item_Wallet_Large` 1 and `IsGet.Obj_Heart_Container` 1, but `CurrentRupee` 0. That's why rupees became pickups |
| A restart from the same saves | no second grant (`granted` already 1) |
| The backup | `ngplus: saves copied to .../ngplus-backup/2026-11-18_16-54-47` (`account.sav`, `slot_00/`) before the grant |
| The rupees' autosave (pickups) | slot_01 after a map change: `CurrentRupee` 1000, `MaxLife` 80, `Life` 80, `IsGet.Obj_Rupee_Gold` 1 |
| A split | teleported into Dodongo's Cavern: `ngplus: split DodongoCavern at 124s`, `"splits":[0,124,0,...]` |

### The switch on the save (2026-11-19)

The same PC, with New Game+ asked for in the options file, as the warning's confirm leaves it (the control bridge can't
open the Insert menu, so the warning itself was checked by `tests/test_damage_debug_menu.py`):

| Run | Seen |
| --- | --- |
| The finished 100% save, On | `recorded cycle 1`, `saves copied to .../ngplus-backup/<when>` (`account.sav`, `option.sav`, `slot_01/`), `this save is New Game+ now, for good`; `"locked":1`; nothing given |
| Then Off through the bridge | refused: `new_game+ 1 -> 1 (On, for good)` |
| That record, a new game, the row Off in the options file | backed up, `new file, New Game+ 1`: the Giant's Wallet, 17 heart containers, 1000 rupees; the row back to On |
| A record not locked yet, On with a new file in play | backed up, `this save is New Game+ now, for good (backed up first); its gear given`: the same gear |
| No record, On with a new file | nothing written, no backup, the row back to Off |

## Not checked yet

They are the pull request's "Not tested" until done:

- **The ending:** whether `Sequence_ToTitleFromGameClear` (or `IsGameClear`) turns true while Link is still updated during
  the credits. The record from a finished game's save is shown above; the live one needs the final battle played.
- **The safety audit:** after the start grant, on copied saves, play the gated events:
  - the Kokiri Sword and the Deku Tree;
  - Saria's ocarina;
  - Zelda and the Ocarina of Time;
  - the Door of Time;
  - the Skulltula House's wallet reward. The grant sets `IsGet.Item_Wallet_Large`, as a pickup does, so this one
    matters.
  - Dodongo's Cavern's Bomb Bag, for the deferred size.
  For each, check that the chest opens, the character speaks, and nothing is given twice or locked out. Anything that
  fails moves to "never".
- **The bags:** whether giving `Item_BombBag_Large` beside `Item_BombBag_Small` is what the game's own upgrade does, and
  whether the quiver comes with the bow as `Item_Quiver_Small`.
- **Difficulty:** the doubled damage was checked by the game-free test only.

## Left for later

- **Tunic colours as a reward:** waits for the tunic colour picker's pull request (#1616, WIP), which it would build on.
- **Tier B:**
  - Mirror Mode: the renderer flips the picture, and `host/nn_hid.c` flips the stick's and camera's X axis.
  - Less damage dealt by Link: a patch point at enemies' life writes, still to be found.
  - Boss Rush: not needed. The game has its own, in the Dream World (`DreamWorld_BossRush`, `BossRushIntervalRoom`):
    the nine bosses in a row, rematches, a time limit and best times (`DreamWorld_BossRushBestTime`), seen in its event
    flows (`DreamBossStage`, `SubEvent_AllBossBattle`, `Npc_Dream`).
- **Left out on purpose:** item randomizing, remixed dungeons and an early Master Sword or songs. They break the
  story's order.
