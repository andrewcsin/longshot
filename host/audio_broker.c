/* (longshot) The game's side of the builder's sound: host/audio_broker.h. */
#include "audio_broker.h"
#include "audio_output_devices.h"   /* (HOS_OUTPUT_*) */
#include "hos.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>   /* (host/posix's on Linux: the locks and the pump's thread) */
#ifndef _WIN32
#include <sys/mman.h>
#endif

#define LOAD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)

static HosAudioBlockHead *head;
static uint8_t *base;
static int state;   /* 0 not looked, 1 on, -1 off */
static uint64_t beat_seen;
static int64_t beat_at;

static int64_t now_ms(void) { return hos_now_ns() / 1000000; }

static void *map_block(void) {
    const char *v = getenv(HOS_AUDIO_BLOCK_ENV);
    if (!v || !*v) return NULL;
    char *end = NULL;
#ifdef _WIN32
    const unsigned long long map = strtoull(v, &end, 16);
    if (!map || !end || *end) return NULL;
    void *view = MapViewOfFile((HANDLE)(uintptr_t)map, FILE_MAP_WRITE | FILE_MAP_READ, 0, 0, HOS_AUDIO_BLOCK_SIZE);
    return view;
#else
    const long fd = strtol(v, &end, 10);
    if (fd < 0 || fd > 1 << 20 || !end || *end) return NULL;
    void *view = mmap(NULL, HOS_AUDIO_BLOCK_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, (int)fd, 0);
    return view == MAP_FAILED ? NULL : view;
#endif
}

static void attach(void) {
    static volatile long once;
    if (__atomic_exchange_n(&once, 1, __ATOMIC_ACQ_REL)) {
        while (!LOAD(&state)) hos_sleep_ns(1000000);
        return;
    }
    int s = -1;
    void *view = map_block();
    if (view) {
        HosAudioBlockHead *h = (HosAudioBlockHead *)view;
        /* (the builder may still be starting its sound: its answer waited for 2 s at most) */
        for (int i = 0; i < 400 && LOAD(&h->builder_state) == 0; i++) hos_sleep_ns(5000000);
        const uint32_t served = LOAD(&h->builder_state);
        if (memcmp(h->magic, "LSAUDIO1", 8) || LOAD(&h->version) != HOS_AUDIO_BLOCK_VERSION)
            hos_log("audio: the builder's sound block is not this version's: the game plays its own sound");
        else if (served != HOS_AUDIO_SERVING)
            hos_log("audio: the builder serves no sound (%s): the game plays its own sound",
                    served == HOS_AUDIO_NO_LIBRARY ? "no SDL3 beside it" : "no answer");
        else {
            head = h, base = (uint8_t *)view;
            STORE(&h->attached, 1u);
            beat_seen = LOAD(&h->heartbeat), beat_at = now_ms();
            hos_log("audio: the builder plays the sound (the game opens no sound device)");
            s = 1;
        }
    }
    STORE(&state, s);
}

int hos_audio_broker_on(void) {
    if (!LOAD(&state)) attach();
    return LOAD(&state) > 0;
}

void hos_audio_broker_off(const char *why) {
    if (LOAD(&state) <= 0) return;
    STORE(&state, -1);
    hos_log("audio: the builder's sound %s: the game opens its own sound device from now on", why);
}

int hos_audio_broker_alive(void) {
    if (!hos_audio_broker_on()) return 0;
    const uint64_t b = LOAD(&head->heartbeat);
    const int64_t t = now_ms();
    if (b != beat_seen) { beat_seen = b, beat_at = t; return 1; }
    return t - beat_at < 2000;
}

/* ---- output -------------------------------------------------------------------------------------------------- */
static int out_channels;

