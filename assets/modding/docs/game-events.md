# The game's moments: maps, saves, flags, the pause, songs and texts

`longshot/game` tells a mod when something happens in the game, so it does not have to read the state every frame
and compare: a map begins and finishes loading, the game asks for a save, a flag the mod named changes, the game is
paused or runs again, the ocarina recognises a song. Another,
`textShown`, is a [filter](reference.md#textshown) over the texts the game shows; it is in the API and the fake game,
not yet in the game. Every one needs `state.read` (`textShown`: `state.write`). The [reference](reference.md) has each
signature; [map-journal](../examples/map-journal) uses every one of them.

```ts
import { flagChanged, mapLoaded, mapLoading, saveWriting } from "longshot/game";
import log from "longshot/log";

mapLoading.on((e) => log.info(`leaving ${e.from ?? "the title screen"}`));
mapLoaded.on((e) => log.info(`in ${e.map}`));
saveWriting.on(() => log.info("the game is saving"));
flagChanged.on((e) => log.info(`life ${e.previous} -> ${e.value}`), { flag: "PlayerStatus.Life" });
```

## When they come

Each is seen at the frame's serial point after it happened, as the actors' and the items' events are, and they come
last in the frame: after `update`, the other events, the frame's writes, `dev.reloading` and `lifecycle.stopping`
(orders 19 to 24, [the frame's order](api-schema.md#the-frames-order)). So:

- a write a listener makes (`flags.set`, `player.set`) is made at the next frame's writes, one frame later than one
  made in `update`;
- a UI change a listener makes is drawn from the next frame on.

## mapLoading and mapLoaded

`mapLoading` comes the first frame the game says a map is loading, with `from`, the map being left (`null` from the
title screen, or for the first load the mod sees). `mapLoaded` comes the first frame the load is over, with `map`, the
map now loaded, and the same `from`. Map names are the game's own (`state().map` gives the same), until Longshot's
name list exists.

- A load always has both, a frame or more apart. A map that changes with no load seen between two frames is told as
  both in the same frame.
- When a mod starts listening while Link is already in a map, that map is not told: read `state().map`.
- A load that is under way when the mod starts listening is told only at its end, with `from` `null`.
- A load that ends with no map (back to the title screen) tells no `mapLoaded`.

## saveWriting

The game asked for a save: the player's, an autosave, or a Transition autosave the Insert menu leaves on (one it turns
off is no save). It is told the frame after the request, while the game writes; whether the write succeeds is not
told. Two requests in a frame are two events.

`storage.save`'s data goes with the save as it was when that frame began ([Storage](storage.md)): what belongs in this
save must be in `storage.save` before, at `update`. `saveWriting` is for telling the player, or starting what comes
after a save.

## paused

`paused` tells when the game is paused and when it runs again: `{ frame, paused, game, mod }`. `game` is the game's own
pause (its pause menu and the screens inside it, or its game over screen), `mod` a mod's [`pause()`](camera.md) (this
mod's or another's), `paused` either. It is told the first frame either changes, so opening the pause menu during a
mod's pause tells `game: true` with `paused` still true.

```ts
import { paused } from "longshot/game";
import log from "longshot/log";

paused.on((e) => { if (e.game) log.info("the pause menu is open"); else if (!e.paused) log.info("playing again"); });
```

- It is read from the game's **pause manager**, the one its pause menu, its loads and its events ask
  ([camera.md for contributors](../../../docs/dev/reference/camera.md#the-games-pause-manager)): the menu asks for its own pause
  types, which are what `game` means. Loads, warps and cutscenes pause the game too, for their own reasons, and do not
  make it `paused`: `mapLoading` and `state().mode` (`loading`, `movie`) tell those.
- When a mod starts listening while the game is paused, that pause is not told: `state().mode` reads `paused`.
- A pause shorter than a frame is not seen. Nothing is read while no running mod listens.

## songPlayed

`songPlayed` tells each song the ocarina recognised: `{ frame, song, source }`. `song` is one of the game's thirteen
(`"zeldasLullaby"`, `"sunsSong"`, `"preludeOfLight"`, `"scarecrowsSong"`... the reference's `Song`), and `source` how it
was played:

- `"microphone"`: heard, sung or played on an instrument, through the game's own ocarina microphone option (Longshot's
  Insert menu, Audio, Microphone, chooses which microphone), with no note button pressed during the try;
- `"buttons"`: at least one note of the try went down on a note button: the controller's, the keyboard's, Longshot's
  note controls, or a mod's presses. A song half sung and half pressed is the buttons'.

```ts
import { songPlayed } from "longshot/game";
import log from "longshot/log";

songPlayed.on((e) => log.info(`${e.song}, ${e.source === "microphone" ? "sung" : "on the buttons"}`));
songPlayed.on(() => log.info("the sun, sung"), { song: "sunsSong", source: "microphone" });   // only those
```

A filter (`SongFilter`) keeps a listener to one song, one way of playing, or both; a field left out matches every song.

- One event for each try at the ocarina that ends in a song: in the field, at a place that waits for a song (a door, a
  Triforce mark), for someone who asks for one. Whatever the song then does (a warp the player turns down, a song
  nothing answers here), it was played.
- It is told at the frame after the game recognised it. By then the game has gone on with the song: its event flow has
  already chosen what comes next.

### Songs in the game's own event flows: a bound flag

An event flow that must branch on how a song was played cannot wait for a mod's script. A content flag can be **bound**
to it instead ([content.md](content.md#flags)): Longshot sets the flag the moment the ocarina recognises a song, on the
game's own thread, before the flow goes on: true when it was heard, false when it was played on the buttons.

```ts
// src/content.ts
import { flag } from "longshot/content";

flag({ id: "Sung", kind: "bool", bind: "ocarina.sung" });   // "M1a2b3c4d.Sung"
```

A flow then reads it as it reads any of the game's flags (`EventQueryIsGameDataBool`, `GameDataName` the flag's game
name), right after the song is recognised. Before any song it reads false; it keeps its value until the next song.
The flag is set from the same point of the game as `songPlayed`: where `has("game.songPlayed")` is false (a game build
whose ocarina Longshot has not found), a bound flag stays false.

## flagChanged

`flagChanged` tells a listener of **one flag it names**, and only that one: `on(listener, { flag })` without the filter,
or with an empty one, is an `ArgumentError`. The game reads only the flags some running mod's listener names, once a
frame each; nothing else costs anything. To watch several flags, subscribe once for each.

```ts
for (const flag of ["PlayerStatus.Life", "PlayerStatus.CurrentRupee"])
  flagChanged.on((e) => log.info(`${e.flag}: ${e.previous} -> ${e.value}`), { flag });
```

- `value` and `previous` are as `flags.get` reads them: a switch 0 or 1, a counter its number.
- A change and its change back within one frame are not seen: the flag is read once a frame.
- The first read of a flag after a listener names it tells nothing (there is nothing to compare with); nor do the
  frames when the game's flags do not exist yet (before the title screen).
- A name the game does not have is refused at `on()` with `UnknownNameError` once the game's flags exist (before then
  it is taken, and simply never told). A name is 1 to 256 bytes.
- At most 256 flags are watched at once, all mods together: one more is a `LimitError`. The same flag named by two
  listeners counts once.

## textShown (not in the game yet)

`textShown(filter)` will let a mod change a text the game is about to show in a message box (dialogue, a sign, Navi):
the filter gets a draft `{ frame, text }` once for each new text, before its first letter shows, and what the filters
leave in `draft.text` is shown. Filters chain in load order; `draft.cancel()` shows an empty text and runs no later
filter; `{ exclusive: true }` takes the claim `text`. It needs `state.write`.

**This game build does not have it yet**: `has("game.textShown")` is false and subscribing is `NotAvailableError`,
because the game's point where a message box takes its text was not found well enough to change it safely
([what is missing](../../../docs/dev/reference/game-events.md#textshown)). Ask `has()` first:

```ts
import { has } from "longshot";
import { textShown } from "longshot/game";

if (has("game.textShown"))
  textShown((draft) => { draft.text = draft.text.replace(/ {2,}/g, " "); });
```

## In the fake game

[`longshot-mod test`](scripting.md) runs them all. What a test scripts:

| The game | In a test |
|---|---|
| A map loads | `game.setState({ mode: "loading" })`, frames, then `game.enterMap(map)`: `mapLoading` at the frame the mode became `loading`, `mapLoaded` at the frame after `enterMap` |
| A map changes with no load | `game.enterMap(map)` alone: both in one frame |
| The title screen | `game.toTitle()`: the next load's `from` is `null` |
| A save | `game.saveGame(slot)`: `saveWriting` at the next frame |
| A flag changes | `game.setFlag(name, value)`: `flagChanged` at the next frame, for a listener that named it; set the flag before the mod starts, or `on()` refuses the name, as the game does |
| The game's pause | `game.setGamePaused(true)` (and `false`): `paused` with `game: true` (`false`) at the next frame; `state().mode` is set apart, with `game.setState` |
| A song played | `game.playSong(song, { source })` (`source` `"buttons"` when left out): every flag bound to `"ocarina.sung"` is set at once, and `songPlayed` comes at the next frame |
| A text shown | `game.allowTextShown()` before the first frame, then `game.showText(text)`: the filters run at the next frame, and `game.texts` has `{ frame, text, shown }` |
