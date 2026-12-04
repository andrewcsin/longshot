/* (longshot) The builder's sound (docs/dev/reference/audio.md, "The builder plays the sound"): the shared block the builder
   hands the game at its start (LONGSHOT_AUDIO_BLOCK: Linux "<fd>", a memory file; Windows "<mapping>", a section
   handle), through which the game's finished PCM reaches the builder, which plays it on the real device, and a
   microphone's sound comes back. The game then opens no sound device and talks to no sound server: its sandbox has
   none (build_core::sandbox_linux's rules without /dev/snd, PulseAudio or PipeWire; Windows: no WASAPI in the game).

   The game mixes as before (host/nn_audio.c renderer_main, its own clock); each 5 ms frame goes into the output ring
   instead of waveOut. The builder (build_core::audio_block) pulls from the ring in its device's callback and publishes
   what the game paces and routes by: how far it read, its device's channels, which device it opened (the Output device
   row's), the devices there are (the rows' lists), and a heartbeat. No block, a builder that does not serve sound (no
   SDL3), or one that stops answering: the game opens its own output as before, and says so in its log.

   The layout is build_core::audio_block's (the same numbers there; a test compares them). Every field is one writer's:
   the game's half the game writes, the builder's half the builder writes. The builder trusts nothing the game wrote. */
#pragma once
#include <stdint.h>

#define HOS_AUDIO_BLOCK_ENV "LONGSHOT_AUDIO_BLOCK"
#define HOS_AUDIO_BLOCK_SIZE 327680
#define HOS_AUDIO_BLOCK_VERSION 1
#define HOS_AUDIO_OUT_FRAMES 4800      /* the output ring: 100 ms at 48 kHz (waveOut's 10 blocks of 10 ms before) */
#define HOS_AUDIO_OUT_MAX_CH 6
#define HOS_AUDIO_OUT_AT 16384         /* its samples: HOS_AUDIO_OUT_FRAMES * channels int16 */
#define HOS_AUDIO_MIC_AT 77824         /* the microphone's ring: bytes in the format the game asked for */
#define HOS_AUDIO_MIC_BYTES 65536
#define HOS_AUDIO_LIST_MAX 16
#define HOS_AUDIO_ID_CAP 192
#define HOS_AUDIO_NAME_CAP 128
#define HOS_AUDIO_OUT_LIST_AT 143360   /* HosAudioDevice[HOS_AUDIO_LIST_MAX]: the outputs */
#define HOS_AUDIO_MIC_LIST_AT 151552   /* the microphones */
/* (longshot) The side streams: a DualSense's speaker and its HD rumble (host/pad_speaker.c, host/rumble_renhdrum.c), four
   float channels each to the pad's own sound card, through the builder as the main output is */
#define HOS_AUDIO_AUX_SLOTS 2
#define HOS_AUDIO_AUX_FRAMES 4800
#define HOS_AUDIO_AUX_MAX_CH 4
#define HOS_AUDIO_AUX_AT 163840        /* slot k at + k * HOS_AUDIO_AUX_STRIDE: frames * channels float */
#define HOS_AUDIO_AUX_STRIDE 81920

enum { HOS_AUDIO_SERVING = 1, HOS_AUDIO_NO_LIBRARY = 2 };   /* builder_state */

typedef struct {
    char id[HOS_AUDIO_ID_CAP];       /* outputs "sdl:<driver>:<name>" (host/hos_sdl.c's ids); a microphone's unused */
    char name[HOS_AUDIO_NAME_CAP];
    uint32_t token;                  /* the builder's number for it (a microphone's open asks by it) */
    uint32_t channels;               /* an output's speakers as the builder counts them: 2, or 6 and more for 5.1 */
    uint8_t container[16];           /* (Windows) its device container: a pad's own sound card is found by it; 0 none */
} HosAudioDevice;

typedef struct {                     /* a side stream's: the game's half */
    uint32_t seq, open, token, channels;   /* token: the output's index in the list */
    uint64_t write;                  /* frames written, ever */
    uint32_t frames, pad;            /* the device buffer asked (0: the default) */
} HosAudioAuxGame;
typedef struct {                     /* the builder's half */
    uint32_t served, state;          /* 1 playing */
    uint64_t read;
} HosAudioAuxBuilder;

