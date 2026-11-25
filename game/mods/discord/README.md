# Discord status (`system/discord`)

A script system mod: the player's Discord status. Its guide is
[assets/modding/docs/system-mods.md](../../../assets/modding/docs/system-mods.md#the-discord-status).

**`discord_status` has no menu row and no place.** `mod.json`'s `"legacySwitch": "discord_status"` only reads a
player's old `discord_status=0` line once, as the mod's switch in `mods.json`; the Insert menu draws no row for it
(the mod is switched in the Mods tab), so `game/crates/longshot-game/tests/menu_places.tsv` gives it no place.
`tests/test_menu_ini_keys.py` keeps the key, retired and never reused.
