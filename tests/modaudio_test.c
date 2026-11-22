/* host/modapi/audio_mix.c alone (the mods' sounds below the API: decoding, the voices, the mods' bus and its limiter, the
   limits, a sound's release), with stb_vorbis and a stub host: modrt_read_file reads root/rel with stdio, hos_log_at
   prints. Built and run by tests/test_mod_audio.py, with the example mod's two files (assets/modding/examples/sound-cues/sounds)
   and the WAV files it writes itself. Exits non-zero naming the first check that fails.

     modaudio_test <folder with ping.wav and chime.ogg> <a folder to write in> */
#include "audio_mix.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures;
#define CHECK(cond, ...)                                                                                     \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                      \
            printf(__VA_ARGS__);                                                                             \
            printf("\n");                                                                                    \
            failures++;                                                                                      \
        }                                                                                                    \
    } while (0)

/* ---- the stub host ---- */

void hos_log_at(int level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("LOG %d ", level);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

char *modrt_read_file(const char *root, const char *rel, size_t max, size_t *len, char *why, size_t why_cap) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", root, rel);
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(why, why_cap, "%s: no such file in the mod's folder", rel);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0 || (size_t)n > max) {
        fclose(f);
        snprintf(why, why_cap, "%s is larger than the %zu bytes a mod's file may be here", rel, max);
        return NULL;
    }
    char *buf = (char *)malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) free(buf), buf = NULL;
    fclose(f);
    if (!buf) {
        snprintf(why, why_cap, "%s cannot be read", rel);
        return NULL;
    }
    buf[n] = 0;
    *len = (size_t)n;
    return buf;
}

/* ---- helpers ---- */

static uint8_t *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)n);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) free(b), b = NULL;
    fclose(f);
    *len = (size_t)n;
    return b;
}

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xffff), put16(p + 2, v >> 16); }

/* A WAV file's bytes: tag, channels, rate, bits, and frames of a sample made by gen(frame, channel) in -1..1 */
static uint8_t *wav(int tag, int channels, int rate, int bits, int frames, double (*gen)(int, int), size_t *len, int extensible) {
    const int width = bits / 8, align = width * channels, fmt_len = extensible ? 40 : 16;
    const size_t data = (size_t)frames * (size_t)align;
    *len = 12 + 8 + (size_t)fmt_len + 8 + data;
    uint8_t *b = (uint8_t *)calloc(1, *len);
    memcpy(b, "RIFF", 4), put32(b + 4, (uint32_t)(*len - 8)), memcpy(b + 8, "WAVE", 4);
    uint8_t *f = b + 12;
    memcpy(f, "fmt ", 4), put32(f + 4, (uint32_t)fmt_len);
    put16(f + 8, extensible ? 0xFFFE : (unsigned)tag), put16(f + 10, (unsigned)channels), put32(f + 12, (uint32_t)rate);
    put32(f + 16, (uint32_t)(rate * align)), put16(f + 20, (unsigned)align), put16(f + 22, (unsigned)bits);
    if (extensible) put16(f + 24, 22), put16(f + 26, (unsigned)bits), put16(f + 32, (unsigned)tag);   /* (cbSize, valid bits, sub format) */
    uint8_t *d = f + 8 + fmt_len;
    memcpy(d, "data", 4), put32(d + 4, (uint32_t)data);
    uint8_t *s = d + 8;
    for (int i = 0; i < frames; i++)
        for (int c = 0; c < channels; c++) {
            const double x = gen ? gen(i, c) : 0;
            uint8_t *p = s + (size_t)i * (size_t)align + (size_t)c * (size_t)width;
            if (tag == 3) {
                const float v = (float)x;
                uint32_t u;
                memcpy(&u, &v, 4);
                put32(p, u);
            } else if (bits == 8) {
                p[0] = (uint8_t)lrint(128 + x * 127);
            } else if (bits == 16) {
                put16(p, (unsigned)(uint16_t)(int16_t)lrint(x * 32767));
            } else if (bits == 24) {
                const int32_t v = (int32_t)lrint(x * 8388607);
                p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16);
            } else {
                put32(p, (uint32_t)(int32_t)lrint(x * 2147483647.0));
            }
        }
    return b;
}

