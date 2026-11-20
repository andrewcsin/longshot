# Rupee Alarm

Tells the player when Link's wallet passes an amount they choose. The example of the [settings
guide](../../../docs/modding/settings.md) and the [dev mode guide](../../../docs/modding/dev.md):

- its `settings` in `mod.json`: a toggle, a slider, a choice, a color, a text and a keybind, which the game draws in the
  mod's page of the Mods tab, read with `longshot/settings`' `get` and heard with `changed`;
- `longshot-mod types` writes `longshot-env.d.ts` from them, so `settings.get("threshold")` is a `number` and
  `settings.get("nope")` does not compile;
- an optional permission (`ui.hud`, for its badge) asked for with `permissions.request` when the player turns the badge
  on, and the answer awaited;
- a timer in real time (`time.every`) and one in game time (`game.after`, which stops while the game is paused);
- `dev.keep`, so a hot reload in dev mode does not tell the player again.

```sh
longshot-mod build modapi/examples/rupee-alarm
longshot-mod test modapi/examples/rupee-alarm
```
