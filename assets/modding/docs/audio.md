# Audio: a mod's own sounds

`longshot/audio` lets a mod play sound files of its own folder: a chime when something happens, a ping on a key, a sound
placed in the world and heard from the camera. [The reference](reference.md#longshotaudio) has every member;
[`sound-cues`](../examples/sound-cues) is a worked example. How it works inside the game is
[docs/dev/reference/mods-audio.md](../../../docs/dev/reference/mods-audio.md).

| Permission | Allows |
|---|---|
| `audio` | `audio.load()`, a sound's `play()`, `playAt()`, `playOn()`, and every method of a `Sound` and a `Voice` |

The player is told "Can play its own sounds". A mod hears nothing: the game's own audio and the microphone never reach a
script, and a mod cannot read back what it played.

## Loading and playing

```js
import audio from "longshot/audio";

const chime = audio.load("sounds/chime.ogg");   // a Sound, at once: decoded off the game's thread
const voice = chime.play({ volume: 0.8 });       // a Voice: this playing of it
```

- **Files.** `.wav` (PCM of 8, 16, 24 or 32 bits, or 32-bit float, `WAVE_FORMAT_EXTENSIBLE` of those) or `.ogg` (Ogg
  Vorbis), mono or stereo (more channels are mixed down to two), from 8,000 to 192,000 Hz. Not MP3, not Opus, not ADPCM.
  The path is relative to the mod's folder, with `/` between folders; it may not leave the folder (`..`) or go through a
  link. A packaged mod's files are read from its unpacked folder, as its modules are.
- **Loading is not instant.** The file is read and decoded on Longshot's audio thread, so a sound is `loading` at first.
  You need not wait: a voice played while its sound loads starts when the sound is ready (for a short sound, within a
  frame or two). Load your sounds at the start, at the top of your entry module, and play them later.
- **A file that cannot be played is not an error at `load()`.** A missing file, a file that is not WAV or Ogg Vorbis, or
  one over a limit gives a sound whose `state()` is `failed`, with `failure()` saying why; the game's log says so too.
  `load()` itself throws only for a path that is not a path of the mod's folder (`ArgumentError`) and for the limits
  below (`LimitError`).
- `sound.state()` is `loading`, `ready` or `failed`; `sound.duration()` its length in seconds once ready (null before).

## Options

`play()`, `playAt()` and `playOn()` take a `PlayOptions` record, every field optional:

| Field | Range | Left out | What |
|---|---|---|---|
| `volume` | 0 to 2 | 1 | The file's level times this |
| `pan` | -1 (left) to 1 (right) | 0 | Where it is heard, left to right; for a placed sound, added to the side its place gives |
| `pitch` | 0.25 to 4 | 1 | The speed it plays at, and its pitch with it: 2 is an octave up and half as long |
| `loop` | | false | Plays again from the start each time it ends, until it is stopped |
| `near` | 0.1 to 1,000 m | 2 | A placed sound is heard at its full volume up to this far from the camera |
| `far` | more than `near`, up to 10,000 m | 50 | A placed sound is silent from this far from the camera on |

After the voice's volume come the mod's **Sound volume** (a row the game adds to the mod's page in the Mods tab for every
mod that asks for `audio`, 0 to 100%, kept on the PC) and the player's **Volume** (the Audio tab's), and Mute in
background. A mod cannot change either. Mods' sounds go through a limiter of their own, after the game's sound: many loud
voices at once are held under full scale rather than distorting the game's sound.

## A voice

```js
voice.playing();         // true until it ends (by itself, stopped, its sound released, the mod stopped)
voice.setVolume(0.5);    // ramped over a few milliseconds, so it does not click; false once it has ended
voice.setPan(-0.3);
voice.setPitch(1.5);
voice.stop();            // a short fade, then it ends; stopping one that has ended does nothing
```

A voice is not released: it **ends**. Once it has, `playing()` is false and the setters return `false` and change
nothing; nothing throws, so a voice you kept from a sound that finished long ago is safe to ask. (A voice of a sound that
is still loading waits for it and counts as playing meanwhile; one of a `failed` sound has ended at once.)

## Placing a sound in the world

```js
import { died } from "longshot/actors";

died.on((e) => chime.playOn(e.actor, { near: 3, far: 60 }));   // follows the actor while it plays
explosion.playAt({ x: 10, y: 0, z: -4 });                      // a point, in metres
voice.moveTo(player.state().position);                         // a voice placed (or moved) from now on
```

A placed sound is heard from the camera the game draws with, each frame: panned to the side of the view it is on, at
full volume up to `near`, then quieter as `near / distance`, fading to silence at `far`. With no camera (the title
screen, a load) it keeps the volume and the side it was last heard at; one started then is heard at its full volume, in
the middle. `playOn` follows the actor's position each frame (an `Actor` comes from `longshot/actors`, which needs
`actors.read`); once the actor is gone, the sound stays where it was last.

## Releasing a sound

A `Sound` is the mod's resource: `sound.release()` (or the end of a `using` block, or the mod stopping) gives its memory
back and ends its voices at once. After it, the sound's methods and `play()` throw `StaleHandleError`; `release()` again
does nothing. Release sounds you are done with (a level's music, say), or the limits below catch up with you.

## Limits

| Limit | Value | When it is hit |
|---|---|---|
| Sounds a mod holds (loaded, not released) | 64 | `load()` throws `LimitError` |
| Voices a mod plays at once (or waiting for their sound) | 32 | `play()` throws `LimitError` |
| Voices of every mod together | 128 | `play()` throws `LimitError` |
| Sounds of every mod together | 512 | `load()` throws `LimitError` |
| Mods using `longshot/audio` at once | 64 | `load()` throws `LimitError` |
| Decoded sound a mod holds | 32 MB (16-bit samples: about 3 minutes of stereo at 48 kHz) | the sound past it is `failed` |
| One file | 16 MB | the sound is `failed` |
| Files waiting to be decoded, every mod's together | 64 | `load()` throws `LimitError`: load it a little later |

## Testing a mod's sounds in the fake game

Nothing is heard in the fake game. It reads each file's header (as the game decodes it) to know its length, decodes it
at the end of the frame it was loaded in, and records every play:

```js
"an enemy that dies chimes where it fell": async (game, assert) => {
  game.setActor("octo", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 6, y: 1, z: 0 } });
  await game.frames(1);
  game.setActor("octo", { life: 0 });
  await game.frames(1);
  assert.equal(game.audio.plays[0].sound, "sounds/chime.ogg");
  assert.equal(game.audio.plays[0].actor, "octo");
  assert.ok(game.audio.voices[0].side > 0.5);   // to the right of the fake camera's view
},
```

- `game.audio.plays`: every voice the mod started: `{ frame, sound, volume, pan, pitch, loop, at, actor }` (`at` a point,
  `actor` the test's key of the actor).
- `game.audio.voices`: the voices playing now, with a placed one's `gain` and `side` from the camera (`game.camera.set`).
- `game.audio.sounds`: the mod's sounds, with their `state`, `duration` and `failure`.
- `game.audio.setSoundVolume(percent)`: the mod's Sound volume row, as the player sets it.

A voice lasts its sound's length at its pitch, in the fake game's time (`game.frames(n, { dt })`).

## Not yet

- Streaming: a sound is decoded whole into memory, so long music counts its whole length against the 32 MB.
- Replacing the game's own sounds by name (spec section 4's "Music and sound replacement"): an opaque file replacement
  is a file mod's today ([the file contract](../../../docs/dev/reference/mods.md)); a converter by name is a later tool.
- Effects (reverb, filters), the game's own sound groups (music, effects, voices) and ducking the game's music.
