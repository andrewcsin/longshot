# Achievements

Status: **built**: the tracking, the unlock file, the pop-up and its row, the Insert menu's Achievements page and the
icons. The list is the RetroAchievements base set for the N64 game, in its order, as far as the game side can see: 51 of
its 97. Run in the game on an RTX 3060 Ti (Windows 11), the item rows included. The game-flag conditions (Ganon, hearts,
Big Poes, Epona), the bottle and milk totals and all twelve songs read in a run, but none has yet been seen turning on.

## Why

Players of the PC port have no record of milestones beyond the save itself. Achievements give a light, optional
sense of progress (the sword, the songs, each temple) with a short pop-up when one is earned and a list in the Insert
menu, and they let the Longshot Launcher show the same list later.

## What the player sees

- **A pop-up** at the top centre for four seconds when an achievement unlocks: a gold medal, "Achievement unlocked",
  the title, its description and "n of m". Drawn with the menu and the FPS counter (`gpu/vk/vk_menu.cpp`
  `draw_achievement_toast`), never in the game's own rendering. More than three at once (a late save loaded for the
  first time) show as one pop-up that counts them. Off with the Gameplay tab's **Achievement alerts** row
  (`achievement_alerts=` in longshot_options.ini, on by default); achievements are earned and kept either way.