static double half(int i, int c) { (void)i; return c == 0 ? 0.5 : -0.25; }
static double ramp(int i, int c) { (void)c; return (i % 100) / 100.0; }
static double six(int i, int c) { (void)i; return c == 0 ? 0.4 : c == 1 ? 0.2 : c == 2 ? 0.1 : c == 3 ? 0.9 : 0.0; }
static double loud(int i, int c) { (void)c; return (i & 1) ? 0.9 : -0.9; }
static double dc(int i, int c) { (void)i; (void)c; return 0.5; }

static void wait_idle(void) {
    for (int i = 0; i < 5000 && !modaudio_idle(); i++) {
        const struct timespec ms = {0, 1000000};
        nanosleep(&ms, NULL);
    }
    CHECK(modaudio_idle(), "the decoding thread did not finish in 5 s");
}

static void write_file(const char *dir, const char *name, const uint8_t *b, size_t n) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (f) fwrite(b, 1, n, f), fclose(f);
}

/* the mixer's step over silence (or over a game frame given): the peaks of the two channels */
static void mix(int16_t *pcm, int frames, int *pl, int *pr) {
    modaudio_mix(pcm, frames, 2);
    int l = 0, r = 0;
    for (int i = 0; i < frames; i++) {
        l = abs(pcm[2 * i]) > l ? abs(pcm[2 * i]) : l;
        r = abs(pcm[2 * i + 1]) > r ? abs(pcm[2 * i + 1]) : r;
    }
    if (pl) *pl = l;
    if (pr) *pr = r;
}
static void mix_silence(int frames, int *pl, int *pr) {
    static int16_t pcm[2 * MODAUDIO_FRAMES_MAX];
    memset(pcm, 0, sizeof pcm);
    mix(pcm, frames, pl, pr);
}

static const ModAudioPlay PLAIN = {1, 0, 1, 0, 0};