int hos_audio_broker_out_open(int channels, const char *want, int mute) {
    if (!hos_audio_broker_on()) return -1;
    if (channels < 1 || channels > HOS_AUDIO_OUT_MAX_CH) channels = 2;
    size_t n = want ? strlen(want) : 0;
    if (n >= HOS_AUDIO_ID_CAP) n = 0;   /* (an id the block cannot carry: the default) */
    char *dst = head->out_want;
    for (size_t i = 0; i < HOS_AUDIO_ID_CAP; i++) __atomic_store_n(&dst[i], i < n ? want[i] : 0, __ATOMIC_RELAXED);
    STORE(&head->out_channels, (uint32_t)channels);
    STORE(&head->out_mute, (uint32_t)(mute != 0));
    STORE(&head->out_open, 1u);
    const uint32_t seq = __atomic_add_fetch(&head->out_seq, 1, __ATOMIC_ACQ_REL);
    const int64_t until = now_ms() + 2000;
    while (LOAD(&head->out_served) != seq) {
        if (now_ms() > until && !hos_audio_broker_alive()) {
            hos_audio_broker_off("did not answer");
            return -1;
        }
        if (now_ms() > until + 3000) {
            hos_audio_broker_off("did not open the device");
            return -1;
        }
        hos_sleep_ns(1000000);
    }
    out_channels = channels;
    return (int)(LOAD(&head->out_state) & (HOS_OUTPUT_FALLBACK | HOS_OUTPUT_UNAVAILABLE));
}

void hos_audio_broker_out_close(void) {
    if (!head) return;
    STORE(&head->out_open, 0u);
    __atomic_add_fetch(&head->out_seq, 1, __ATOMIC_ACQ_REL);
    out_channels = 0;
}

int hos_audio_broker_out_state(void) {
    return head ? (int)(LOAD(&head->out_state) & (HOS_OUTPUT_FALLBACK | HOS_OUTPUT_UNAVAILABLE)) : HOS_OUTPUT_UNAVAILABLE;
}

int hos_audio_broker_out_write(const int16_t *pcm, int frames, int channels) {
    if (!head || channels != out_channels || frames <= 0 || frames > HOS_AUDIO_OUT_FRAMES) return 0;
    const uint64_t w = __atomic_load_n(&head->out_write, __ATOMIC_RELAXED);
    const uint64_t r = LOAD(&head->out_read);
    const uint64_t queued = w - r;
    if (queued > HOS_AUDIO_OUT_FRAMES || HOS_AUDIO_OUT_FRAMES - queued < (uint64_t)frames) return 0;
    int16_t *ring = (int16_t *)(base + HOS_AUDIO_OUT_AT);
    const int at = (int)(w % HOS_AUDIO_OUT_FRAMES);
    const int first = frames < HOS_AUDIO_OUT_FRAMES - at ? frames : HOS_AUDIO_OUT_FRAMES - at;
    memcpy(ring + (size_t)at * (size_t)channels, pcm, (size_t)first * (size_t)channels * sizeof *pcm);
    if (first < frames)
        memcpy(ring, pcm + (size_t)first * (size_t)channels, (size_t)(frames - first) * (size_t)channels * sizeof *pcm);
    STORE(&head->out_write, w + (uint64_t)frames);
    return 1;
}

/* ---- the lists ----------------------------------------------------------------------------------------------- */
static const HosAudioDevice *list_at(int at) { return (const HosAudioDevice *)(base + at); }

/* (a fresh list asked for, its answer waited for 300 ms at most: the rows list them as the menu opens) */
static void lists_fresh(void) {
    const uint32_t seen = LOAD(&head->lists_seq);
    __atomic_add_fetch(&head->lists_ask, 1, __ATOMIC_ACQ_REL);
    for (int i = 0; i < 150 && LOAD(&head->lists_seq) == seen; i++) hos_sleep_ns(2000000);
}

static int copy_entry(const HosAudioDevice *d, char *id, int id_cap, char *name, int name_cap) {
    char i[HOS_AUDIO_ID_CAP], n[HOS_AUDIO_NAME_CAP];
    memcpy(i, d->id, sizeof i), memcpy(n, d->name, sizeof n);
    i[sizeof i - 1] = 0, n[sizeof n - 1] = 0;
    if (id && (!audio_output_copy_id(id, (size_t)id_cap, i) || !*i)) return 0;
    if (name) {
        if ((int)strlen(n) >= name_cap) return 0;
        for (unsigned char *p = (unsigned char *)n; *p; p++) if (*p < 0x20 || *p == 0x7f) *p = ' ';
        strcpy(name, n);
    }
    return 1;
}

static int out_count(void) {
    const uint32_t c = LOAD(&head->out_count);
    return c > HOS_AUDIO_LIST_MAX ? HOS_AUDIO_LIST_MAX : (int)c;
}

