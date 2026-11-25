# Making this mod with a coding agent

This folder is a Longshot script mod, `{{id}}`, inside the game's `mods/` folder. You (the agent) change it with the
person you work for. Read the game's guide first: `sdk/docs/modding/agents.md` in the game folder (`longshot mod where`
prints the folder), then `sdk/docs/modding/getting-started.md` and `scripting.md`. The API's types are in
`.longshot/types/longshot.d.ts`.

## The loop

Every command is the game's own, `longshot mod <command>`: no Node, npm or checkout needed. Run `longshot` as the game
folder's `bin/longshot` (Linux: `./longshot` in the game folder works too; Windows: `longshot.exe` in the game folder);
from this folder it is three folders up (`../../../longshot mod check`). `longshot mod where` prints its exact path.

1. `longshot mod check` after each change: mod.json, the modules compiled with the game's compiler and linked as the
   game links them, and the types when a `tsc` 7 is found (the mod's `node_modules`, `LONGSHOT_TSC`, the PATH; without
   one it says so). `longshot mod lint`: the permissions the code uses against those declared, and the manifest's rules.
2. `longshot mod run` starts the game in its Dev profile (its own mods list, trust file and a copy of the player's
   newest save), in dev mode, with the control bridge on. Once. The player turns the mod on and accepts its code in the
   game.
3. `longshot mod dev` (in this folder) watches it: each change checked, and the running game asked to reload it; the
   mod's log lines and faults as they come. A change of `mod.json` a reload does not take (permissions, settings, the
   entry) starts the game again by itself. Without it: `longshot mod reload`, `longshot mod log --follow`,
   `longshot mod status`; `longshot mod restart` starts the mod from its entry with nothing kept.
4. See what the change does: `longshot mod shot` writes a screenshot (PNG) to look at; `longshot mod press A`,
   `stick L 0 1`, `sequence FILE`, `teleport` and `wait play` drive the game there. When eval is on (below),
   `longshot mod eval 'import player from "longshot/player"; export default player.state()'` runs code in this mod's
   own runtime and prints its default export, its log lines and its error.
5. `longshot mod test --live` runs `test/` in the running game, which goes on; `longshot mod test --game` runs it in
   the game's test mode (the newest save, no window). Add a test for each thing the mod does; what only the fake game
   can set up is `{ fake: true }` (the fake game, `longshot-mod test`, needs Node: optional).
6. `longshot mod pack` when the person wants the `.lsmod`; `longshot mod stop` closes the game.

## The rules

- **No game files leave the PC**, nor anything made from them: no dumps, models, textures, sounds or text of the game in
  this folder's history or anywhere you post. Tests use made-up map names.
- **Never edit a profile's `profile.json` or `trust.json`, or anything in the game folder outside this mod's folder.** The player
  turns mods on, accepts their code and grants their permissions in the game, by their own hand. No tool does it for
  them, and neither do you.
- **Ask before you add a permission**, and never add an unsafe one (`native`, `memory.read`, `memory.write`,
  `hooks.unsafe`) unless the person asks for it by name.
- **Say when a prompt will come.** A new mod's code, a changed mod's code and a new permission each show a question in
  the game that the player answers with their own keys or controller. Tell the person before you reload so they can
  answer it; the control bridge cannot, and `longshot mod press` does not reach the menu that asks.
- **Never run `longshot mod allow`.** It is the person's, at their own terminal (it refuses an agent's tool). You may
  tell them they can run it.
- **Eval only when the person started the game with `longshot mod run --eval`.** Without it `eval` is refused: read
  the log, `status` and screenshots instead. Never ask the person to grant an unsafe permission, or to take one away,
  to get eval: a mod granted one never takes eval, by design. Eval runs with this mod's grants alone, in the game the
  person plays: read what you need, change nothing they did not ask for.
- **Dev runs use throwaway saves.** `run` copies the player's newest save into the Dev profile; the mod's writes go
  there, never to the player's own saves.
- **Keep this folder under version control** (`git init` here). The launcher renames a build's folder when it updates
  it, and the mod moves with it; `longshot mod where` finds it again.