- **An Achievements page** in the Insert menu (Gameplay tab, **Achievements**): every achievement as a card with its icon,
  title and what it asks for, the locked ones dimmed, and "n of m" in the banner; the help box shows the selected one's
  status, and says so while the Debug tools pause them. Up and Down, Page Up and Down, Home and End, the wheel and clicks
  move through it; Esc, B or a right click go back (the Teleport page's layout and keys, `draw_achievements`).
- **Icons**: `assets/achievements/<id>.png` (unlocked) and `<id>_locked.png` (locked), drawn by
  `scripts/make_achievement_icons.py` from plain shapes (see that folder's `PROVENANCE.txt`). `nx2/achievement_icons.py`
  builds them into a header of the build's own, as `nx2/logo_rgba.py` does the logo; `gpu/vk/vk_imgui.cpp` loads them once.
  A missing icon falls back to a medal drawn in code (a missing locked one to the unlocked one darkened); a PNG whose name
  is no achievement's id stops the build. Anyone can replace one with their own art under the same name.
- **Nothing unlocks for the rest of a run in which a Debug tool was used** that hands out items or moves Link: the
  inventory editor, teleport, the age switch, the clock (the game side sees each of their actions run,
  `hos_oot_achievements_cheated`). Turning the tools on, flight, the free camera or movement speed alone pause nothing.
  The pause lasts until the game restarts, and the Achievements page says so. It cannot tell what an earlier run's tools
  put in a save: a later run without them unlocks what that save holds.

## The list

The list follows the [RetroAchievements](https://retroachievements.org/game/10113) base set for the N64 game, one row per
achievement of theirs, in their order. Only the milestone is shared: every title, description and icon here is our own.
A row of theirs is here when the game side can see it happen; the ones it can't yet are listed under
[Not tracked yet](#not-tracked-yet).

Every signal below is one the game side already reads twice a second for the Inventory page
(`gpu/vk/oot_cheat_items.h`, `host/hos_main.c` `oot_inventory_refresh`), except the rows that read a game flag (`gd:`) and
the bottle and milk totals: a few more reads in the same half-second refresh, no game hook.

| Achievement | Unlocks when Link holds | Notes |
|---|---|---|
| **Kokiri's Emerald** | `Item_Stone_Forest` | the Deku Tree's curse lifted |
| **An Audience with the Princess** | `Item_Melody_ZeldaLullaby` | meeting Zelda: Impa teaches the song as the meeting ends |
| **Strong Grip** | `Item_Gauntlet_Goron` (or the gauntlets) | Darunia's gift; an upgrade counts for the tier below it |
| **Goron's Ruby** | `Item_Stone_Fire` | |
| **Zora's Sapphire** | `Item_Stone_Water` | |
| **Ocarina of Time** | `Item_Ocarina_Time` | caught as Zelda escapes |
| **Blade of Evil's Bane** | `Weapon_Sword_Master` | drawing it is what makes Link an adult |
| **Saddle Up** | `gd:GetEpona_IsRideEpona` or `gd:Get_Epona_RidingEpona` | riding Epona |
| **Forest Temple** ... **Spirit Temple** (5) | `Item_Medal_Forest`, `_Fire`, `_Water`, `_Shadow`, `_Spirit` | each sage's medallion, in the set's order among the rows below |
| **Heavy Footsteps** / **Gills Included** | `Armor_Adult_HeavyBoot` / `Armor_Adult_Zora` | |
| **Honorary Gerudo** | `Item_Token_Gerudo` | the Gerudo's Card |
| **Silver Strength** | `Armor_Adult_Gauntlet_Silver` (or gold) | |
| **Arrows of Light** | `Item_Arrow_Light` | Zelda's last meeting before the final battle gives them |
| **The Evil King Sealed** | `gd:DefeatedEnemyNum.Enemy_DungeonBoss_Ganon` | defeating Ganon |
| **Big Bullet Bag** / **Biggest Bullet Bag** | `Item_BulletBag_Medium` / `_Large` | the set's two target ranges (the Market's and the Lost Woods'), each giving the next tier, so the first and second upgrade, whichever range came first |
| **Fresh from the Farm** | `Milk` | a bottle of milk or half of one: the refresh counts the milk bottles among `OOT_ACHIEVEMENT_BOTTLES` (unproven: see Open questions). Bought milk counts too |
| **Big Bomb Bag** / **Biggest Bomb Bag** | `Item_BombBag_Medium` / `_Large` | Goron City's and the Bombchu Bowling Alley's, as the bullet bags |
| **Fuse on Wheels** | `Item_Bombchu` | any Bombchus |
| **Din's Fire** / **Farore's Wind** / **Crystal Barrier** | `Item_DinFire` / `Item_FaroreWind` / `Item_NayruLove` | |
| **Plant It and See** | `Item_MagicBean` | |
| **Deep Diver** | `Item_Scale_Silver` (or gold) | the diving game's prize |
| **Seeing Through Lies** | `Armor_Child_Mask_Truth` | the mask shop's last reward |
| **Grappling Hook** | `Item_Hookshot` (or `Item_Longshot`) | |
| **Ghost Buster** | `gd:DefeatedEnemyNum.Enemy_Poe_Big>=10` | ten Big Poes defeated (the set asks for them sold; the counter is of those defeated) |
| **Bottled Up** | `Bottles>=5` | every bottle held, empty or filled; the remake has five, the N64 game four (unproven: see Open questions) |
| **Big Quiver** / **Biggest Quiver** | `Item_Quiver_Medium` / `_Large` | Kakariko's shooting gallery and horseback archery, as the bullet bags |
| **Fireproof** | `Armor_Adult_Goron` | |
| **Flaming Arrows** / **Frozen Arrows** | `Item_Arrow_Fire` / `_Ice` | the Ice Arrow is the Gerudo Training Ground's prize |
| **Eye for the Hidden** | `Item_GlassTruth` | the Lens of Truth |
| **A Blade That Won't Break** | `Weapon_Sword_Biggoron` | |
| **Maestro** | `Songs>=12` | all twelve songs: `OOT_ACHIEVEMENT_SONGS`, counted from the Inventory page's counts |
| **Heart of a Hero** | `gd:PlayerStatus.MaxLife>=80` | twenty hearts (the flag counts quarter hearts; a new save has 12) |
| **Tough as Stone** | `Item_FairyBless_DefenseDouble` | Double Defense |
| **Spider Hunter** ... **Curse Lifted** (6) | `Item_Token_Gold>=10`, 20, 30, 40, 50, 100 | Gold Skulltula Tokens: `name>=N` asks for a count |
| **Deeper Diver** | `Item_Scale_Gold` | the fishing pond's prize as an adult |

51 achievements.

### Not tracked yet

The set's other 46, each needing a signal the game side doesn't read yet (a game flag found and seen to turn on, or a
condition watched while it happens). In our own words:

- **Bosses fought a certain way** (20): each of the eight dungeon bosses, Ganondorf and Ganon with a condition (before an
  attack, without being hit, without an item or a healing fairy, with three hearts, against a timer), and finishing the
  game with every map, compass and boss key, or with none and three hearts.
- **Side quests and minigames with no item of their own** (21): waking Malon's father, finding the lost dog, the castle
  guards (bribing one, angering one), the dying soldier's news (he lives in the remake), the cucco games
  (Lon Lon's and Anju's) and the angry cuccos, the Lost Woods ocarina game's last prize, the boulder room's chests in Goron
  City, learning the Spin Attack, King Zora's thanks, the frogs' game, the Gossip Stones' 32 rumours, Dampé's race under a
  minute, the obstacle course, Pierre the scarecrow, the running man's race, and the fishing pond's child prize, its
  owner's hat and the loach (the remake weighs fish in centimetres, not pounds).
- **Capacity upgrades** (4): two each for Deku Sticks and Deku Nuts. The Inventory page counts what Link carries, not
  the bag's size.
- **The Hylian Shield for free** (1): it is the same item bought or found.

Several of these have flags with likely names in the game's flag list (`Cow_IsGetMilkFromCow`, the
`BlewOcarinaByGossipStone.*` set, `AppearPierre_*`); each one needs a run that shows it turning on before a row can rely
on it.

## How it works

1. **One shared list.** `gpu/vk/oot_achievements.h` holds the list as an X-macro (id, title, description, condition),
   the same pattern as `oot_cheat_items.h`, so the game side and the menu can never disagree on order or names. The
   `id` is a stable short string (`song_zelda`) used in the unlock file; titles can change freely.
2. **Checking.** `oot_inventory_refresh` already has every item's count each half second. After it fills them, it calls
   `hos_oot_achievements_check(names, counts, n, loaded)` (`host/oot_achievements.c`), which evaluates each locked
   achievement's condition. No game hook, no guest call, no extra memory reads.
3. **Unlocking.** A newly met condition (with a save loaded, and no debug tool used in this run: the game side decides
   that itself and tells the menu with `OOT_ACHIEVEMENTS_PAUSED_ID`; nothing is added to `vk_api.h`, which stamps the
   shader caches, so this change makes no player prepare shaders again) rewrites the unlock file and tells the menu through the existing `rx_option_set` channel:
   `OOT_ACHIEVEMENT_BASE + i` for its state and `OOT_ACHIEVEMENT_TOAST_ID` for the pop-up. Each unlock is logged
   (`achievements: unlocked song_zelda (An Audience with the Princess)`), and the start logs `achievements: n of m unlocked`.
4. **The unlock file.** `user/achievements.txt` beside the saves (`hos_user_dir`), one line per unlock:
   `song_zelda 2026-11-14T18:03:22Z` (UTC). Written as a whole to `achievements.txt.tmp` and moved over it, so a crash
   never leaves half a file. Plain text on purpose: the C side needs no JSON parser, and the launcher can read it as
   easily. Unknown ids are kept (a newer build's), so going back a version loses nothing. A failed write is logged once;
   the unlocks stay for the run and the next write carries them all.
5. **Per install, not per save slot.** An achievement earned in any slot stays earned, as on consoles. Loading a save
   that already has items unlocks them at once (so imported saves and old adventures count).

## Open questions (for the maintainers)

- **Icon packs from the `mods` folder** (a follow-up): players' own icons read at run time from
  `<mods>/<name>/achievements/<id>.png`, over the built-in ones, as `host/mods.c` lays mods out. It needs a PNG decoder in
  the renderer (stb_image, as a new `third_party/` part), so it is left out of the first change; the build-time folder
  (`assets/achievements/README.md`) covers the repository's own icons.

- **The game flags.** The `gd:` names were found by matching the names in the game's own scripts against the hashes in
  its flag list (on the author's PC; nothing from the game is in the repository), and each is kept in the save. Still to
  see in a real run: whether a boss rematch (`DreamBossStage_Rematch_*`) counts again or resets the counters (it unlocks
  nothing new either way), whether Twinrova's counter is the one that moves (Koume and Kotake have their own), and
  which of the two Epona flags is set while riding.
- **Bottles: unproven.** `Bottles` adds up the pouch counts of the bottle items (`Item_Bottle`, `Item_Bottle_Fairy`,
  ...: the game's names, from its `IsGet.` flags). That a held bottle shows there is not seen yet: the inventory editor
  can't give one (the game turns down every `Item_Bottle` add), and the test save has none. The flag list also has five
  bottle slots, `BottleA` to `BottleE`, each a struct of `IsValid` and `BottleItem`, but they don't say what Link owns:
  all five `IsValid` read true, and every `BottleItem` `Empty`, on a save with no bottle. Bottled Up and Fresh from the
  Farm (milk, from the same pouch items) can't unlock early from the pouch sum, only fail to unlock; they need a save
  with a bottle, and one of milk, to settle.
- **Item names.** `oot_cheat_items.h` says some pouch names are guesses; the log's `inventory probe` line confirms
  them. Every name used here must show a count there in a real run before this merges.
- **Per install vs per save.** Per install is simplest and matches consoles. Per profile (the `save/<id>` folder)
  would need the profile id from `host/nn_fs.c`.
- **Translations.** The titles and descriptions are English for now; the menu's own translations
  (`vk_menu_i18n`) can take them in a later change.

## Testing

- **Game-free** (`tests/test_oot_achievements.py`, in `tests/run_all.py`): compiles `host/oot_achievements.c` with stubs
  and feeds it item counts. It checks that conditions fire once, all-of and any-of (bag tiers), the Debug tools' pause,
  no unlock with no save loaded, the file round trip (an earlier unlock's time kept, unknown ids kept, torn lines and a
  crash's temporary file dropped), a folder that cannot be written, and the UTC stamps. Its source checks: every pouch
  name exists in `oot_cheat_items.h`, ids are unique, the option ids are free, and the menu row, the pause and the
  refresh's call are wired.
- **In the game** (RTX 3060 Ti, Windows 11, 2026-11-14, the first part, on the list before it followed the
  RetroAchievements set): a new game; the Kokiri Sword and Deku Shield unlocked that list's Ready for Adventure with its
  pop-up; with Achievement alerts off an unlock is kept without one; a save that
  already holds the items unlocks them when it loads; nothing unlocks once the Debug tools are on; the Light Medallion
  counts for nothing; eight at once (stones and medallions) showed as one "8 achievements unlocked" pop-up. The probe's
  counts confirm the sword, shield, stone and medallion names. **Not yet confirmed: the songs** (the Debug tools'
  inventory editor could not hand them out, so their names are unproven until one is learned in play) and the bag tiers.
  The second part, the same day: the Achievements page lists all 29 with their icons (9 unlocked, 20 locked), and moves
  and scrolls as the Teleport page does; using a debug tool logs `achievements: paused: a debug tool was used in this run`
  and the page shows the paused notice. A first build that made each icon its own texture left every overlay blank (the
  backend's texture pool ran out): the icons are one atlas since.

## The launcher (a later, separate pull request)

The launcher's own pull request reads `user/achievements.txt` and shows the list with the same titles. The list
itself would be shared as data (a small `achievements.json` generated from `oot_achievements.h` and shipped with each
build) so the launcher never hard-codes it.