int hos_audio_broker_output_count(void) {
    if (!hos_audio_broker_on()) return 0;
    lists_fresh();
    return out_count();
}

int hos_audio_broker_output_info(int index, char *id, int id_capacity, char *name, int name_capacity) {
    if (!hos_audio_broker_on() || index < 0 || index >= out_count() || !id || !name) return 0;
    return copy_entry(list_at(HOS_AUDIO_OUT_LIST_AT) + index, id, id_capacity, name, name_capacity);
}

int hos_audio_broker_output_resolve(const char *id) {
    if (!hos_audio_broker_on() || !id || !*id) return -1;
    for (int i = 0, n = out_count(); i < n; i++) {
        char got[HOS_AUDIO_ID_CAP];
        if (copy_entry(list_at(HOS_AUDIO_OUT_LIST_AT) + i, got, sizeof got, NULL, 0) && !strcmp(got, id)) return i;
    }
    return -1;
}

int hos_audio_broker_out_channels(const char *want) {
    if (!hos_audio_broker_on()) return 2;
    int n = (int)LOAD(&head->default_channels);
    const int i = want && *want ? hos_audio_broker_output_resolve(want) : -1;
    if (i >= 0) n = (int)list_at(HOS_AUDIO_OUT_LIST_AT)[i].channels;
    return n >= 1 && n <= 32 ? n : 2;
}

/* ---- the microphone ------------------------------------------------------------------------------------------ */
static int mic_frame;
static int mic_live;   /* (the one open: its handle is this address) */

int hos_audio_broker_mic_list(uint32_t *ids, char (*names)[128], int max) {
    if (!hos_audio_broker_on()) return 0;
    lists_fresh();
    uint32_t c = LOAD(&head->mic_count);
    if (c > HOS_AUDIO_LIST_MAX) c = HOS_AUDIO_LIST_MAX;
    int n = 0;
    for (uint32_t i = 0; i < c && n < max; i++) {
        const HosAudioDevice *d = list_at(HOS_AUDIO_MIC_LIST_AT) + i;
        const uint32_t token = d->token;
        if (!token || !copy_entry(d, NULL, 0, names[n], 128)) continue;
        ids[n++] = token;
    }
    return n;
}

void *hos_audio_broker_mic_open(uint32_t id, int freq, int channels, uint16_t sdl_format) {
    if (!hos_audio_broker_on() || mic_live || freq < 1000 || freq > 192000 || channels < 1 || channels > 8) return NULL;
    const int bytes = (sdl_format & 0xff) / 8;
    if (bytes < 1 || bytes > 4) return NULL;
    STORE(&head->mic_token, id);
    STORE(&head->mic_rate, (uint32_t)freq);
    STORE(&head->mic_channels, (uint32_t)channels);
    STORE(&head->mic_format, (uint32_t)sdl_format);
    STORE(&head->mic_open, 1u);
    const uint32_t seq = __atomic_add_fetch(&head->mic_seq, 1, __ATOMIC_ACQ_REL);
    for (int i = 0; i < 1000 && LOAD(&head->mic_served) != seq; i++) hos_sleep_ns(1000000);
    if (LOAD(&head->mic_served) != seq || LOAD(&head->mic_state) != 1) {
        STORE(&head->mic_open, 0u);
        __atomic_add_fetch(&head->mic_seq, 1, __ATOMIC_ACQ_REL);
        return NULL;
    }
    mic_frame = bytes * channels;
    STORE(&head->mic_read, LOAD(&head->mic_write));   /* (from now on) */
    mic_live = 1;
    return &mic_live;
}

static uint64_t mic_backlog(void) {
    const uint64_t w = LOAD(&head->mic_write), r = __atomic_load_n(&head->mic_read, __ATOMIC_RELAXED);
    uint64_t n = w - r;
    if (n > HOS_AUDIO_MIC_BYTES) {   /* (the game behind the ring's size: the oldest is gone) */
        n = HOS_AUDIO_MIC_BYTES - HOS_AUDIO_MIC_BYTES % (uint64_t)mic_frame;
        STORE(&head->mic_read, w - n);
    }
    return n;
}

