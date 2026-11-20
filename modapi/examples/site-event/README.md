# Site Event

A mod's own hook site: [sites.toml](sites.toml) names one place in the game's code (the entry of the function a text pane's
letter animation steps in) by a signature, and the mod's script hears it. The example of
[the unsafe tier](../../../docs/modding/unsafe.md).

What it shows:

- a `sites.toml` row: the format of the game's own table ([hooks.md](../../../docs/dev/reference/hooks.md)), with `builds`
  instead of `function` and the mods' rules (a worker site is an event, told at the next frame);
- `listen(site, fn)` and `sites()` of `longshot/hooks`, behind `hooks.unsafe`;
- that such a mod changes the game's code: the Mods tab asks the player to accept its warning, marks it **Unsafe**, and
  the game takes its sites at the next build (Rebuild for mods). Until then it is held back, and says why.

Its tests ([test/site.test.js](test/site.test.js)) reach the site in the fake game (`game.sites.reach`). Run them from the
root of a Longshot checkout (Node 22 or later):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/site-event
```

Checked against a game on your PC without a build: `python -I nx2/mod_sites.py modapi/examples/site-event` (it reads the
image an earlier build wrote, `work/sa/image`, and sends nothing anywhere).
