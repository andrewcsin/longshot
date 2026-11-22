/* The mods' sounds below the API (Modding API: longshot/audio): their decoding, their voices and the mods' bus, mixed into
   the game's output after the game's own mix. host/modapi/audio.c is the API's half (the services, and each placed voice's
   volume and side from the camera every frame); host/nn_audio.c's mixer thread calls modaudio_mix. assets/modding/docs/audio.md
   is the guide, docs/dev/reference/mods-audio.md how it fits.

   Three threads touch it, under one lock that is held only for a few table entries at a time (never across a decode or a
   file read): the game's main thread (the API, at the acquire phase), the decoding thread (made at the first load, one for
   every mod), and the mixer thread (every 5 ms, 240 frames at 48 kHz). With no voice of any mod, modaudio_mix is one
   atomic load (docs/dev/reference/parity-gates.md, gate 5).

   Plain C with no interpreter in it: tests/modaudio_test.c compiles it alone, with the decoder. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MODAUDIO_RATE 48000                          /* the output's rate: host/nn_audio.c's */
#define MODAUDIO_SOUNDS_PER_MOD 64                   /* sounds a mod holds at once (loaded, not released) */
#define MODAUDIO_VOICES_PER_MOD 32                   /* voices a mod has playing (or waiting for their sound) at once */
#define MODAUDIO_BYTES_PER_MOD ((size_t)32 << 20)    /* decoded sound a mod holds: 16-bit samples */
#define MODAUDIO_FILE_MAX ((size_t)16 << 20)         /* one file's bytes */
#define MODAUDIO_SOUNDS 512                          /* every mod's together */
#define MODAUDIO_VOICES 128
#define MODAUDIO_OWNERS 64                           /* mods that used longshot/audio this run, at once */
#define MODAUDIO_QUEUE 64                            /* files waiting to be decoded, every mod's */
#define MODAUDIO_RATE_MIN 8000
#define MODAUDIO_RATE_MAX 192000
#define MODAUDIO_FRAMES_MAX 1024                     /* frames of one modaudio_mix call */
#define MODAUDIO_LIMIT 0.98f                         /* the bus's limiter: the peak it holds the sum under (-0.18 dBFS) */

/* A table entry by its slot (id, from 1) and its generation: what the API's handles carry. id 0 is none */
typedef struct { uint32_t id, gen; } ModAudioRef;

/* ---- decoding (any thread; pure) ---- */

/* Decoded sound: interleaved 16-bit samples, 1 or 2 channels, at its own rate */
typedef struct {
    int16_t *samples;     /* malloc'd */
    int64_t frames;
    int channels, rate;
} ModAudioPcm;
/* A WAV (PCM 8, 16, 24 or 32 bits, 32-bit float; WAVE_FORMAT_EXTENSIBLE of those) or Ogg Vorbis file's bytes decoded: 1, or
   0 with why. More than 2 channels are mixed down to 2. A result past max_bytes is refused before it is decoded */
int modaudio_decode(const uint8_t *data, size_t len, size_t max_bytes, ModAudioPcm *out, char *why, size_t why_cap);
/* The bytes a decoded sound takes */
size_t modaudio_pcm_bytes(const ModAudioPcm *p);

/* ---- the mods (the main thread, but modaudio_volume: any thread) ---- */

/* The mod's entry, found or made: 1, or 0 when MODAUDIO_OWNERS mods hold one. volume is its Sound volume as a gain, 0 to 1 */
int modaudio_owner(const char *mod, double volume, ModAudioRef *out);
/* The mod's entry when it has one: 1, else 0 (nothing made) */
int modaudio_owner_find(const char *mod, ModAudioRef *out);
/* Everything of the mod's given back: its voices stopped at once, its sounds' memory freed, its decodes dropped */
void modaudio_owner_gone(const char *mod);
/* Its Sound volume (the Mods tab's row) changed: a gain, 0 to 1, from the next audio frame. Nothing for a mod with no entry */
void modaudio_volume(const char *mod, double volume);
/* What a mod holds now: sounds, voices, decoded bytes (for its limits and the tests). 0 when no entry */
int modaudio_usage(ModAudioRef owner, int *sounds, int *voices, size_t *bytes);

