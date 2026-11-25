# Settings: what the player chooses

A mod declares its settings in `mod.json`, and the game draws them in the mod's page of the Mods tab, with the menu's
own rows: the player changes them there (or in the launcher, with the game closed), and the mod reads them with
`longshot/settings`. There is no settings file to write and no menu to draw; a mod that wants a page of its own mounts a
`SettingsPage` ([Surfaces](ui.md#surfaces-mount)) and the Mods tab shows it under the declared ones (`<SettingRow id>` puts
a declared setting on it as its standard row); one that wants a page
for testing mounts a `DebugPage` ([A debug page](ui.md#a-debug-page)), which the Mods tab opens from its Debug line.

The example is [rupee-alarm](../examples/rupee-alarm). The rules here are the game's manifest reader's,
which the launcher and the fake game (`assets/modding/packages/mod-tools/lib/settings.js`) keep too:
`tests/mod_vectors/manifest.json` holds all three to the same cases.

## Declaring them

```json
"settings": [
  { "id": "enabled",   "type": "toggle", "label": "Alarm", "default": true, "help": "Writes to the log when ..." },
  { "id": "threshold", "type": "slider", "label": "Amount", "min": 0, "max": 500, "step": 10, "default": 200, "unit": "rupees" },
  { "id": "style",     "type": "choice", "label": "Tell me", "options": ["Once", "Every 30 seconds"] },
  { "id": "tries",     "type": "number", "label": "Tries", "min": 1, "default": 3 },
  { "id": "note",      "type": "text",   "label": "Message", "default": "Spend some rupees!", "maxLength": 60 },
  { "id": "token",     "type": "text",   "label": "Room key", "secret": true, "scope": "global" },
  { "id": "badge",     "type": "color",  "label": "Badge color", "default": "#e0b040" },
  { "id": "mute",      "type": "keybind","label": "Mute", "default": { "key": "F7", "pad": "Minus" }, "scope": "global" }
]
```

At most 64 settings. Every setting has:

| Field | Required | What it is |
|---|---|---|
| `id` | yes | A lower-case letter, then letters, digits and `_`, at most 64; unique in the mod. What `get` and `set` take |
| `type` | yes | `toggle`, `choice`, `slider`, `number`, `text`, `keybind` or `color` |
| `label` | yes | Its row's name, 1 to 128 bytes, no control character |
| `help` | no | What the help box says when its row is selected, up to 1024 bytes |
| `scope` | no | Where its value is kept: `global`, `profile` (the default) or `save` ([Scopes](#scopes)) |
| `restart` | no | `true`: it applies at the next start, and its row says so (the mod still reads the new value at once) |
| `default` | no | Its value until the player changes it (each type's below) |
| `legacyOption` | no | (Longshot's own system mods only) a `longshot_options.ini` key whose line was this setting before it was the mod's: taken once as its first value ([system mods](system-mods.md#settings-that-were-the-engines)). A toggle, a text or a number; a player's mod naming it is refused |
| `place` | no | (Longshot's own system mods only) where its row goes in the Insert menu, as a native system mod's declaration says it: `{"tab": "gameplay", "section": "screen", "before": "bug_report", "order": 500}` (`tab` required; `section` a heading's id, the tab's top when not given; one of `after` and `before`, a row's key; `order` a whole number, lower first among the rows at the same anchor, 0 when not given). A player's mod naming it is refused |

and the fields of its type (a field of another type is refused, so a typo does not go unnoticed; fields the reader does
not know are kept for later versions):

| Type | Its value | Its fields | Default when none |
|---|---|---|---|
| `toggle` | `true` or `false` | | `false` |
| `choice` | the index of an option, `0` to `options.length - 1` | `options`: 1 to 64 labels, none twice | `0` |
| `slider` | a number from `min` to `max`, on a step from `min` | `min`, `max` (both required, `min` < `max`), `step` (> 0, default 1, at most 10000 steps), `unit` | `min` |
| `number` | a number, within `min` and `max` when given, on a step from `min` (or 0) when `step` is given | `min`, `max`, `step`, `unit` (up to 16 bytes) | `min`, or `0` |
| `text` | a string of at most `maxLength` bytes, no control character (no line break) | `maxLength` (1 to 4096, default 256), `secret` | `""` |
| `keybind` | `{ key, pad }`: a key's name and a controller button's name, each or both `null` | a default may be just a key's name, `"F6"`; `pad` beside it, a controller chord for its [action](input.md) while the value has no button (`"L+R"`) | `{ key: null, pad: null }` |
| `color` | `"#rrggbb"` (kept in lower case) | | `"#ffffff"` |

A default must be one of its setting's values, or the manifest is refused and the mod stays off, saying which setting.

**Keys** are named as the menu names them: `A` to `Z`, `0` to `9`, `F1` to `F24`, `Num0` to `Num9`, and `Space`,
`Enter`, `Tab`, `Backspace`, `Delete`, `Home`, `End`, `PageUp`, `PageDown`, `Left`, `Up`, `Right`, `Down`, `Shift`,
`Ctrl`, `Alt`, `LShift`, `RShift`, `LCtrl`, `RCtrl`, `LAlt`, `RAlt`, `Num*`, `Num+`, `Num-`, `Num.`, `Num/` and
`; = , - . / ` [ \ ] '`. **Buttons**: `A`, `B`, `X`, `Y`, `L`, `R`, `ZL`, `ZR`, `Plus`, `Minus`, `Up`, `Down`, `Left`,
`Right`, `LStick`, `RStick`. The game does not act on a keybind by itself: the mod reads it, or turns it into an action
with `input.action(id)` of `longshot/input`, which is held while its key or its buttons are down ([Input](input.md)).

**Secrets**: a `text` with `secret: true` is shown as stars, and the game never writes its value to the log. It is still
kept in the mod's settings file on this PC, as any setting is: a password is better not kept at all.

## Reading and changing them

```ts
import settings, { changed } from "longshot/settings";
import { update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";

update.on(() => {
  const rupees = player.state()?.rupees ?? 0;
  if (settings.get("enabled") && rupees >= settings.get("threshold")) log.info(settings.get("note"));
});

changed.on(({ id, by }) => {     // by: "player", "mod" or "save"
  if (id === "threshold") log.debug(`the amount is ${settings.get("threshold")} now (by ${by})`);
});

settings.set("badge", "#40a0e0"); // the mod changes one
settings.set("note", null);       // null puts back its default
```

- `get(id)` is its value now: the default while nothing is stored, and the default too when what is stored is not one
  of its values any more (a new version of the mod changed the setting's range) or was written by a newer version of the
  mod. An id `mod.json` does not declare is `UnknownNameError`.
- `set(id, value)` keeps it at once (on the disk in the background, as [storage](storage.md) is), shows it in the
  Mods tab, and tells `changed`. A value that is not one of the setting's is `ArgumentError`, never clamped.
  `NewerDataError` when a newer version of the mod wrote the scope's settings, `QuotaError` past the scope's quota.
- `changed` fires once for each setting that changed since its last firing, after `update` and the items' events
  (order 12 of the [acquire phase](scripting.md#when-your-code-runs-phases-and-threads)): the player's changes the
  frame after they make them, the mod's own the same frame when it set them before then. `by` says who: `player`
  (the Mods tab, or the launcher), `mod` (`set`, or a SettingsPage's `useSetting`), `save` (a setting of scope `save`
  took a loaded save's value, or the game went back to the title screen).
  `get` gives the new value at once, so that frame's `update` has already read it when `changed` fires: what `update`
  works out from a setting is best kept with the value it was worked out for (rupee-alarm keeps the amount it told the
  player about), not reset from `changed`, or `update` acts on the new value twice.

Settings need no permission: they are the mod's own. In a UI, `useSetting(id)` of `longshot/ui` is the same `get`, `set`
and `changed` as a hook ([Mods' UI](ui.md#hooks)).

### Types

`longshot-mod types` (and `check` and `dev`, which write it too) writes `longshot-env.d.ts` from `mod.json`, with each
setting's id and the type of its value:

```ts
declare module "longshot" {
  interface ModSettings {
    "enabled": boolean;
    "threshold": number;
    "style": 0 | 1;
    "mute": import("longshot").KeybindValue;
  }
}
```

so `settings.get("threshold")` is a `number`, `settings.set("style", 2)` and `settings.get("nope")` do not compile, and
`useSetting("enabled")` gives a `boolean`. A mod with no settings takes any string and any value.

### In the content module

The content module (`"content"` in mod.json, [Content](content.md)) may `get` the mod's settings too, read only: `set`
and `changed` there are `ContextError`. A content module runs once at the start, and its declarations are kept by the
mod's files and the values of its settings marked `restart`: a change of one of those runs it again at the next start.
Mark every setting the content module reads `restart`, so the Mods tab tells the player when a change takes effect.

## Scopes

A setting's value is kept with the mod's [storage](storage.md#the-three-scopes), in a store of its own beside the mod's
data (so its quota is apart, and a mod's `storage.*.keys()` never lists it):

| Scope | Kept | Use it for |
|---|---|---|
| `global` | once on this PC, for every mod list and save | the player's own choices: keys, colors, an account |
| `profile` | with the mod list (the launcher's instance) | most settings: what this setup of the game does |
| `save` | with the save slot, committed when the game saves | what belongs to one playthrough: a difficulty, a randomizer's seed |

A setting of scope `save` takes the slot's value when a save loads, and its default at the title screen (`changed`
by `save` each time). The Mods tab changes one only while the mod runs and a playthrough is open; its row says so
otherwise.

## In the Mods tab

The Mods tab is the list of mods; the player opens your mod's page from its line. The page has its switch (**Enabled**)
first, then **Permissions**, which opens a page of their own, then its settings under "Settings", one row each, drawn as
the menu's own: a toggle's two halves, a choice's arrows,
a slider, a number changed a step with Left and Right (Enter types one), a text field, a color typed as `#rrggbb`, a
keybind that waits for a key after Enter (Backspace: none; Esc: no change). Delete puts back a setting's default, and a
row changed from its default is marked. Its help box shows `help`, the scope and `restart`. A mod that asks for `audio`
has one more row after its own, the game's: **Sound volume** (0 to 100%), how loud its sounds are
([Audio](audio.md#options)); the mod does not declare it and cannot read it. A mod with a debug page mounted has one
more, the game's too: **Open debug page**, a keybind with no key until the player sets one, kept in the mod's settings
store as `$debugKey` (not longshot_options.ini; for a mod that asks for `ui.settings`), which opens the page in play; the
mod cannot read it either. Then its own settings page, when it mounts one, and "About": its version and author, its
state, its files and notes, **Start again** for a mod stopped by its faults or whose start failed, **Move in the list**,
and last, while it has a debug page mounted, **Debug**, which opens it. A mod's cheats are on its page, under Cheats, before About (a folder of the emulators' layout: a mod with
`mod.json` brings none).
Its help box shows who made it and what its script costs a frame (the last frame's and the average). The Permissions page lists each permission in its words with its risk; an optional
one is switched there ([Permissions](scripting.md#permissions)).

In the menu, a text is typed in printable ASCII, up to 63 characters (the menu's own field), a secret's as stars, from
the keyboard or the controller (Up and Down choose a character at the caret, the shoulders add and remove one; a number
and a color likewise, from their own characters); a longer text, or one in another script, is set by the mod or in the launcher (the menu does not open one longer than its
field, so it is never cut short by an edit). A keybind's key is set from the keyboard; its button keeps its
default there.

## What needs the game to check

The fake game reads the settings by the same rules and keeps them per scope (`game.setSetting(id, value)` as the
player, `game.setting(id)`, a `save` setting's change at `loadSlot`): a mod's tests cover what it does with them. How
the rows look and feel is the game's, and is seen in it.