int hos_audio_broker_mic_available(void *mic) {
    if (mic != &mic_live || !mic_live || !head) return 0;
    if (LOAD(&head->mic_state) != 1) return 0;
    const uint64_t n = mic_backlog();
    return (int)(n - n % (uint64_t)mic_frame);
}

int hos_audio_broker_mic_read(void *mic, void *dst, int bytes) {
    const int avail = hos_audio_broker_mic_available(mic);
    if (bytes > avail) bytes = avail;
    bytes -= bytes % mic_frame;
    if (bytes <= 0) return 0;
    const uint64_t r = __atomic_load_n(&head->mic_read, __ATOMIC_RELAXED);
    const uint8_t *ring = base + HOS_AUDIO_MIC_AT;
    const int at = (int)(r % HOS_AUDIO_MIC_BYTES);
    const int first = bytes < HOS_AUDIO_MIC_BYTES - at ? bytes : HOS_AUDIO_MIC_BYTES - at;
    memcpy(dst, ring + at, (size_t)first);
    if (first < bytes) memcpy((uint8_t *)dst + first, ring, (size_t)(bytes - first));
    STORE(&head->mic_read, r + (uint64_t)bytes);
    return bytes;
}

int hos_audio_broker_mic_is(void *mic) { return mic && mic == (void *)&mic_live; }

void hos_audio_broker_mic_clear(void *mic) {
    if (mic != &mic_live || !head) return;
    STORE(&head->mic_read, LOAD(&head->mic_write));
}

void hos_audio_broker_mic_close(void *mic) {
    if (mic != &mic_live || !head) return;
    mic_live = 0;
    STORE(&head->mic_open, 0u);
    __atomic_add_fetch(&head->mic_seq, 1, __ATOMIC_ACQ_REL);
}

/* ---- the side streams: a pad's speaker and HD rumble ----------------------------------------------------------- */
int hos_audio_broker_output_channels(int index) {
    if (!hos_audio_broker_on() || index < 0 || index >= out_count()) return 0;
    const uint32_t c = list_at(HOS_AUDIO_OUT_LIST_AT)[index].channels;
    return c <= 32 ? (int)c : 0;
}

int hos_audio_broker_output_of_container(const uint8_t container[16]) {
    static const uint8_t none[16];
    if (!hos_audio_broker_on() || !container || !memcmp(container, none, 16)) return -1;
    int found = -1, n = 0;
    for (int i = 0, c = out_count(); i < c; i++)
        if (!memcmp(list_at(HOS_AUDIO_OUT_LIST_AT)[i].container, container, 16)) found = i, n++;
    return n == 1 ? found : -1;
}

const char *hos_audio_broker_output_named(const char *v) {
    static char id[HOS_AUDIO_ID_CAP];
    if (!hos_audio_broker_on() || !v || !*v) return NULL;
    lists_fresh();
    const int at = hos_audio_broker_output_resolve(v);
    if (at >= 0) { snprintf(id, sizeof id, "%s", v); return id; }
    for (int i = 0, n = out_count(); i < n; i++) {
        char name[HOS_AUDIO_NAME_CAP];
        if (copy_entry(list_at(HOS_AUDIO_OUT_LIST_AT) + i, id, sizeof id, name, sizeof name) && !strcmp(name, v)) return id;
    }
    return NULL;
}

typedef struct {
    int slot, channels, ahead;   /* ahead: frames kept queued before the device */
    volatile int live;
    void (*pull)(void *user, uint8_t *out, int len);
    void *user;
} Aux;
static Aux aux[HOS_AUDIO_AUX_SLOTS];
static SRWLOCK aux_lock = SRWLOCK_INIT;   /* (the pump against open and close: a closed stream's pull never runs after) */
static HANDLE aux_thread;

