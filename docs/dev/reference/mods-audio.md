# Mods' audio: longshot/audio in the host

How a script mod's own sounds are decoded, held and mixed into the game's output. For contributors; mod authors want
[the audio guide](../../../assets/modding/docs/audio.md). The code:

| File | What |
|---|---|
| `modapi/schema/audio.toml`, `types.toml` (`Sound`, `Voice`, `PlayOptions`, `SoundState`, `Metres`) | the API |
| `host/modapi/audio.c` | the services (`lsapi_impl_audio_*`, `sound_*`, `voice_*`): path checks, options, a placed voice's place each frame |
| `host/modapi/audio_mix.c`, `audio_mix.h` | below the API, with no interpreter: decoding, the tables, the decoding thread, the mixer and its limiter |
| `host/nn_audio.c` `renderer_main` | the game's mixer thread, which calls `modaudio_mix` |
| `host/modapi/settings.c` | the Sound volume row of a mod's page (`modrt_setting_rows`, `modrt_sound_volume`) |
| `third_party/stb_vorbis` | the Ogg Vorbis decoder (1.25, public domain or MIT), compiled by `nx2/build.py` with `STB_VORBIS_FLAGS` |

Nothing here has been heard in a game run yet: what a run has to confirm is [at the end](#what-a-game-run-has-to-confirm).

## Threads

| Thread | Does | Holds the lock |
|---|---|---|
| the game's main thread, at the acquire phase | the API: `load` queues a file, `play` takes a voice's entry, a voice's setters, `modrt_audio_frame` sets each placed voice's gain and side after `update` | a few entries |
| `lsmod-audio`, made at a mod's first `load()` | takes a queued file, reads it with `modrt_read_file` (inside the mod's folder, no link, at most 16 MB) and decodes it, **with the lock let go**, then hands the samples to its sound | to take a job, and to hand it in |
| the game's audio mixer, every 5 ms (`host/nn_audio.c`) | `modaudio_mix`: every live voice into the mods' bus, then the bus and the game's frame through the limiter | the voices' mix |
| the menu's thread | the player's Sound volume (`modrt_audio_volume` → `modaudio_volume`: an atomic store) | one lookup |

The limits (`audio_mix.h`): a mod holds 64 sounds and plays 32 voices at once, 32 MB of decoded sound, a file at most
16 MB; every mod together 512 sounds, 128 voices and 64 files waiting to be decoded.

One SRW lock (`audio_mix.c` `lock`) covers the tables; it is a leaf (nothing is called while it is held but the mixer's
own arithmetic). The mixer thread never allocates or frees: a voice that ends is an entry marked free; a sound's samples
are freed by the main thread (its release, its mod's end) or by the decoding thread (a sound released while it decoded).

## Handles

- A **Sound** is a mod's resource (`release = "release"` in the schema): its entry in `sounds[]` with a generation.
  Released, or its mod gone (`modrt_destroy` → `modrt_audio_gone` → `modaudio_owner_gone`), the entry is cleared and its
  voices freed at once; the handle's generation then matches nothing, and every service answers `LSAPI_E_STALE_HANDLE`.
- A **Voice** is not released (no `release` key): it ends. Its entry in `voices[]` is freed when it ends (by the mixer:
  the sound's last frame, a stop's fade; or at once: its sound released, its mod gone), and an entry is only taken again
  with a new generation, so an old handle never reaches a new voice: its methods answer `false`. `play()` of a `failed`
  sound gives a handle of a generation no entry has (a voice that has ended).
- A handle reaches only its own mod's entries: handles cross only within a runtime, and the adapter checks their type.

## The mixing point

`renderer_main` renders the game's frame (`render_frame`: voices, sub mixes, the final mix, the sink's channel map, the
game's light limiter, to 16-bit samples), lets go of the game's audio lock, then calls `modaudio_mix(pcm, FRAME,
out_channels)`, then applies the player's Volume (`audio_apply_gain`), Mono, and writes the output. So mods' sounds:

- go **after the game's whole mix**, on a bus of their own: none of the game's effects, sends or sinks reach them;
- follow the player's **Volume** and **Mute in background**, and Mono, as the game's sound does;
- go to the first two channels (left and right), on stereo and on 5.1 alike.

The bus: each voice is resampled from its sound's rate by `rate / 48000 * pitch` (linear interpolation over the 16-bit
samples), scaled by its volume, its mod's Sound volume and its place's gain, and panned (a mono sound at equal power,
scaled so the middle is full on each side; a stereo one by balance). Its two gains are ramped across the 240 frames from
the last frame's, so a change does not click; a stop ramps to 0 over one frame. Then **the limiter**: for each frame,
the peak over the channels of the game's sample plus the bus; a gain that holds it under `MODAUDIO_LIMIT` (0.98) at once
(attack in one sample), and rises back by 0.0004 of the way a sample (about 50 ms); one gain for every channel. At rest
(gain 1, the bus silent) the game's samples come back bit for bit.

