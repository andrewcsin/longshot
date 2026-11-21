# Making this mod with a coding agent

This folder is a Longshot script mod, `{{id}}`, inside the game's `mods/` folder. You (the agent) change it with the
person you work for. Read the game's guide first: `sdk/docs/modding/agents.md` in the game folder (`longshot mod where`
prints the folder), then `sdk/docs/modding/getting-started.md` and `scripting.md`. The API's types are in
`.longshot/types/longshot.d.ts`.

## The loop

1. `longshot mod run` starts the game in its Dev profile (its own mods list, trust file and a copy of the player's
   newest save), in dev mode, with the control bridge on. Once.
2. Change `src/`. The game reloads the mod when a file changes; `longshot mod reload` asks for it at once.
3. `longshot mod log --follow` shows the mod's log lines and faults; `longshot mod status` the game and its mods.
4. `longshot-mod test` runs `test/` against the fake game, no game needed (Node and `npm i -D @longshot/mod-tools`, or
   the tools of a Longshot checkout). Add a test for each thing the mod does.
5. `longshot mod stop` closes the game.

Run `longshot` as the game folder's `bin/longshot` (Linux: `./longshot` in the folder works too; Windows:
`bin\longshot.exe`).

## The rules

- **No game files leave the PC**, nor anything made from them: no dumps, models, textures, sounds or text of the game in
  this folder's history or anywhere you post. Tests use made-up map names.
- **Never edit `mods.json`, `mods-trust.json` or anything in the game folder outside this mod's folder.** The player
  turns mods on, accepts their code and grants their permissions in the game, by their own hand. No tool does it for
  them, and neither do you.
- **Ask before you add a permission**, and never add an unsafe one (`native`, `memory.read`, `memory.write`,
  `hooks.unsafe`) unless the person asks for it by name.
- **Say when a prompt will come.** A new mod's code, a changed mod's code and a new permission each show a question in
  the game that the player answers with their own keys or controller. Tell the person before you reload so they can
  answer it; the control bridge cannot.
- **Dev runs use throwaway saves.** `run` copies the player's newest save into the Dev profile; the mod's writes go
  there, never to the player's own saves.
- **Keep this folder under version control** (`git init` here). The launcher renames a build's folder when it updates
  it, and the mod moves with it; `longshot mod where` finds it again.
