/* The game's side of the builder's sound (host/audio_broker.c), against a stand-in builder on a thread: the output's
   open and ring, the lists, a DualSense's sound card found by its container, its speaker's side stream pulled ahead and
   stopped at close, the microphone, and the builder going quiet. No device, no game. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include "audio_broker.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define LOAD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)

/* (what audio_broker.c takes from host/hos.h and win32_posix.c) */
int64_t hos_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000LL + t.tv_nsec; }
void hos_sleep_ns(int64_t ns) { if (ns > 0) { struct timespec t = {ns / 1000000000LL, ns % 1000000000LL}; nanosleep(&t, NULL); } }
void hos_log(const char *f, ...) { (void)f; }
typedef unsigned long (*Start)(void *);
static void *trampoline(void *p) { void **a = p; ((Start)a[0])(a[1]); return NULL; }
void *CreateThread(void *attr, size_t stack, Start fn, void *arg, unsigned long flags, unsigned long *id) {
    (void)attr, (void)stack, (void)flags, (void)id;
    static void *args[2];
    args[0] = (void *)fn, args[1] = arg;
    pthread_t t;
    pthread_create(&t, NULL, trampoline, args);
    return (void *)1;
}

static uint8_t *blk;
static HosAudioBlockHead *h;
static volatile int quiet, stop;
static uint32_t served_out, served_mic, served_aux[HOS_AUDIO_AUX_SLOTS], lists;
static void *builder(void *p) {   /* (the builder's service, as build_core::audio_block's in short) */
    (void)p;
    uint64_t beat = 0;
    while (!stop) {
        if (!quiet) STORE(&h->heartbeat, ++beat);
        uint32_t s = LOAD(&h->out_seq);
        if (s != served_out) {
            served_out = s;
            STORE(&h->out_read, LOAD(&h->out_write));
            STORE(&h->out_state, h->out_want[0] && strcmp(h->out_want, "sdl:x:Speakers") ? 1u : 0u);
            STORE(&h->out_served, s);
        }
        s = LOAD(&h->mic_seq);
        if (s != served_mic) { served_mic = s; STORE(&h->mic_state, LOAD(&h->mic_open)); STORE(&h->mic_served, s); }
        for (int k = 0; k < HOS_AUDIO_AUX_SLOTS; k++) {
            s = LOAD(&h->aux[k].seq);
            if (s != served_aux[k]) {
                served_aux[k] = s;
                STORE(&h->aux_b[k].read, LOAD(&h->aux[k].write));
                STORE(&h->aux_b[k].state, LOAD(&h->aux[k].open));
                STORE(&h->aux_b[k].served, s);
            }
            /* (the device takes 48 frames a ms) */
            if (LOAD(&h->aux_b[k].state)) {
                uint64_t r = LOAD(&h->aux_b[k].read), w = LOAD(&h->aux[k].write);
                STORE(&h->aux_b[k].read, w - r > 48 ? r + 48 : w);
            }
        }
        if (LOAD(&h->lists_ask) != lists) { lists = LOAD(&h->lists_ask); STORE(&h->lists_seq, h->lists_seq + 1); }
        hos_sleep_ns(1000000);
    }
    return NULL;
}

static int pulls;
static void speaker(void *user, uint8_t *out, int len) {
    (void)user;
    float *f = (float *)out;
    for (int i = 0; i < len / 4; i++) f[i] = 0.5f;
    __atomic_add_fetch(&pulls, 1, __ATOMIC_RELAXED);
}