int main(int argc, char **argv) {
    if (argc != 3) {
        printf("usage: modaudio_test <sounds folder> <scratch folder>\n");
        return 2;
    }
    const char *sounds = argv[1], *scratch = argv[2];
    char why[256], path[1024];
    size_t len;

    /* ---- decoding ---- */
    snprintf(path, sizeof path, "%s/ping.wav", sounds);
    uint8_t *b = slurp(path, &len);
    ModAudioPcm p;
    CHECK(b && modaudio_decode(b, len, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why), "ping.wav: %s", why);
    CHECK(p.channels == 1 && p.rate == 22050 && p.frames == 2646, "ping.wav: %d ch %d Hz %lld frames", p.channels, p.rate,
          (long long)p.frames);
    CHECK(modaudio_pcm_bytes(&p) == 2 * 2646, "ping.wav's bytes");
    free(p.samples);
    CHECK(!modaudio_decode(b, len, 1000, &p, why, sizeof why) && strstr(why, "more than the 1000"), "a limit: %s", why);
    free(b);

    snprintf(path, sizeof path, "%s/chime.ogg", sounds);
    b = slurp(path, &len);
    CHECK(b && modaudio_decode(b, len, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why), "chime.ogg: %s", why);
    CHECK(p.channels == 1 && p.rate == 22050 && p.frames > 10600 && p.frames < 11100, "chime.ogg: %d ch %d Hz %lld frames",
          p.channels, p.rate, (long long)p.frames);
    int peak = 0;
    for (int64_t i = 0; i < p.frames; i++) peak = abs(p.samples[i]) > peak ? abs(p.samples[i]) : peak;
    CHECK(peak > 8000 && peak < 32767, "chime.ogg decodes to sound (peak %d)", peak);
    free(p.samples);
    CHECK(!modaudio_decode(b, len, 2000, &p, why, sizeof why) && strstr(why, "more than"), "an ogg past the limit: %s", why);
    uint8_t *cut = (uint8_t *)malloc(len);
    memcpy(cut, b, len);
    memset(cut + 40, 0x55, 60);   /* (its identification header broken) */
    CHECK(!modaudio_decode(cut, len, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why) && strstr(why, "Ogg Vorbis"), "a broken ogg: %s", why);
    free(cut);
    free(b);

    /* every PCM width, float and extensible, read to the same values (within each width's step) */
    const struct { int tag, bits, ext; } kinds[] = {{1, 8, 0}, {1, 16, 0}, {1, 24, 0}, {1, 32, 0}, {3, 32, 0}, {1, 16, 1}, {3, 32, 1}};
    for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++) {
        b = wav(kinds[k].tag, 2, 44100, kinds[k].bits, 100, half, &len, kinds[k].ext);
        const int ok = modaudio_decode(b, len, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why);
        CHECK(ok && p.channels == 2 && p.rate == 44100 && p.frames == 100, "wav tag %d %d bits ext %d: %s", kinds[k].tag,
              kinds[k].bits, kinds[k].ext, why);
        if (ok) {
            CHECK(abs(p.samples[0] - 16384) < 300 && abs(p.samples[1] + 8192) < 300, "wav tag %d %d bits: %d %d", kinds[k].tag,
                  kinds[k].bits, p.samples[0], p.samples[1]);
            free(p.samples);
        }
        free(b);
    }
    /* 5.1 down to two: front left and right, the centre to both at -3 dB, the LFE left out, the rears at -3 dB */
    b = wav(1, 6, 48000, 16, 10, six, &len, 0);
    CHECK(modaudio_decode(b, len, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why) && p.channels == 2, "5.1: %s", why);
    CHECK(abs(p.samples[0] - (int)lrint((0.4 + 0.1 * 0.7071) * 32767)) < 40 &&
          abs(p.samples[1] - (int)lrint((0.2 + 0.1 * 0.7071) * 32767)) < 40, "5.1 down to two: %d %d", p.samples[0], p.samples[1]);
    free(p.samples);
    free(b);
    /* refused: no data, ADPCM, 12 bits, 9 channels, 4 kHz, a block align that lies, neither WAV nor Ogg, too big */
    b = wav(2, 1, 22050, 16, 10, NULL, &len, 0);
    CHECK(!modaudio_decode(b, len, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why) && strstr(why, "format 2"), "adpcm: %s", why);
    free(b);
    b = wav(1, 1, 22050, 12, 10, NULL, &len, 0);
    CHECK(!modaudio_decode(b, len, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why) && strstr(why, "12-bit"), "12 bits: %s", why);
    free(b);
    b = wav(1, 9, 22050, 16, 10, NULL, &len, 0);
    CHECK(!modaudio_decode(b, len, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why) && strstr(why, "9 channels"), "9 ch: %s", why);
    free(b);
    b = wav(1, 1, 4000, 16, 10, NULL, &len, 0);
    CHECK(!modaudio_decode(b, len, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why) && strstr(why, "4000 Hz"), "4 kHz: %s", why);
    free(b);
    b = wav(1, 2, 22050, 16, 10, NULL, &len, 0);
    put16(b + 12 + 20, 3);
    CHECK(!modaudio_decode(b, len, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why) && strstr(why, "block align"), "align: %s", why);
    b[12 + 8 + 16] = 'x';   /* (its data chunk renamed) */
    put16(b + 12 + 20, 4);
    CHECK(!modaudio_decode(b, len, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why) && strstr(why, "no data chunk"), "no data: %s", why);
    CHECK(!modaudio_decode((const uint8_t *)"ID3\3hello world", 15, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why) &&
          strstr(why, "neither"), "an mp3: %s", why);
    CHECK(!modaudio_decode(b, MODAUDIO_FILE_MAX + 1, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why) && strstr(why, "over 16 MB"),
          "too big: %s", why);
    free(b);
    /* a data chunk that says more than the file holds: what is there */
    b = wav(1, 1, 22050, 16, 100, ramp, &len, 0);
    CHECK(modaudio_decode(b, len - 50, MODAUDIO_BYTES_PER_MOD, &p, why, sizeof why) && p.frames == 75, "cut short: %lld",
          (long long)p.frames);
    free(p.samples);
    free(b);

    /* ---- where a placed sound is heard ---- */
    const double eye[3] = {0, 0, 0}, ahead[3] = {0, 0, -10};
    double g, side;
    const double right[3] = {4, 0, 0}, left[3] = {-1, 0, 0}, front[3] = {0, 0, -1.5}, far_away[3] = {0, 0, -60}, edge[3] = {0, 0, -45};
    modaudio_spatial(eye, ahead, right, 2, 50, &g, &side);
    CHECK(fabs(g - 0.5) < 1e-9 && fabs(side - 1) < 1e-9, "4 m to the right: %g %g", g, side);
    modaudio_spatial(eye, ahead, left, 2, 50, &g, &side);
    CHECK(g == 1 && fabs(side + 1) < 1e-9, "1 m to the left, within near: %g %g", g, side);
    modaudio_spatial(eye, ahead, front, 2, 50, &g, &side);
    CHECK(g == 1 && fabs(side) < 1e-9, "ahead: %g %g", g, side);
    modaudio_spatial(eye, ahead, far_away, 2, 50, &g, &side);
    CHECK(g == 0, "past far: %g", g);
    modaudio_spatial(eye, ahead, edge, 2, 50, &g, &side);
    CHECK(g > 0 && g < 2.0 / 45 * 0.5, "faded near far: %g", g);
    modaudio_spatial(eye, ahead, eye, 2, 50, &g, &side);
    CHECK(g == 1 && side == 0, "on the eye: %g %g", g, side);

    /* ---- the mixer: nothing plays, nothing changes (gate 5) ---- */
    int16_t game[2 * 240], before[2 * 240];
    for (int i = 0; i < 480; i++) game[i] = (int16_t)((i * 977) % 20000 - 10000);
    memcpy(before, game, sizeof game);
    modaudio_mix(game, 240, 2);
    CHECK(!memcmp(game, before, sizeof game), "with no voice the game's frame is left as it was");

    /* ---- sounds through the decoding thread ---- */
    ModAudioRef mod, s, missing, v;
    CHECK(modaudio_owner("local/a", 1.0, &mod), "an owner");
    CHECK(modaudio_load(mod, sounds, "ping.wav", &s, why, sizeof why), "load: %s", why);
    CHECK(modaudio_load(mod, sounds, "none.ogg", &missing, why, sizeof why), "load a missing file: %s", why);
    double seconds = -1;
    const int st = modaudio_sound_state(s, &seconds, NULL, 0);
    CHECK(st == MODAUDIO_LOADING || st == MODAUDIO_READY, "loading at first: %d", st);
    /* a voice played while it loads waits for it, and counts as playing */
    CHECK(modaudio_play(s, &PLAIN, &v, why, sizeof why) == 1 && modaudio_voice_playing(v), "a waiting voice");
    wait_idle();
    CHECK(modaudio_sound_state(s, &seconds, NULL, 0) == MODAUDIO_READY && fabs(seconds - 0.12) < 1e-9, "ready: %g", seconds);
    CHECK(modaudio_sound_state(missing, NULL, why, sizeof why) == MODAUDIO_FAILED && strstr(why, "none.ogg"), "failed: %s", why);
    int sn, vn;
    size_t bytes;
    CHECK(modaudio_usage(mod, &sn, &vn, &bytes) && sn == 2 && vn == 1 && bytes == 5292, "usage %d %d %zu", sn, vn, bytes);
    int l, r;
    mix_silence(240, &l, &r);
    CHECK(l > 8000 && abs(l - r) < 100, "a mono sound in the middle is as loud on each side: %d %d", l, r);
    /* the Sound volume: a quarter */
    modaudio_volume("local/a", 0.25);
    mix_silence(240, &l, &r);   /* (the ramp) */
    mix_silence(240, &l, &r);
    CHECK(l > 1500 && l < 4400, "the Sound volume at a quarter: %d", l);
    modaudio_volume("local/a", 1.0);
    /* stopped: faded over one frame, then nothing */
    CHECK(modaudio_voice_stop(v) && !modaudio_voice_playing(v), "stop");
    CHECK(!modaudio_voice_stop(v) && !modaudio_voice_set(v, MODAUDIO_SET_VOLUME, 1), "an ended voice answers 0");
    mix_silence(240, &l, &r);
    mix_silence(240, &l, &r);
    CHECK(l == 0 && r == 0, "after the fade, silence: %d %d", l, r);
    CHECK(modaudio_usage(mod, &sn, &vn, &bytes) && vn == 0, "its entry freed by the mixer");

    /* it ends by itself: 2646 frames at 22050 Hz is 0.12 s, 24 mixes of 5 ms; at pitch 2, 12 */
    ModAudioPlay fast = PLAIN;
    fast.pitch = 2;
    CHECK(modaudio_play(s, &fast, &v, why, sizeof why) == 1, "play: %s", why);
    int mixes = 0;
    while (modaudio_voice_playing(v) && mixes < 100) mix_silence(240, NULL, NULL), mixes++;
    CHECK(mixes == 12 || mixes == 13, "at pitch 2 it lasts 12 mixes: %d", mixes);
    /* a loop does not end; hard right is silent on the left */
    ModAudioPlay looped = PLAIN;
    looped.loop = 1, looped.pan = 1;
    CHECK(modaudio_play(s, &looped, &v, why, sizeof why) == 1, "loop");
    for (int i = 0; i < 60; i++) mix_silence(240, &l, &r);
    CHECK(modaudio_voice_playing(v) && l == 0 && r > 0, "a loop plays on, on the right: %d %d", l, r);
    /* a placed voice: its place's gain */
    CHECK(modaudio_voice_place(v, 0.5, 0) && modaudio_voice_set(v, MODAUDIO_SET_PAN, 0), "placed");
    for (int i = 0; i < 2; i++) mix_silence(240, &l, &r);
    CHECK(l > 0 && abs(l - r) < 100, "placed in the middle at half: %d %d", l, r);

    /* released: its voices end with it, its bytes are given back, its handle is stale */
    modaudio_sound_release(s);
    CHECK(modaudio_sound_state(s, NULL, NULL, 0) == -1 && !modaudio_voice_playing(v), "released");
    CHECK(modaudio_play(s, &PLAIN, &v, why, sizeof why) == -1, "a released sound plays nothing");
    CHECK(modaudio_usage(mod, &sn, &vn, &bytes) && sn == 1 && vn == 0 && bytes == 0, "given back: %d %d %zu", sn, vn, bytes);
    modaudio_sound_release(s);   /* (again: nothing) */
    mix_silence(240, &l, &r);
    CHECK(l == 0 && r == 0, "silence after the release");
    /* a failed sound's voice has ended at once */
    CHECK(modaudio_play(missing, &PLAIN, &v, why, sizeof why) == 1 && !modaudio_voice_playing(v), "a failed sound's voice");
    /* a sound released while it decodes: its samples dropped */
    CHECK(modaudio_load(mod, sounds, "chime.ogg", &s, why, sizeof why), "load");
    modaudio_sound_release(s);
    wait_idle();
    CHECK(modaudio_usage(mod, &sn, &vn, &bytes) && sn == 1 && bytes == 0, "released while decoding: %d %zu", sn, bytes);

    /* ---- the limiter: a loud game and a loud voice stay under the limit, and the game comes back as it was ---- */
    b = wav(1, 1, 48000, 16, 48000, loud, &len, 0);
    write_file(scratch, "loud.wav", b, len);
    free(b);
    CHECK(modaudio_load(mod, scratch, "loud.wav", &s, why, sizeof why), "load loud");
    wait_idle();
    CHECK(modaudio_play(s, &PLAIN, &v, why, sizeof why) == 1, "play loud");
    int over = 0;
    for (int k = 0; k < 20; k++) {
        for (int i = 0; i < 480; i++) game[i] = (i & 2) ? 29000 : -29000;
        modaudio_mix(game, 240, 2);
        for (int i = 0; i < 480; i++) over |= abs(game[i]) > (int)(MODAUDIO_LIMIT * 32768.0f) + 1;
    }
    CHECK(!over, "the sum held under the limit");
    modaudio_voice_stop(v);
    for (int k = 0; k < 200; k++) {   /* (the limiter's release, ~50 ms: back to rest) */
        for (int i = 0; i < 480; i++) game[i] = (int16_t)(i * 13);
        modaudio_mix(game, 240, 2);
    }
    for (int i = 0; i < 480; i++) game[i] = before[i];
    modaudio_mix(game, 240, 2);
    CHECK(!memcmp(game, before, sizeof game), "the limiter at rest leaves the game's frame as it was");
    modaudio_sound_release(s);

    /* ---- the limits ---- */
    /* sounds a mod holds */
    ModAudioRef many[MODAUDIO_SOUNDS_PER_MOD];
    int loaded = 0;
    for (int i = 0; i < MODAUDIO_SOUNDS_PER_MOD; i++) {
        if (i % 32 == 31) wait_idle();   /* (the queue holds 64 files: let it drain) */
        loaded += modaudio_load(mod, sounds, "ping.wav", &many[i], why, sizeof why);
    }
    CHECK(loaded == MODAUDIO_SOUNDS_PER_MOD - 1, "the mod holds one already (the failed one): %d loaded", loaded);
    CHECK(!modaudio_load(mod, sounds, "ping.wav", &s, why, sizeof why) && strstr(why, "at most 64 sounds"), "%s", why);
    wait_idle();
    /* voices a mod plays */
    int played = 0;
    for (int i = 0; i < MODAUDIO_VOICES_PER_MOD; i++) played += modaudio_play(many[0], &looped, &v, why, sizeof why) == 1;
    CHECK(played == MODAUDIO_VOICES_PER_MOD, "%d voices", played);
    CHECK(modaudio_play(many[0], &looped, &v, why, sizeof why) == 0 && strstr(why, "at most 32 voices"), "%s", why);
    /* another mod plays its own */
    ModAudioRef other, os;
    CHECK(modaudio_owner("local/b", 1.0, &other), "a second owner");
    CHECK(modaudio_load(other, sounds, "ping.wav", &os, why, sizeof why), "b loads");
    wait_idle();
    CHECK(modaudio_play(os, &PLAIN, &v, why, sizeof why) == 1, "b plays while a is at its limit: %s", why);
    /* the mod gone: everything of it at once; the other's left alone */
    modaudio_owner_gone("local/a");
    CHECK(!modaudio_usage(mod, &sn, &vn, &bytes), "a's entry gone");
    CHECK(modaudio_sound_state(many[0], NULL, NULL, 0) == -1, "a's sounds gone with it");
    CHECK(modaudio_voice_playing(v) && modaudio_usage(other, &sn, &vn, &bytes) && sn == 1 && vn == 1, "b's left");
    modaudio_owner_gone("local/b");

    /* decoded bytes a mod holds: 9 MB files, the fourth past 32 MB fails, saying so */
    b = wav(1, 2, 48000, 16, 9 * 1024 * 1024 / 4, dc, &len, 0);
    write_file(scratch, "big.wav", b, len);
    free(b);
    CHECK(modaudio_owner("local/c", 1.0, &mod), "c");
    ModAudioRef big[4];
    for (int i = 0; i < 4; i++) CHECK(modaudio_load(mod, scratch, "big.wav", &big[i], why, sizeof why), "load big %d", i);
    wait_idle();
    int ready = 0;
    for (int i = 0; i < 3; i++) ready += modaudio_sound_state(big[i], NULL, NULL, 0) == MODAUDIO_READY;
    CHECK(ready == 3, "three fit: %d", ready);
    CHECK(modaudio_sound_state(big[3], NULL, why, sizeof why) == MODAUDIO_FAILED && strstr(why, "32 MB"), "the fourth: %s", why);
    modaudio_sound_release(big[0]);
    CHECK(modaudio_load(mod, scratch, "big.wav", &big[0], why, sizeof why), "again");
    wait_idle();
    CHECK(modaudio_sound_state(big[0], NULL, NULL, 0) == MODAUDIO_READY, "a release makes room");
    modaudio_owner_gone("local/c");

    /* a file past 16 MB is not read */
    CHECK(modaudio_owner("local/d", 1.0, &mod), "d");
    b = wav(1, 2, 48000, 16, 17 * 1024 * 1024 / 4, dc, &len, 0);
    write_file(scratch, "huge.wav", b, len);
    free(b);
    CHECK(modaudio_load(mod, scratch, "huge.wav", &s, why, sizeof why), "load huge");
    wait_idle();
    CHECK(modaudio_sound_state(s, NULL, why, sizeof why) == MODAUDIO_FAILED && strstr(why, "larger than"), "huge: %s", why);
    modaudio_owner_gone("local/d");
    mix_silence(240, &l, &r);
    CHECK(l == 0 && r == 0, "every mod gone: silence");

    if (failures) return 1;
    printf("PASS: decoding, the mixer and its limiter, the limits and a sound's release\n");
    return 0;
}