**Gate 5.** `modaudio_mix` begins with one atomic load: no live voice and the limiter at rest return at once, before the
lock. With no mod, or no mod that played anything, the mixer thread does nothing else for mods; the decoding thread is
never made (it is made at the first `load()`), and `lsmod-audio` follows the mod system's names for threads
([parity gates](parity-gates.md#gate-5-nothing-started)).

## Decoding

`modaudio_decode` reads the file's bytes by their magic: `RIFF`...`WAVE` (chunks walked; `fmt ` tag 1 or 3, or
`0xFFFE` with its sub format; 8, 16, 24, 32-bit PCM or 32-bit float; 1 to 8 channels; 8 to 192 kHz; a data chunk that
says more than the file holds is what is there) or `OggS` (stb_vorbis from memory, `get_samples_short_interleaved` to at
most two channels). More than two channels are mixed down (front left and right, the centre to both at -3 dB, the LFE
left out, the rest to their side at -3 dB). Everything is 16-bit at the file's own rate.

The **decoded bytes** are checked before samples are made: the decoding thread passes what the mod has left of its 32 MB
(`MODAUDIO_BYTES_PER_MOD`), and a WAV's data size or an Ogg's last granule past it is refused at once; an Ogg that says
less than it holds grows only within it. When the samples are handed in, the mod's bytes are charged again under the lock
(another of its sounds may have been handed in meanwhile).

## Placed voices

`playAt`, `playOn` and `moveTo` give a voice a place in `audio.c`'s `places[]` (by the voice's entry and generation):
a point, or an actor followed through `modrt_actor_position`, and its `near` and `far`. Each frame after the frame's
writes (`loader.c` `on_update`), `modrt_audio_frame` reads the view the game last built (`modrt_game_camera_read`, the
camera's hook: watched while a running mod holds `audio`, `input.c` `modrt_input_settle`) and sets each placed voice's
gain and side by `modaudio_spatial`: gain 1 up to `near`, `near / distance` past it, faded to 0 over the last quarter of
the way to `far`; side the sine of its angle off the view's forward, on the ground's plane (right = forward x up). With
no view the voice keeps what it had. It does nothing while no voice is placed.

## The Sound volume row

A mod whose manifest asks for `audio` (in `permissions` or `optionalPermissions`) has one more row on its page in the
Mods tab, after its declared settings: **Sound volume**, a slider from 0 to 100% in steps of 5, scope global. It is the
host's (`settings.c` `sound_volume`), kept in the mod's settings store under `$soundVolume`, a key no declared setting
can have (a declared id begins with a letter); no `settings.changed` fires for it and no script reads it. Its percent
goes through the Audio tab's Volume curve (squared: 50% is a quarter) into the mod's owner entry, read at its first load
and set again when the player moves it.

## What a game run has to confirm

On Windows and on Linux, with the example mod [`sound-cues`](../../../assets/modding/examples/sound-cues) on and granted:

1. The ping (F7) is heard, in the middle, at the level of the game's own sound effects; with the mod's Sound volume at
   50% it is about a quarter as loud, and at 0% silent; the Audio tab's Volume and Mute in background act on it.
2. An enemy killed to the left of the camera chimes on the left, one far away is quieter, and the chime follows a
   falling enemy; nothing is heard on the title screen that was not started there.
3. Twenty enemies killed together (or a test mod playing 32 loud voices) do not distort the game's sound: the limiter
   holds it, and the game's sound comes back to its level within a fraction of a second after.
4. On a 5.1 output (`HOS_AUDIO_CHANNELS=6`), the mods' sounds come from the front left and right.
5. With no mod (and with a mod that never loads a sound) nothing of this runs: no `lsmod-audio` thread and no line of
   it in the log (parity gate 5), and the game's sound as on `main` (an `HOS_AUDIO_DUMP` of the same scene sounds the
   same; the mixer's gate is one load).
6. Loading a mod's sounds does not stall a frame: the frame time around the mod's start is as with the mod's `load()`
   calls removed.