int main(void) {
    int fd = memfd_create("audio-broker-test", 0);
    CHECK(fd >= 0 && ftruncate(fd, HOS_AUDIO_BLOCK_SIZE) == 0);
    blk = mmap(NULL, HOS_AUDIO_BLOCK_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(blk != MAP_FAILED);
    h = (HosAudioBlockHead *)blk;
    memcpy(h->magic, "LSAUDIO1", 8);
    h->version = HOS_AUDIO_BLOCK_VERSION;
    HosAudioDevice *outs = (HosAudioDevice *)(blk + HOS_AUDIO_OUT_LIST_AT);
    strcpy(outs[0].id, "sdl:x:Speakers"), strcpy(outs[0].name, "Speakers"), outs[0].channels = 6;
    strcpy(outs[1].id, "{0.0.0.00000000}.{pad}"), strcpy(outs[1].name, "DualSense"), outs[1].channels = 4;
    memset(outs[1].container, 7, 16);
    h->out_count = 2, h->default_channels = 2;
    HosAudioDevice *mics = (HosAudioDevice *)(blk + HOS_AUDIO_MIC_LIST_AT);
    strcpy(mics[0].name, "Mic"), mics[0].token = 5;
    h->mic_count = 1;
    h->builder_state = HOS_AUDIO_SERVING;
    char env[16];
    snprintf(env, sizeof env, "%d", fd);
    setenv(HOS_AUDIO_BLOCK_ENV, env, 1);
    pthread_t t;
    pthread_create(&t, NULL, builder, NULL);

    CHECK(hos_audio_broker_on() && h->attached == 1);
    /* the lists, the Output device row's and HOS_AUDIO_DEVICE's */
    CHECK(hos_audio_broker_output_count() == 2);
    char id[256], name[128];
    CHECK(hos_audio_broker_output_info(1, id, sizeof id, name, sizeof name) && !strcmp(name, "DualSense"));
    CHECK(hos_audio_broker_output_resolve("{0.0.0.00000000}.{pad}") == 1);
    CHECK(hos_audio_broker_out_channels("sdl:x:Speakers") == 6 && hos_audio_broker_out_channels("") == 2);
    const char *named = hos_audio_broker_output_named("Speakers");
    CHECK(named && !strcmp(named, "sdl:x:Speakers") && !hos_audio_broker_output_named("7"));
    /* the output: opened, its frames in the ring, the named one's fallback said */
    CHECK(hos_audio_broker_out_open(2, "sdl:x:Speakers", 0) == 0);
    int16_t pcm[480];
    for (int i = 0; i < 480; i++) pcm[i] = (int16_t)i;
    CHECK(hos_audio_broker_out_write(pcm, 240, 2));
    CHECK(!memcmp(blk + HOS_AUDIO_OUT_AT + (size_t)(h->out_write - 240) % HOS_AUDIO_OUT_FRAMES * 4, pcm, 960));
    CHECK(!hos_audio_broker_out_write(pcm, 240, 6));   /* (not the open's channels) */
    CHECK(hos_audio_broker_out_open(2, "gone", 0) == 1);
    /* the DualSense's sound card by its container; its speaker's stream pulled ahead, then stopped */
    uint8_t c[16];
    memset(c, 7, 16);
    CHECK(hos_audio_broker_output_of_container(c) == 1);
    memset(c, 8, 16);
    CHECK(hos_audio_broker_output_of_container(c) == -1);
    void *s = hos_audio_broker_aux_open(1, 48000, 4, 256, speaker, NULL);
    CHECK(s && hos_audio_broker_aux_is(s) && hos_audio_broker_aux_alive(s));
    CHECK(!hos_audio_broker_aux_open(1, 44100, 4, 256, speaker, NULL));
    hos_sleep_ns(50000000);
    CHECK(pulls > 0 && h->aux[0].write > 0);
    const uint64_t ahead = h->aux[0].write - h->aux_b[0].read;
    CHECK(ahead <= 512 + 512);   /* (twice the device's buffer, give or take a pull) */
    float first;
    memcpy(&first, blk + HOS_AUDIO_AUX_AT, 4);
    CHECK(first == 0.5f);
    hos_audio_broker_aux_close(s);
    const int after = __atomic_load_n(&pulls, __ATOMIC_RELAXED);
    hos_sleep_ns(20000000);
    CHECK(__atomic_load_n(&pulls, __ATOMIC_RELAXED) == after && !h->aux[0].open);
    /* the microphone */
    uint32_t ids[4];
    char names[4][128];
    CHECK(hos_audio_broker_mic_list(ids, names, 4) == 1 && ids[0] == 5 && !strcmp(names[0], "Mic"));
    void *m = hos_audio_broker_mic_open(5, 48000, 1, 0x8010);
    CHECK(m && hos_audio_broker_mic_is(m) && h->mic_token == 5);
    memset(blk + HOS_AUDIO_MIC_AT, 3, 100);
    STORE(&h->mic_write, h->mic_read + 100);
    uint8_t got[200];
    CHECK(hos_audio_broker_mic_available(m) == 100 && hos_audio_broker_mic_read(m, got, 200) == 100 && got[99] == 3);
    hos_audio_broker_mic_close(m);
    /* the builder gone quiet: no longer alive after 2 s */
    quiet = 1;   /* (asked every frame by the mixer: here every 100 ms) */
    int alive = 1;
    for (int i = 0; i < 30 && alive; i++) alive = hos_audio_broker_alive(), hos_sleep_ns(100000000);
    CHECK(!alive);
    stop = 1;
    pthread_join(t, NULL);
    puts("PASS audio broker: output, lists, container, side stream, microphone, quiet builder");
    return 0;
}