typedef struct {
    char magic[8];                   /* 0: "LSAUDIO1", the builder's */
    uint32_t version, builder_state; /* 8 */
    uint8_t pad0[48];
    /* ---- the game's: 64 ---- */
    uint32_t attached;               /* 64: 1 once mapped */
    uint32_t out_seq;                /* 68: bumped by each open or close the game asks (the fields below read then) */
    uint32_t out_open;               /* 72: 1 play, 0 closed */
    uint32_t out_channels;           /* 76: 1 to 6, the frames' */
    uint64_t out_write;              /* 80: frames written, ever (the ring's place: modulo HOS_AUDIO_OUT_FRAMES) */
    uint32_t out_mute;               /* 88: HOS_AUDIO_MUTE: played at volume 0 */
    uint32_t mic_seq;                /* 92: bumped by each open or close of the microphone */
    uint32_t mic_open, mic_rate, mic_channels, mic_format;   /* 96: the format, SDL's numbers (0x8010 S16 ...) */
    uint64_t mic_read;               /* 112: the microphone's bytes read, ever */
    uint32_t lists_ask;              /* 120: bumped to have the lists made again */
    uint32_t mic_token;              /* 124: the microphone wanted (0: the default) */
    char out_want[HOS_AUDIO_ID_CAP]; /* 128: the output wanted ("": the default) */
    HosAudioAuxGame aux[HOS_AUDIO_AUX_SLOTS];   /* 320 */
    uint8_t pad1[1024 - 320 - HOS_AUDIO_AUX_SLOTS * 32];
    /* ---- the builder's: 1024 ---- */
    uint64_t heartbeat;              /* 1024: moves every 50 ms while the builder serves */
    uint64_t out_read;               /* 1032: frames played, ever */
    uint32_t out_served;             /* 1040: the out_seq last done */
    uint32_t out_state;              /* 1044: HOS_OUTPUT_* (audio_output_devices.h) of the device opened */
    uint32_t out_dev_channels, out_dev_rate;   /* 1048 */
    uint32_t underruns, overruns;    /* 1056: frames the device wanted and the ring did not have; resyncs */
    uint64_t mic_write;              /* 1064: the microphone's bytes written, ever */
    uint32_t mic_served, mic_state;  /* 1072: the mic_seq last done; 1 recording, 0 none (silence) */
    uint32_t lists_seq;              /* 1080: bumped once the lists below are whole */
    uint32_t out_count, mic_count;   /* 1084 */
    uint32_t default_channels;       /* 1092: the default output's speakers */
    HosAudioAuxBuilder aux_b[HOS_AUDIO_AUX_SLOTS];   /* 1096 */
} HosAudioBlockHead;

#ifdef __cplusplus
extern "C" {
#endif
/* Whether the builder plays the sound: the block mapped (at the first call), serving, and answering. 0 for the rest of
   the run once it stopped answering (hos_audio_broker_off). */
int hos_audio_broker_on(void);
void hos_audio_broker_off(const char *why);   /* (logged: the game's own sound from now on) */
int hos_audio_broker_alive(void);             /* the heartbeat moved in the last 2 s */
/* Output. open: the device `want` ("" default) at `channels`; HOS_OUTPUT_* flags of what opened, -1 no answer (then
   off). write: `frames` of `channels` int16 into the ring: 0 when it has no room (the device behind). */
int hos_audio_broker_out_open(int channels, const char *want, int mute);
void hos_audio_broker_out_close(void);
int hos_audio_broker_out_write(const int16_t *pcm, int frames, int channels);
int hos_audio_broker_out_state(void);
int hos_audio_broker_out_channels(const char *want);   /* the speakers of `want` or the default; 2 unknown */
/* The outputs' list (the Output device row): as host/hos_sdl.c's hos_sdl_output_*. */
int hos_audio_broker_output_count(void);
int hos_audio_broker_output_info(int index, char *id, int id_capacity, char *name, int name_capacity);
int hos_audio_broker_output_resolve(const char *id);
/* Microphones: as host/hos_sdl.h's hos_sdl_mic_*; one open at a time. */
int hos_audio_broker_mic_list(uint32_t *ids, char (*names)[128], int max);
void *hos_audio_broker_mic_open(uint32_t id, int freq, int channels, uint16_t sdl_format);
int hos_audio_broker_mic_available(void *mic);
int hos_audio_broker_mic_read(void *mic, void *dst, int bytes);
void hos_audio_broker_mic_clear(void *mic);
void hos_audio_broker_mic_close(void *mic);
int hos_audio_broker_mic_is(void *mic);
/* The side streams: as host/hos_sdl.h's hos_sdl_audio_open on the output `index` of the builder's list, the game's pull
   called from a thread of the broker's ahead of the device; NULL when none is free */
void *hos_audio_broker_aux_open(int index, int freq, int channels, int frames,
                                void (*pull)(void *user, uint8_t *out, int len), void *user);
void hos_audio_broker_aux_close(void *aux);
int hos_audio_broker_aux_alive(void *aux);
int hos_audio_broker_aux_is(void *aux);
int hos_audio_broker_output_channels(int index);
/* (Windows) the output whose device container is `container`: its index, -1 none or more than one */
int hos_audio_broker_output_of_container(const uint8_t container[16]);
/* HOS_AUDIO_DEVICE's value as the builder's list knows it (an id or a name): the id, NULL when none */
const char *hos_audio_broker_output_named(const char *id_or_name);   /* whether a handle is the builder's */
#ifdef __cplusplus
}
#endif
