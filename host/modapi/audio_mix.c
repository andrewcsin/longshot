/* The mods' sounds below the API: decoding (WAV here, Ogg Vorbis by stb_vorbis, third_party/stb_vorbis), the table of
   sounds and voices, the decoding thread, and the mods' bus mixed into the game's output (host/modapi/audio_mix.h says
   who calls what, and on which thread).

     the decoding thread  "lsmod-audio", made at a mod's first load (CreateThread: Windows', or host/posix's on Linux;
                          never with no mod playing sounds: parity gate 5). It takes one queued
                          file at a time, reads it (modrt_read_file: inside the mod's folder, no link), decodes it with
                          no lock held, then takes the lock to hand the samples to the sound, charging the mod's bytes:
                          a sound released meanwhile, or of a mod gone, gets nothing (its samples freed there).
     the mixer thread     host/nn_audio.c renderer_main, after the game's frame is rendered and before the player's
                          Volume: modaudio_mix adds each voice (resampled from its sound's rate by its pitch, linear,
                          its gains ramped over the frame so a change does not click) to the mods' bus, then puts the
                          bus and the game's frame through one limiter into the game's frame. The bus goes to the first
                          two channels (left and right of 5.1 too).
     the main thread      the API (host/modapi/audio.c): loads, plays, a voice's parameters, its place each frame.

   One SRW lock for every table, held for a few entries at a time. A voice that ends by itself is freed by the mixer (its
   entry only: nothing is allocated or freed on the mixer thread), and its handle answers "ended" from then on: an entry is
   only taken again with a new generation, so an old handle never reaches a new voice. */
#include <windows.h>   /* (Windows' own, or host/posix's on Linux: SRWLOCK, CONDITION_VARIABLE, CreateThread) */

#include "audio_mix.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c"   /* (third_party/stb_vorbis, on the include path: nx2/build.py STB_VORBIS_HOST) */

/* the host's (host/modapi/modrt_internal.h, and host/modapi/loader.c), declared here so this file needs no interpreter */
void hos_log_at(int level, const char *fmt, ...);
char *modrt_read_file(const char *root, const char *rel, size_t max, size_t *len, char *why, size_t why_cap);
enum { AUDIO_LOG_WARN = 1, AUDIO_LOG_INFO = 2 };   /* (modrt_internal.h's MODRT_LOG_WARN, MODRT_LOG_INFO) */

static void say(char *why, size_t cap, const char *fmt, ...) {
    if (!why || !cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, cap, fmt, ap);
    va_end(ap);
}

/* ---- decoding ---------------------------------------------------------------------------------------------------- */

size_t modaudio_pcm_bytes(const ModAudioPcm *p) { return (size_t)p->frames * (size_t)p->channels * sizeof(int16_t); }

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static int16_t to16(float x) {
    x *= 32767.0f;
    if (!(x == x)) return 0;
    if (x > 32767.0f) return 32767;
    if (x < -32768.0f) return -32768;
    return (int16_t)lrintf(x);
}