/* ---- sounds ---- */

enum { MODAUDIO_LOADING, MODAUDIO_READY, MODAUDIO_FAILED };
/* A file of the mod's folder (root, and rel '/'-separated inside it: host/modapi/loader.c modrt_read_file reads it on the
   decoding thread) queued for decoding: 1 with the sound, or 0 with why (the mod's limit of sounds, the table or the queue
   full). Its state is MODAUDIO_LOADING until the decoding thread is done */
int modaudio_load(ModAudioRef owner, const char *root, const char *rel, ModAudioRef *sound, char *why, size_t why_cap);
/* Its state (MODAUDIO_*), its length in seconds when ready (else 0), and why it failed ("" else): -1 when the sound is
   released (or its mod gone) */
int modaudio_sound_state(ModAudioRef sound, double *seconds, char *why, size_t why_cap);
/* Released: its voices stop, its memory is freed (now, or when its decode ends). Nothing when it was released before */
void modaudio_sound_release(ModAudioRef sound);

/* ---- voices ---- */

typedef struct {
    double volume;        /* 0 to 2 */
    double pan;           /* -1 to 1 */
    double pitch;         /* 0.25 to 4 */
    int loop;
    int placed;           /* placed in the world: modaudio_voice_place gives its gain and side each frame (1 and 0 until) */
} ModAudioPlay;
/* A voice of the sound: 1 with it, 0 with why (the mod's limit of voices, or every mod's), -1 when the sound is released. A
   sound that is loading gets a voice that waits for it; one that failed, a voice that has ended (1, with *voice ended) */
int modaudio_play(ModAudioRef sound, const ModAudioPlay *p, ModAudioRef *voice, char *why, size_t why_cap);
/* 1 while it plays or waits for its sound, 0 once it has ended (by itself, stopped, its sound released, its mod gone) */
int modaudio_voice_playing(ModAudioRef voice);
/* Stopped with a fade over one audio frame. 0 when it had ended */
int modaudio_voice_stop(ModAudioRef voice);
enum { MODAUDIO_SET_VOLUME, MODAUDIO_SET_PAN, MODAUDIO_SET_PITCH };
/* One of its parameters changed (ramped over the next audio frame): 1, or 0 when it has ended */
int modaudio_voice_set(ModAudioRef voice, int what, double value);
/* A placed voice's gain (0 to 1) and side (-1 to 1) from where it is (audio.c, each frame): 1, or 0 when it has ended.
   placed 1 makes a voice of play() a placed one */
int modaudio_voice_place(ModAudioRef voice, double gain, double pan);

/* Where a sound at `at` is heard from a camera at eye looking at target (metres; y is up): its gain, 1 up to near_m metres
   from the eye, falling as near_m / distance beyond it and to 0 at far_m (faded over the last quarter before it), and its side,
   the sine of its angle off the view to the right (-1 left, 1 right; 0 straight ahead or behind, or on the eye) */
void modaudio_spatial(const double eye[3], const double target[3], const double at[3], double near_m, double far_m,
                      double *gain, double *pan);

/* ---- the output (the mixer thread) ---- */

/* The mods' voices mixed into the game's frames (interleaved 16-bit, 2 or 6 channels: the mods' bus goes to the first two),
   through the bus's limiter (fast attack, ~50 ms release, the sum held under MODAUDIO_LIMIT): the game's own samples are
   only scaled while the sum would pass it. With no voice, and the limiter at rest, one atomic load and nothing else */
void modaudio_mix(int16_t *pcm, int frames, int channels);

/* ---- tests ---- */
/* 1 when no file is queued or being decoded */
int modaudio_idle(void);
/* Everything back to the start (no owner, no sound, no voice; the decoding thread kept) */
void modaudio_reset(void);

#ifdef __cplusplus
}
#endif