/* the pulls run here, ahead of the builder's device: each live stream topped up to its `ahead` every 2 ms */
static DWORD WINAPI aux_pump(void *p) {
    (void)p;
    float buf[512 * HOS_AUDIO_AUX_MAX_CH];
    for (;;) {
        hos_sleep_ns(2000000);
        AcquireSRWLockShared(&aux_lock);
        for (int k = 0; k < HOS_AUDIO_AUX_SLOTS; k++) {
            Aux *a = &aux[k];
            if (!a->live) continue;
            HosAudioAuxGame *g = &head->aux[k];
            const uint64_t w = __atomic_load_n(&g->write, __ATOMIC_RELAXED), r = LOAD(&head->aux_b[k].read);
            uint64_t queued = w - r;
            if (queued > HOS_AUDIO_AUX_FRAMES) queued = 0;   /* (the builder started over) */
            int want = a->ahead - (int)queued;
            uint64_t at = w;
            while (want > 0) {
                const int n = want < 512 ? want : 512;
                a->pull(a->user, (uint8_t *)buf, n * a->channels * (int)sizeof(float));
                float *ring = (float *)(base + HOS_AUDIO_AUX_AT + (size_t)k * HOS_AUDIO_AUX_STRIDE);
                for (int i = 0; i < n; i++) {
                    const size_t f = (size_t)((at + (uint64_t)i) % HOS_AUDIO_AUX_FRAMES);
                    memcpy(ring + f * (size_t)a->channels, buf + (size_t)i * (size_t)a->channels, sizeof(float) * (size_t)a->channels);
                }
                at += (uint64_t)n, want -= n;
                STORE(&g->write, at);
            }
        }
        ReleaseSRWLockShared(&aux_lock);
    }
    return 0;
}

void *hos_audio_broker_aux_open(int index, int freq, int channels, int frames,
                                void (*pull)(void *user, uint8_t *out, int len), void *user) {
    if (!hos_audio_broker_on() || index < 0 || index >= out_count() || freq != 48000 || channels < 1 ||
        channels > HOS_AUDIO_AUX_MAX_CH || !pull)
        return NULL;
    AcquireSRWLockExclusive(&aux_lock);
    int k = 0;
    while (k < HOS_AUDIO_AUX_SLOTS && aux[k].live) k++;
    if (k == HOS_AUDIO_AUX_SLOTS) { ReleaseSRWLockExclusive(&aux_lock); return NULL; }
    HosAudioAuxGame *g = &head->aux[k];
    STORE(&g->token, (uint32_t)index);
    STORE(&g->channels, (uint32_t)channels);
    STORE(&g->frames, (uint32_t)(frames > 0 ? frames : 0));
    STORE(&g->open, 1u);
    const uint32_t seq = __atomic_add_fetch(&g->seq, 1, __ATOMIC_ACQ_REL);
    ReleaseSRWLockExclusive(&aux_lock);
    for (int i = 0; i < 1000 && LOAD(&head->aux_b[k].served) != seq; i++) hos_sleep_ns(1000000);
    if (LOAD(&head->aux_b[k].served) != seq || LOAD(&head->aux_b[k].state) != 1) {
        STORE(&g->open, 0u);
        __atomic_add_fetch(&g->seq, 1, __ATOMIC_ACQ_REL);
        return NULL;
    }
    AcquireSRWLockExclusive(&aux_lock);
    /* (the device's buffer twice ahead: 10 ms by default, the low-latency speaker's 256 frames) */
    aux[k].slot = k, aux[k].channels = channels, aux[k].ahead = 2 * (frames > 0 ? frames : 480);
    aux[k].pull = pull, aux[k].user = user, aux[k].live = 1;
    if (!aux_thread) aux_thread = CreateThread(NULL, 0, aux_pump, NULL, 0, NULL);
    ReleaseSRWLockExclusive(&aux_lock);
    return &aux[k];
}

int hos_audio_broker_aux_is(void *p) {
    return p && (Aux *)p >= aux && (Aux *)p < aux + HOS_AUDIO_AUX_SLOTS;
}

void hos_audio_broker_aux_close(void *p) {
    if (!hos_audio_broker_aux_is(p) || !head) return;
    Aux *a = (Aux *)p;
    AcquireSRWLockExclusive(&aux_lock);   /* (waits out a pump pass: no pull after this returns) */
    a->live = 0;
    STORE(&head->aux[a->slot].open, 0u);
    __atomic_add_fetch(&head->aux[a->slot].seq, 1, __ATOMIC_ACQ_REL);
    ReleaseSRWLockExclusive(&aux_lock);
}

int hos_audio_broker_aux_alive(void *p) {
    if (!hos_audio_broker_aux_is(p) || !head || !((Aux *)p)->live) return 0;
    return hos_audio_broker_alive() && LOAD(&head->aux_b[((Aux *)p)->slot].state) == 1;
}