/* One sample of a WAV's frame as -1..1 */
static float wav_sample(const uint8_t *p, int bits, int is_float) {
    if (is_float) {
        float f;
        uint32_t u = le32(p);
        memcpy(&f, &u, sizeof f);
        return f == f && f >= -4.0f && f <= 4.0f ? f : 0.0f;
    }
    switch (bits) {
    case 8: return ((int)p[0] - 128) / 128.0f;
    case 16: return (int16_t)le16(p) / 32768.0f;
    case 24: return (float)((int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8) / 8388608.0f;
    default: return (float)((double)(int32_t)le32(p) / 2147483648.0);
    }
}

/* A frame of n channels down to the 2 kept: even channels to the left, odd to the right, the third (a 5.1's centre) to
   both at -3 dB, the fourth (its LFE) left out */
static void down_to_two(const float *in, int n, float *l, float *r) {
    float a = 0, b = 0;
    for (int c = 0; c < n; c++) {
        if (c == 3 && n >= 6) continue;
        if (c == 2 && n >= 3) {
            a += in[c] * 0.7071f, b += in[c] * 0.7071f;
            continue;
        }
        if (c & 1) b += c < 2 ? in[c] : in[c] * 0.7071f;
        else a += c < 2 ? in[c] : in[c] * 0.7071f;
    }
    *l = a, *r = b;
}

static int decode_wav(const uint8_t *d, size_t len, size_t max_bytes, ModAudioPcm *out, char *why, size_t cap) {
    if (len < 12 || memcmp(d + 8, "WAVE", 4)) return say(why, cap, "not a WAV file (no WAVE header)"), 0;
    const uint8_t *fmt = NULL, *data = NULL;
    size_t fmt_len = 0, data_len = 0;
    for (size_t at = 12; at + 8 <= len;) {
        const uint32_t n = le32(d + at + 4);
        const size_t body = at + 8, have = len - body < n ? len - body : n;   /* (a data chunk cut short: what is there) */
        if (!memcmp(d + at, "fmt ", 4) && !fmt) fmt = d + body, fmt_len = have;
        else if (!memcmp(d + at, "data", 4) && !data) data = d + body, data_len = have;
        if (n > len - body) break;
        at = body + n + (n & 1);
    }
    if (!fmt || fmt_len < 16) return say(why, cap, "a WAV file with no format chunk"), 0;
    if (!data) return say(why, cap, "a WAV file with no data chunk"), 0;
    int tag = le16(fmt);
    const int channels = le16(fmt + 2), bits = le16(fmt + 14), align = le16(fmt + 12);
    const uint32_t rate = le32(fmt + 4);
    if (tag == 0xFFFE) {   /* WAVE_FORMAT_EXTENSIBLE: the sub format's first two bytes are the tag */
        if (fmt_len < 40) return say(why, cap, "a WAV file whose extensible format chunk is cut short"), 0;
        tag = le16(fmt + 24);
    }
    const int is_float = tag == 3;
    if (tag != 1 && tag != 3)
        return say(why, cap, "a WAV file of format %d: only PCM (1) and 32-bit float (3) are read (not ADPCM, not mp3)", tag), 0;
    if (is_float ? bits != 32 : (bits != 8 && bits != 16 && bits != 24 && bits != 32))
        return say(why, cap, "a WAV file of %d-bit %s samples: 8, 16, 24 or 32-bit PCM, or 32-bit float", bits,
                   is_float ? "float" : "PCM"), 0;
    if (channels < 1 || channels > 8) return say(why, cap, "a WAV file of %d channels: 1 to 8", channels), 0;
    if (rate < MODAUDIO_RATE_MIN || rate > MODAUDIO_RATE_MAX)
        return say(why, cap, "a WAV file at %u Hz: %d to %d", rate, MODAUDIO_RATE_MIN, MODAUDIO_RATE_MAX), 0;
    const int width = bits / 8;
    if (align != width * channels) return say(why, cap, "a WAV file whose block align (%d) is not its frame's size", align), 0;
    const int keep = channels > 2 ? 2 : channels;
    const int64_t frames = (int64_t)(data_len / (size_t)align);
    if (frames <= 0) return say(why, cap, "a WAV file with no samples"), 0;
    if ((uint64_t)frames * (uint64_t)keep * 2u > max_bytes)
        return say(why, cap, "it decodes to %llu bytes, more than the %llu the mod has left of its %d MB",
                   (unsigned long long)frames * keep * 2u, (unsigned long long)max_bytes,
                   (int)(MODAUDIO_BYTES_PER_MOD >> 20)), 0;
    int16_t *s = (int16_t *)malloc((size_t)frames * (size_t)keep * sizeof *s);
    if (!s) return say(why, cap, "out of memory"), 0;
    float in[8];
    for (int64_t f = 0; f < frames; f++) {
        const uint8_t *p = data + (size_t)f * (size_t)align;
        for (int c = 0; c < channels; c++) in[c] = wav_sample(p + c * width, bits, is_float);
        if (keep == 1) {
            s[f] = to16(in[0]);
        } else if (channels == 2) {
            s[2 * f] = to16(in[0]), s[2 * f + 1] = to16(in[1]);
        } else {
            float l, r;
            down_to_two(in, channels, &l, &r);
            s[2 * f] = to16(l), s[2 * f + 1] = to16(r);
        }
    }
    *out = (ModAudioPcm){s, frames, keep, (int)rate};
    return 1;
}

static int decode_ogg(const uint8_t *d, size_t len, size_t max_bytes, ModAudioPcm *out, char *why, size_t cap) {
    int err = 0;
    stb_vorbis *v = stb_vorbis_open_memory(d, (int)len, &err, NULL);
    if (!v) return say(why, cap, "not an Ogg Vorbis file it can read (stb_vorbis error %d)", err), 0;
    const stb_vorbis_info info = stb_vorbis_get_info(v);
    if (info.channels < 1 || info.sample_rate < MODAUDIO_RATE_MIN || info.sample_rate > MODAUDIO_RATE_MAX) {
        stb_vorbis_close(v);
        return say(why, cap, "an Ogg Vorbis file of %d channels at %u Hz: 1 or more channels, %d to %d Hz", info.channels,
                   info.sample_rate, MODAUDIO_RATE_MIN, MODAUDIO_RATE_MAX), 0;
    }
    const int keep = info.channels > 2 ? 2 : info.channels;
    const uint64_t told = stb_vorbis_stream_length_in_samples(v);   /* (from the last page: 0 when it cannot say) */
    if (told * (uint64_t)keep * 2u > max_bytes) {
        stb_vorbis_close(v);
        return say(why, cap, "it decodes to %llu bytes, more than the %llu the mod has left of its %d MB",
                   (unsigned long long)told * keep * 2u, (unsigned long long)max_bytes,
                   (int)(MODAUDIO_BYTES_PER_MOD >> 20)), 0;
    }
    size_t capf = told ? (size_t)told : 48000, frames = 0;
    int16_t *s = (int16_t *)malloc(capf * (size_t)keep * sizeof *s);
    for (;;) {
        if (!s) break;
        if (frames == capf) {   /* (the last page said less than there is: grow, within the mod's bytes) */
            const size_t more = capf * 2;
            if ((uint64_t)more * (uint64_t)keep * 2u > max_bytes && (uint64_t)(frames + 4096) * keep * 2u > max_bytes) {
                free(s), stb_vorbis_close(v);
                return say(why, cap, "it decodes to more than the %llu bytes the mod has left of its %d MB",
                           (unsigned long long)max_bytes, (int)(MODAUDIO_BYTES_PER_MOD >> 20)), 0;
            }
            int16_t *t = (int16_t *)realloc(s, more * (size_t)keep * sizeof *s);
            if (!t) {
                free(s), s = NULL;
                break;
            }
            s = t, capf = more;
        }
        const size_t room = capf - frames;
        const int want = room > 4096 ? 4096 : (int)room;
        const int got = stb_vorbis_get_samples_short_interleaved(v, keep, s + frames * (size_t)keep, want * keep);
        if (got <= 0) break;
        frames += (size_t)got;
    }
    const int bad = stb_vorbis_get_error(v);
    stb_vorbis_close(v);
    if (!s) return say(why, cap, "out of memory"), 0;
    if (!frames) {
        free(s);
        return say(why, cap, "an Ogg Vorbis file with no samples (stb_vorbis error %d)", bad), 0;
    }
    if ((uint64_t)frames * (uint64_t)keep * 2u > max_bytes) {
        free(s);
        return say(why, cap, "it decodes to more than the %llu bytes the mod has left of its %d MB",
                   (unsigned long long)max_bytes, (int)(MODAUDIO_BYTES_PER_MOD >> 20)), 0;
    }
    *out = (ModAudioPcm){s, (int64_t)frames, keep, (int)info.sample_rate};
    return 1;
}

int modaudio_decode(const uint8_t *data, size_t len, size_t max_bytes, ModAudioPcm *out, char *why, size_t why_cap) {
    memset(out, 0, sizeof *out);
    if (len > MODAUDIO_FILE_MAX) return say(why, why_cap, "the file is over %d MB", (int)(MODAUDIO_FILE_MAX >> 20)), 0;
    if (len >= 12 && !memcmp(data, "RIFF", 4)) return decode_wav(data, len, max_bytes, out, why, why_cap);
    if (len >= 4 && !memcmp(data, "OggS", 4)) return decode_ogg(data, len, max_bytes, out, why, why_cap);
    return say(why, why_cap, "neither a WAV file (RIFF) nor an Ogg Vorbis file (OggS)"), 0;
}

/* ---- the tables ---------------------------------------------------------------------------------------------------- */

typedef struct {
    int used;
    uint32_t gen;
    char mod[136];
    uint32_t volume;      /* its Sound volume as a gain, in 1/65536ths (__atomic: the menu's thread sets it) */
    size_t bytes;         /* decoded bytes its sounds hold */
    int sounds, voices;
} Owner;

typedef struct {
    int used;
    uint32_t gen;
    int owner;            /* its owner's slot */
    int state;            /* MODAUDIO_* */
    int16_t *pcm;
    int64_t frames;
    int channels, rate;
    size_t bytes;
    char path[96];        /* (for the log) */
    char why[200];
} Sound;

enum { V_FREE, V_WAITING, V_PLAYING, V_FADING };
typedef struct {
    int state;
    uint32_t gen;
    int owner, sound;
    uint32_t sound_gen;
    double pos;           /* in the sound's frames */
    float volume, pan, pitch;
    int loop, placed;
    float place_gain, place_pan;
    float cur[2];         /* the gains the last frame ended at */
    int fresh;            /* no frame yet: no ramp from silence */
} Voice;

typedef struct {
    int sound, owner;
    uint32_t sound_gen, owner_gen;
    char *root, *rel;
} Job;

static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE work = CONDITION_VARIABLE_INIT;
static Owner owners[MODAUDIO_OWNERS];
static Sound sounds[MODAUDIO_SOUNDS];
static Voice voices[MODAUDIO_VOICES];
static Job queue[MODAUDIO_QUEUE];
static int qhead, qcount, decoding;
static int thread_made;
static int live;          /* voices not free (__atomic: the mixer's gate) */
static uint32_t next_gen;

static uint32_t gen_next(void) {
    if (!++next_gen) ++next_gen;
    return next_gen;
}

static Owner *owner_of(ModAudioRef r) {
    if (!r.id || r.id > MODAUDIO_OWNERS) return NULL;
    Owner *o = &owners[r.id - 1];
    return o->used && o->gen == r.gen ? o : NULL;
}
static Sound *sound_of(ModAudioRef r) {
    if (!r.id || r.id > MODAUDIO_SOUNDS) return NULL;
    Sound *s = &sounds[r.id - 1];
    return s->used && s->gen == r.gen ? s : NULL;
}
static Voice *voice_of(ModAudioRef r) {
    if (!r.id || r.id > MODAUDIO_VOICES) return NULL;
    Voice *v = &voices[r.id - 1];
    return v->state != V_FREE && v->gen == r.gen ? v : NULL;
}

/* (under the lock) a voice's entry freed; its owner's count down */
static void voice_free(Voice *v) {
    if (v->state == V_FREE) return;
    if (v->owner >= 0 && owners[v->owner].used && owners[v->owner].voices > 0) owners[v->owner].voices--;
    v->state = V_FREE;
    __atomic_sub_fetch(&live, 1, __ATOMIC_RELEASE);
}

/* (under the lock) a sound's entry freed, its voices with it; its samples handed back to free outside the lock */
static int16_t *sound_free(Sound *s) {
    const int k = (int)(s - sounds);
    for (int i = 0; i < MODAUDIO_VOICES; i++)
        if (voices[i].state != V_FREE && voices[i].sound == k) voice_free(&voices[i]);
    Owner *o = &owners[s->owner];
    if (o->used) {
        o->bytes -= s->bytes <= o->bytes ? s->bytes : o->bytes;
        if (o->sounds > 0) o->sounds--;
    }
    int16_t *pcm = s->pcm;
    memset(s, 0, sizeof *s);
    return pcm;
}

/* ---- the decoding thread ------------------------------------------------------------------------------------------- */

static DWORD WINAPI decode_main(void *arg) {
    (void)arg;
    SetThreadDescription(GetCurrentThread(), L"lsmod-audio");   /* (the mod system's threads: lsmod-*, parity gate 5) */
    for (;;) {
        AcquireSRWLockExclusive(&lock);
        while (!qcount) SleepConditionVariableSRW(&work, &lock, INFINITE, 0);
        Job j = queue[qhead];
        qhead = (qhead + 1) % MODAUDIO_QUEUE, qcount--;
        decoding = 1;
        /* (what the mod has left of its bytes now: a decode past it is refused before its samples are made) */
        const Owner *o = &owners[j.owner];
        const size_t left = o->used && o->gen == j.owner_gen && o->bytes < MODAUDIO_BYTES_PER_MOD
                                ? MODAUDIO_BYTES_PER_MOD - o->bytes : 0;
        const Sound *sn = &sounds[j.sound];
        const int wanted = sn->used && sn->gen == j.sound_gen;
        ReleaseSRWLockExclusive(&lock);

        char why[200] = "";
        ModAudioPcm pcm = {0};
        int ok = 0;
        if (wanted) {
            size_t len = 0;
            char *data = modrt_read_file(j.root, j.rel, MODAUDIO_FILE_MAX, &len, why, sizeof why);
            if (data) ok = modaudio_decode((const uint8_t *)data, len, left, &pcm, why, sizeof why);
            free(data);
        }
        char mod[136] = "";
        AcquireSRWLockExclusive(&lock);
        Sound *s = &sounds[j.sound];
        Owner *ow = &owners[j.owner];
        int16_t *drop = NULL;
        if (!s->used || s->gen != j.sound_gen || !ow->used || ow->gen != j.owner_gen) {
            drop = pcm.samples;   /* (released, or its mod gone, while it was decoded) */
        } else if (!ok) {
            s->state = MODAUDIO_FAILED;
            snprintf(s->why, sizeof s->why, "%s", why);
            snprintf(mod, sizeof mod, "%s", ow->mod);
        } else if (ow->bytes + modaudio_pcm_bytes(&pcm) > MODAUDIO_BYTES_PER_MOD) {   /* (another of its sounds came first) */
            drop = pcm.samples;
            s->state = MODAUDIO_FAILED;
            snprintf(s->why, sizeof s->why, "the mod holds %d MB of decoded sound already", (int)(MODAUDIO_BYTES_PER_MOD >> 20));
            snprintf(why, sizeof why, "%s", s->why);
            snprintf(mod, sizeof mod, "%s", ow->mod);
        } else {
            s->pcm = pcm.samples, s->frames = pcm.frames, s->channels = pcm.channels, s->rate = pcm.rate;
            s->bytes = modaudio_pcm_bytes(&pcm);
            ow->bytes += s->bytes;
            s->state = MODAUDIO_READY;
        }
        decoding = 0;
        ReleaseSRWLockExclusive(&lock);
        free(drop);
        if (mod[0]) hos_log_at(AUDIO_LOG_WARN, "mods: %s: longshot/audio: %s: %s", mod, j.rel, why);
        free(j.root), free(j.rel);
    }
    return 0;
}

/* ---- the mods ------------------------------------------------------------------------------------------------------ */

static uint32_t clamp_gain(double v) { return !(v >= 0) ? 0u : v > 1 ? 65536u : (uint32_t)lrint(v * 65536.0); }

int modaudio_owner(const char *mod, double volume, ModAudioRef *out) {
    AcquireSRWLockExclusive(&lock);
    int free_at = -1;
    for (int i = 0; i < MODAUDIO_OWNERS; i++) {
        if (owners[i].used && !strcmp(owners[i].mod, mod)) {
            *out = (ModAudioRef){(uint32_t)i + 1, owners[i].gen};
            ReleaseSRWLockExclusive(&lock);
            return 1;
        }
        if (!owners[i].used && free_at < 0) free_at = i;
    }
    if (free_at >= 0) {
        Owner *o = &owners[free_at];
        memset(o, 0, sizeof *o);
        o->used = 1, o->gen = gen_next();
        snprintf(o->mod, sizeof o->mod, "%s", mod);
        __atomic_store_n(&o->volume, clamp_gain(volume), __ATOMIC_RELAXED);
        *out = (ModAudioRef){(uint32_t)free_at + 1, o->gen};
    }
    ReleaseSRWLockExclusive(&lock);
    return free_at >= 0;
}

int modaudio_owner_find(const char *mod, ModAudioRef *out) {
    AcquireSRWLockExclusive(&lock);
    int found = 0;
    for (int i = 0; i < MODAUDIO_OWNERS && !found; i++)
        if (owners[i].used && !strcmp(owners[i].mod, mod)) *out = (ModAudioRef){(uint32_t)i + 1, owners[i].gen}, found = 1;
    ReleaseSRWLockExclusive(&lock);
    return found;
}

void modaudio_owner_gone(const char *mod) {
    int16_t *drop[MODAUDIO_SOUNDS];
    int n = 0;
    AcquireSRWLockExclusive(&lock);
    for (int i = 0; i < MODAUDIO_OWNERS; i++) {
        if (!owners[i].used || strcmp(owners[i].mod, mod)) continue;
        for (int k = 0; k < MODAUDIO_VOICES; k++)
            if (voices[k].state != V_FREE && voices[k].owner == i) voice_free(&voices[k]);
        for (int k = 0; k < MODAUDIO_SOUNDS; k++)
            if (sounds[k].used && sounds[k].owner == i) drop[n++] = sound_free(&sounds[k]);
        owners[i].used = 0;   /* (its queued decodes find no owner of their generation: their samples are dropped) */
    }
    ReleaseSRWLockExclusive(&lock);
    for (int i = 0; i < n; i++) free(drop[i]);
}

void modaudio_volume(const char *mod, double volume) {
    AcquireSRWLockExclusive(&lock);
    for (int i = 0; i < MODAUDIO_OWNERS; i++)
        if (owners[i].used && !strcmp(owners[i].mod, mod)) __atomic_store_n(&owners[i].volume, clamp_gain(volume), __ATOMIC_RELAXED);
    ReleaseSRWLockExclusive(&lock);
}

int modaudio_usage(ModAudioRef owner, int *nsounds, int *nvoices, size_t *bytes) {
    AcquireSRWLockExclusive(&lock);
    const Owner *o = owner_of(owner);
    if (o) *nsounds = o->sounds, *nvoices = o->voices, *bytes = o->bytes;
    ReleaseSRWLockExclusive(&lock);
    return o != NULL;
}

/* ---- sounds -------------------------------------------------------------------------------------------------------- */

int modaudio_load(ModAudioRef owner, const char *root, const char *rel, ModAudioRef *out, char *why, size_t why_cap) {
    char *r = strdup(root), *p = strdup(rel);
    if (!r || !p) {
        free(r), free(p);
        return say(why, why_cap, "out of memory"), 0;
    }
    AcquireSRWLockExclusive(&lock);
    Owner *o = owner_of(owner);
    int slot = -1, ok = 0;
    if (!o) say(why, why_cap, "the mod's audio is gone");
    else if (o->sounds >= MODAUDIO_SOUNDS_PER_MOD)
        say(why, why_cap, "a mod holds at most %d sounds at once: release one first", MODAUDIO_SOUNDS_PER_MOD);
    else if (qcount >= MODAUDIO_QUEUE)
        say(why, why_cap, "%d files wait to be decoded already (every mod's): load it a little later", MODAUDIO_QUEUE);
    else {
        for (int i = 0; i < MODAUDIO_SOUNDS && slot < 0; i++)
            if (!sounds[i].used) slot = i;
        if (slot < 0) say(why, why_cap, "the mods hold %d sounds together: no room for another", MODAUDIO_SOUNDS);
    }
    if (slot >= 0 && !thread_made) {
        HANDLE t = CreateThread(NULL, (SIZE_T)1 << 20, decode_main, NULL, 0, NULL);
        if (t) {
            CloseHandle(t);
            thread_made = 1;
        } else {
            say(why, why_cap, "the audio thread could not be started");
            slot = -1;
        }
    }
    if (slot >= 0) {
        Sound *s = &sounds[slot];
        memset(s, 0, sizeof *s);
        s->used = 1, s->gen = gen_next(), s->owner = (int)(o - owners), s->state = MODAUDIO_LOADING;
        snprintf(s->path, sizeof s->path, "%s", rel);
        o->sounds++;
        queue[(qhead + qcount) % MODAUDIO_QUEUE] = (Job){slot, s->owner, s->gen, o->gen, r, p};
        qcount++;
        WakeConditionVariable(&work);
        *out = (ModAudioRef){(uint32_t)slot + 1, s->gen};
        ok = 1;
    }
    ReleaseSRWLockExclusive(&lock);
    if (!ok) free(r), free(p);
    return ok;
}

int modaudio_sound_state(ModAudioRef sound, double *seconds, char *why, size_t why_cap) {
    AcquireSRWLockExclusive(&lock);
    const Sound *s = sound_of(sound);
    int st = -1;
    if (s) {
        st = s->state;
        if (seconds) *seconds = st == MODAUDIO_READY && s->rate > 0 ? (double)s->frames / s->rate : 0;
        say(why, why_cap, "%s", st == MODAUDIO_FAILED ? s->why : "");
    }
    ReleaseSRWLockExclusive(&lock);
    return st;
}

void modaudio_sound_release(ModAudioRef sound) {
    int16_t *drop = NULL;
    AcquireSRWLockExclusive(&lock);
    Sound *s = sound_of(sound);
    if (s) drop = sound_free(s);   /* (a decode under way finds a sound of another generation, and drops its samples) */
    ReleaseSRWLockExclusive(&lock);
    free(drop);
}

/* ---- voices -------------------------------------------------------------------------------------------------------- */

static float clampf(double v, double lo, double hi) { return (float)(!(v >= lo) ? lo : v > hi ? hi : v); }

int modaudio_play(ModAudioRef sound, const ModAudioPlay *p, ModAudioRef *out, char *why, size_t why_cap) {
    AcquireSRWLockExclusive(&lock);
    Sound *s = sound_of(sound);
    int r = -1;
    if (s) {
        Owner *o = &owners[s->owner];
        int slot = -1;
        if (s->state == MODAUDIO_FAILED) {
            /* (a voice that has ended: a generation no entry has) */
            *out = (ModAudioRef){1, gen_next()};
            r = 1;
        } else if (o->voices >= MODAUDIO_VOICES_PER_MOD) {
            say(why, why_cap, "a mod plays at most %d voices at once: stop one first", MODAUDIO_VOICES_PER_MOD);
            r = 0;
        } else {
            for (int i = 0; i < MODAUDIO_VOICES && slot < 0; i++)
                if (voices[i].state == V_FREE) slot = i;
            if (slot < 0) {
                say(why, why_cap, "the mods play %d voices together: no room for another", MODAUDIO_VOICES);
                r = 0;
            }
        }
        if (slot >= 0) {
            Voice *v = &voices[slot];
            memset(v, 0, sizeof *v);
            v->gen = gen_next(), v->owner = s->owner, v->sound = (int)(s - sounds), v->sound_gen = s->gen;
            v->volume = clampf(p->volume, 0, 2), v->pan = clampf(p->pan, -1, 1), v->pitch = clampf(p->pitch, 0.25, 4);
            v->loop = p->loop != 0, v->placed = p->placed != 0, v->place_gain = 1, v->place_pan = 0, v->fresh = 1;
            v->state = s->state == MODAUDIO_READY ? V_PLAYING : V_WAITING;
            o->voices++;
            __atomic_add_fetch(&live, 1, __ATOMIC_RELEASE);
            *out = (ModAudioRef){(uint32_t)slot + 1, v->gen};
            r = 1;
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

int modaudio_voice_playing(ModAudioRef voice) {
    AcquireSRWLockExclusive(&lock);
    const Voice *v = voice_of(voice);
    const int r = v && v->state != V_FADING;
    ReleaseSRWLockExclusive(&lock);
    return r;
}

int modaudio_voice_stop(ModAudioRef voice) {
    AcquireSRWLockExclusive(&lock);
    Voice *v = voice_of(voice);
    int r = v && v->state != V_FADING;
    if (r) {
        if (v->state == V_WAITING) voice_free(v);   /* (nothing heard yet: nothing to fade) */
        else v->state = V_FADING;
    }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

int modaudio_voice_set(ModAudioRef voice, int what, double value) {
    AcquireSRWLockExclusive(&lock);
    Voice *v = voice_of(voice);
    const int r = v && v->state != V_FADING;
    if (r) {
        if (what == MODAUDIO_SET_VOLUME) v->volume = clampf(value, 0, 2);
        else if (what == MODAUDIO_SET_PAN) v->pan = clampf(value, -1, 1);
        else if (what == MODAUDIO_SET_PITCH) v->pitch = clampf(value, 0.25, 4);
    }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

int modaudio_voice_place(ModAudioRef voice, double gain, double pan) {
    AcquireSRWLockExclusive(&lock);
    Voice *v = voice_of(voice);
    const int r = v && v->state != V_FADING;
    if (r) v->placed = 1, v->place_gain = clampf(gain, 0, 1), v->place_pan = clampf(pan, -1, 1);
    ReleaseSRWLockExclusive(&lock);
    return r;
}

void modaudio_spatial(const double eye[3], const double target[3], const double at[3], double near_m, double far_m,
                      double *gain, double *pan) {
    const double d[3] = {at[0] - eye[0], at[1] - eye[1], at[2] - eye[2]};
    const double dist = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(near_m > 0)) near_m = 0.1;
    if (!(far_m > near_m)) far_m = near_m * 2;
    /* the gain: 1 up to near_m, near_m / distance past it, faded to 0 over the last quarter of the way to far_m */
    double g = dist <= near_m ? 1.0 : near_m / dist;
    const double fade_from = far_m - (far_m - near_m) * 0.25;
    if (dist >= far_m) g = 0;
    else if (dist > fade_from) g *= (far_m - dist) / (far_m - fade_from);
    *gain = g;
    /* the side: right is forward x up (y up), flattened to the ground, so a camera looking down still pans */
    const double f[3] = {target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]};
    double rx = -f[2], rz = f[0];
    const double rl = sqrt(rx * rx + rz * rz);
    if (!(rl > 1e-9) || !(dist > 1e-6)) {
        *pan = 0;
        return;
    }
    rx /= rl, rz /= rl;
    double p = (d[0] * rx + d[2] * rz) / dist;
    *pan = p > 1 ? 1 : p < -1 ? -1 : p;
}

/* ---- the mixer ----------------------------------------------------------------------------------------------------- */

static float bus[2][MODAUDIO_FRAMES_MAX];
static float lim_env = 1.0f;   /* the limiter's gain (the mixer thread's own) */

/* The gains of a voice now: its volume, its mod's, its place's; its side by pan, its place's added. Mono: equal power,
   scaled so the middle is 1 on each side; stereo: a balance */
static void gains_of(const Voice *v, const Sound *s, float g[2]) {
    const float vol = v->state == V_FADING ? 0.0f
                      : v->volume * (float)__atomic_load_n(&owners[v->owner].volume, __ATOMIC_RELAXED) * (1.0f / 65536.0f) * (v->placed ? v->place_gain : 1.0f);
    float pan = v->pan + (v->placed ? v->place_pan : 0.0f);
    pan = pan > 1 ? 1 : pan < -1 ? -1 : pan;
    if (s->channels == 1) {
        const float t = (pan + 1.0f) * 0.78539816f;   /* (0 to pi/2) */
        float l = 1.41421356f * cosf(t), r = 1.41421356f * sinf(t);
        g[0] = vol * (l > 1 ? 1 : l), g[1] = vol * (r > 1 ? 1 : r);
    } else {
        g[0] = vol * (pan > 0 ? 1 - pan : 1), g[1] = vol * (pan < 0 ? 1 + pan : 1);
    }
}

/* (under the lock) one voice into the bus for frames; it ends at its sound's end unless it loops */
static void mix_voice(Voice *v, int frames) {
    Sound *s = &sounds[v->sound];
    if (!s->used || s->gen != v->sound_gen) {
        voice_free(v);
        return;
    }
    if (v->state == V_WAITING) {
        if (s->state == MODAUDIO_FAILED) voice_free(v);
        if (s->state != MODAUDIO_READY) return;
        v->state = V_PLAYING;
    }
    float want[2];
    gains_of(v, s, want);
    if (v->fresh) v->cur[0] = want[0], v->cur[1] = want[1], v->fresh = 0;
    const double step = (double)s->rate / MODAUDIO_RATE * v->pitch;
    const int ch = s->channels;
    const int64_t n = s->frames;
    double pos = v->pos;
    int ended = 0;
    for (int i = 0; i < frames; i++) {
        if (pos >= (double)n) {
            if (!v->loop || n <= 0) {
                ended = 1;
                break;
            }
            pos = fmod(pos, (double)n);
        }
        const int64_t a = (int64_t)pos;
        const int64_t b = a + 1 < n ? a + 1 : (v->loop ? 0 : a);
        const float t = (float)(pos - (double)a), k = (float)(i + 1) / (float)frames;
        const float gl = v->cur[0] + (want[0] - v->cur[0]) * k, gr = v->cur[1] + (want[1] - v->cur[1]) * k;
        if (ch == 1) {
            const float x = (s->pcm[a] + (s->pcm[b] - s->pcm[a]) * t) * (1.0f / 32768.0f);
            bus[0][i] += x * gl, bus[1][i] += x * gr;
        } else {
            const float l = (s->pcm[2 * a] + (s->pcm[2 * b] - s->pcm[2 * a]) * t) * (1.0f / 32768.0f);
            const float r = (s->pcm[2 * a + 1] + (s->pcm[2 * b + 1] - s->pcm[2 * a + 1]) * t) * (1.0f / 32768.0f);
            bus[0][i] += l * gl, bus[1][i] += r * gr;
        }
        pos += step;
    }
    v->pos = pos, v->cur[0] = want[0], v->cur[1] = want[1];
    if (ended || v->state == V_FADING) voice_free(v);
}

// doc: docs/dev/reference/mods-audio.md#the-mixing-point (after the game's mix, before the player's Volume; one load at rest)
void modaudio_mix(int16_t *pcm, int frames, int channels) {
    /* (gate 5: nothing of a mod's plays and the limiter is at rest: one load) */
    if (!__atomic_load_n(&live, __ATOMIC_ACQUIRE) && lim_env >= 1.0f) return;
    if (frames > MODAUDIO_FRAMES_MAX) frames = MODAUDIO_FRAMES_MAX;
    if (channels < 2) return;
    memset(bus[0], 0, sizeof(float) * (size_t)frames);
    memset(bus[1], 0, sizeof(float) * (size_t)frames);
    AcquireSRWLockExclusive(&lock);
    for (int i = 0; i < MODAUDIO_VOICES; i++)
        if (voices[i].state != V_FREE) mix_voice(&voices[i], frames);
    ReleaseSRWLockExclusive(&lock);
    /* the limiter over the sum: fast attack (the frame's own peak), ~50 ms release (0.0004 a sample at 48 kHz), one gain
       for every channel so the picture does not move */
    float x[8];
    for (int i = 0; i < frames; i++) {
        float peak = 0;
        for (int c = 0; c < channels && c < 8; c++) {
            x[c] = pcm[i * channels + c] * (1.0f / 32768.0f) + (c < 2 ? bus[c][i] : 0.0f);
            peak = fmaxf(peak, fabsf(x[c]));
        }
        const float want = peak > MODAUDIO_LIMIT ? MODAUDIO_LIMIT / peak : 1.0f;
        lim_env = want < lim_env ? want : lim_env + (want - lim_env) * 0.0004f;
        /* (snapped to rest within 0.05%, -0.004 dB: a float's step near 1 stalls the rise short of it) */
        if (lim_env > 0.9995f && want >= 1.0f) lim_env = 1.0f;
        for (int c = 0; c < channels && c < 8; c++) {   /* (at rest with a silent bus, the game's sample comes back as it was) */
            float y = x[c] * lim_env * 32768.0f;
            y = y > 32767.0f ? 32767.0f : y < -32768.0f ? -32768.0f : y;
            pcm[i * channels + c] = (int16_t)lrintf(y);
        }
    }
}

/* ---- tests --------------------------------------------------------------------------------------------------------- */

int modaudio_idle(void) {
    AcquireSRWLockExclusive(&lock);
    const int idle = !qcount && !decoding;
    ReleaseSRWLockExclusive(&lock);
    return idle;
}

void modaudio_reset(void) {
    int16_t *drop[MODAUDIO_SOUNDS];
    int n = 0;
    AcquireSRWLockExclusive(&lock);
    for (int k = 0; k < MODAUDIO_VOICES; k++) voice_free(&voices[k]);
    for (int k = 0; k < MODAUDIO_SOUNDS; k++)
        if (sounds[k].used) drop[n++] = sound_free(&sounds[k]);
    memset(owners, 0, sizeof owners);
    lim_env = 1.0f;
    ReleaseSRWLockExclusive(&lock);
    for (int i = 0; i < n; i++) free(drop[i]);
}
