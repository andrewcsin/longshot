# Discord Splits

Puts the run's split in the player's Discord status: "Speedrun: split 3" over the area it is in, with Discord's clock
counting from the split's start. Back on the title screen it clears its status, and Longshot's own (the place and the
hearts) shows again.

What it shows:

- another mod's API used as a library: Longshot's built-in [Discord status](../../../docs/modding/system-mods.md#the-discord-status)
  (`system/discord`) exports `setActivity` and `clearActivity`, imported with `import { setActivity } from
  "mod:system/discord"`; its types are in `@longshot/api`, so nothing is installed or downloaded for it;
- a system mod as a dependency ([mods together](../../../docs/modding/mods-together.md#system-mods-as-libraries)):
  `"? system/discord >= 0.3.0"`, optional, so this mod runs with the Discord status switched off too, and an optional
  dependency on a system mod is imported like a required one; while it is off, each call is refused with
  `ModCallError` (`not-running`);
- a priority (60, above an ordinary mod's 50) and the answer `{ shown, reason }`: `discord-not-running`,
  `lower-priority`, `disabled-by-player` (the player's **Let mods set my Discord status**), `off`;
- the permission `discord.status` ("Can change your Discord status, which your Discord friends see"), which the player
  grants when they turn the mod on; without it each call is `PermissionError`. And the player's own **Let mods set my
  Discord status**, off until they turn it on: till then the answer is `disabled-by-player`;
- the call runs in `system/discord` with its permissions: this mod holds `state.read` and `discord.status`, never `ipc`,
  and needs no clean-up when it stops (the Discord status drops a stopped mod's status by itself).

Its tests ([test/splits.test.ts](test/splits.test.ts)) run this checkout's `system/discord` beside it, as the game
runs the one it ships, with a fake Discord client answering at Discord's endpoint
(`modapi/system/discord/test/fake-discord.js`): the split shown over Longshot's status, the next split, cleared on the
title, dropped when the mod is turned off, Discord not running, the Discord status switched off by the player
(`game.systemMod("discord", { off: true })`), and mods not allowed to set the status (as it is until the player turns
**Let mods set my Discord status** on; the tests turn it on with `game.systemMod("discord").setSetting("modsMaySet",
true)`).

It is written in TypeScript: [src/main.ts](src/main.ts), tests in `test/*.test.ts`, the
[recommended tsconfig.json](../../../docs/modding/scripting.md#typescript-settings), and `typescript` in
`package.json`'s devDependencies, for `npm run check`. There is nothing to build: the game compiles `src/` as it loads
it, as the fake game does in the tests.

In this folder, after `npm install`:

```sh
npm test            # longshot-mod test: the tests in the fake game, compiling src/ and test/ on the fly
npm run check       # longshot-mod check: mod.json, and the types with tsc --noEmit
npm run pack        # longshot-mod pack: mod.json and src/ into local.discord-status_0.1.0.lsmod
```
