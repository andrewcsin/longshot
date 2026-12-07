/* The game's reverb, delay and biquad filter calls on a sub mix, through the real HLE entry points, RequestUpdate's
   commit and the mixer's effects_frame (tests/test_audio_effects.py cuts them from host/nn_audio.c). Synthetic
   memory, authored samples; no game, SDK or audio device. A call host/nn_audio.c does not implement is the generic
   import stub's: x0 = 0 and nothing else, as the game gets it.
   usage: audio_effects_test [all | dry]   (dry: run with HOS_AUDIO_NO_EFFECTS=1, every mix left as it is) */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct { uint64_t x[32], vreg[32][2]; } Ctx;
typedef int CRITICAL_SECTION;
static void InitializeCriticalSection(int *lock) { *lock = 0; }
static void EnterCriticalSection(int *lock) { CHECK(!*lock); *lock = 1; }
static void LeaveCriticalSection(int *lock) { CHECK(*lock); *lock = 0; }
static void hos_log(const char *format, ...) { (void)format; }
#define HLE(name) void imp_##name(Ctx *c)
#define ARG(n) (c->x[n])
#define RET(value) (c->x[0] = (uint64_t)(value))
#define GP(value) ((void *)(uintptr_t)(value))
#define G64(value) (*(uint64_t *)GP(value))
#define G32(value) (*(uint32_t *)GP(value))
#include "audio_effects.inc"

#define ADD_REVERB imp__ZN2nn5audio9AddReverbEPNS0_19AudioRendererConfigEPNS0_10ReverbTypeEPvmPNS0_10SubMixTypeEi
#define REVERB_IO imp__ZN2nn5audio20SetReverbInputOutputEPNS0_10ReverbTypeEPKaS4_i
#define REVERB_ENABLED imp__ZN2nn5audio16SetReverbEnabledEPNS0_10ReverbTypeEb
#define REVERB_EARLY_MODE imp__ZN2nn5audio18SetReverbEarlyModeEPNS0_10ReverbTypeENS1_9EarlyModeE
#define REVERB_LATE_MODE imp__ZN2nn5audio17SetReverbLateModeEPNS0_10ReverbTypeENS1_8LateModeE
#define REVERB_EARLY_GAIN imp__ZN2nn5audio18SetReverbEarlyGainEPNS0_10ReverbTypeEf
#define REVERB_LATE_GAIN imp__ZN2nn5audio17SetReverbLateGainEPNS0_10ReverbTypeEf
#define REVERB_GAIN imp__ZN2nn5audio19SetReverbReverbGainEPNS0_10ReverbTypeEf
#define REVERB_OUT_GAIN imp__ZN2nn5audio16SetReverbOutGainEPNS0_10ReverbTypeEf
#define REVERB_DRY_GAIN imp__ZN2nn5audio16SetReverbDryGainEPNS0_10ReverbTypeEf
#define REVERB_HF imp__ZN2nn5audio32SetReverbHighFrequencyDecayRatioEPNS0_10ReverbTypeEf
#define REVERB_DECAY imp__ZN2nn5audio18SetReverbDecayTimeEPNS0_10ReverbTypeENS_8TimeSpanE
#define REVERB_PREDELAY imp__ZN2nn5audio21SetReverbPredelayTimeEPNS0_10ReverbTypeENS_8TimeSpanE
#define ADD_DELAY imp__ZN2nn5audio8AddDelayEPNS0_19AudioRendererConfigEPNS0_9DelayTypeEPvmPNS0_10SubMixTypeENS_8TimeSpanEi
#define DELAY_IO imp__ZN2nn5audio19SetDelayInputOutputEPNS0_9DelayTypeEPKaS4_i
#define DELAY_TIME imp__ZN2nn5audio12SetDelayTimeEPNS0_9DelayTypeENS_8TimeSpanE
#define DELAY_GET_TIME imp__ZN2nn5audio12GetDelayTimeEPKNS0_9DelayTypeE
#define DELAY_IN_GAIN imp__ZN2nn5audio14SetDelayInGainEPNS0_9DelayTypeEf
#define DELAY_FEEDBACK imp__ZN2nn5audio20SetDelayFeedbackGainEPNS0_9DelayTypeEf
#define ADD_BIQUAD imp__ZN2nn5audio15AddBiquadFilterEPNS0_19AudioRendererConfigEPNS0_16BiquadFilterTypeEPNS0_10SubMixTypeE
#define BIQUAD_IO imp__ZN2nn5audio26SetBiquadFilterInputOutputEPNS0_16BiquadFilterTypeEPKaS4_i
#define BIQUAD_PARAM imp__ZN2nn5audio24SetBiquadFilterParameterEPNS0_16BiquadFilterTypeERKNS0_22TBiquadFilterParameterIfEE

static uint64_t mix_object, effect_object;
static int M;   /* the scenario's mix (each its own: the effects added before stay on theirs) */
static uint8_t work[64];
static int8_t ins[2] = {0, 1}, outs[2] = {0, 1};

static uint64_t call(void (*fn)(Ctx *), uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5,
                     uint64_t a6) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = a0; c.x[1] = a1; c.x[2] = a2; c.x[3] = a3; c.x[4] = a4; c.x[5] = a5; c.x[6] = a6;
    fn(&c);
    return c.x[0];
}
static void with_float(void (*fn)(Ctx *), float f) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = (uintptr_t)&effect_object;
    memcpy(&c.vreg[0][0], &f, 4);
    fn(&c);
}
#define EFFECT (uint64_t)(uintptr_t)&effect_object
static void reset(int buffers) {
    M++;
    effect_object = mix_object = 0;
    memset(&mixes[M], 0, sizeof mixes[M]);
    mixes[M].used = 1;
    mixes[M].buffers = buffers;
    mixes[M].volume = 1;
    put_handle((uint64_t)(uintptr_t)&mix_object, K_MIX, M);
}
static void update(void) {   /* RequestUpdateAudioRenderer's part: the queued changes applied, under the lock */
    au_lock();
    commit();
    au_unlock();
}
static void frame(const float *in, int n) {   /* one frame through the mix's effects: in (one value per buffer) */
    for (int b = 0; b < mixes[M].buffers; b++)
        for (int i = 0; i < FRAME; i++) mixes[M].buf[b][i] = in && i == 0 && b < n ? in[b] : 0.0f;
    au_lock();
    effects_frame(M);
    au_unlock();
}
static int nonzero_after(int b, int from) {
    for (int i = from; i < FRAME; i++)
        if (fabsf(mixes[M].buf[b][i]) > 1e-6f) return i;
    return -1;
}
static double energy(int b) {
    double e = 0;
    for (int i = 0; i < FRAME; i++) e += (double)mixes[M].buf[b][i] * mixes[M].buf[b][i];
    return e;
}

/* A reverb on a stereo sub mix: the impulse comes through dry, its early reflections follow on the samples the
   console's tables give, and a tail rings on after the input stops and dies away. */
static void reverb(int dry_only) {
    reset(2);
    CHECK(call(ADD_REVERB, 0, EFFECT, (uintptr_t)work, sizeof work, (uintptr_t)&mix_object, 2, 0) == 0);
    call(REVERB_IO, EFFECT, (uintptr_t)ins, (uintptr_t)outs, 2, 0, 0, 0);
    call(REVERB_EARLY_MODE, EFFECT, 0, 0, 0, 0, 0, 0);   /* (small room) */
    call(REVERB_LATE_MODE, EFFECT, 1, 0, 0, 0, 0, 0);    /* (hall) */
    call(REVERB_PREDELAY, EFFECT, 0, 0, 0, 0, 0, 0);
    call(REVERB_DECAY, EFFECT, 2000000000ull, 0, 0, 0, 0, 0);   /* 2 s */
    with_float(REVERB_EARLY_GAIN, 1.0f);
    with_float(REVERB_LATE_GAIN, 0.7f);
    with_float(REVERB_GAIN, 1.0f);
    with_float(REVERB_OUT_GAIN, 1.0f);
    with_float(REVERB_DRY_GAIN, 1.0f);
    with_float(REVERB_HF, 0.6f);
    call(REVERB_ENABLED, EFFECT, 1, 0, 0, 0, 0, 0);
    update();
    const float impulse[2] = {0.5f, 0.0f};
    frame(impulse, 2);
    CHECK(fabsf(mixes[M].buf[0][0] - 0.5f) < 1e-4f);   /* the dry impulse, as it was */
    if (dry_only) {   /* HOS_AUDIO_NO_EFFECTS=1: nothing more, ever */
        CHECK(nonzero_after(0, 1) < 0 && nonzero_after(1, 0) < 0);
        for (int f = 0; f < 40; f++) {
            frame(NULL, 0);
            CHECK(energy(0) == 0 && energy(1) == 0);
        }
        return;
    }
    /* early reflections: left gets taps 0, 1, 4, 6 and 7 (the right 2, 3, 5, 8 and 9); small room: 0 ms then 3.5,
       2.7, 7.9 and 8.4 ms, a sample after the input as it goes in first: samples 1, 169, 131, 380, 404 */
    CHECK(nonzero_after(0, 1) == 1);
    CHECK(nonzero_after(0, 2) == 131);
    CHECK(nonzero_after(1, 0) == 135);   /* (right: 2.8 ms) */
    double early = energy(0) + energy(1) - 0.25;
    double tail = 0, late = 0;
    for (int f = 1; f < 600; f++) {
        frame(NULL, 0);
        for (int b = 0; b < 2; b++)
            for (int i = 0; i < FRAME; i++) CHECK(isfinite(mixes[M].buf[b][i]) && fabsf(mixes[M].buf[b][i]) < 2.0f);
        if (f >= 20 && f < 100) tail += energy(0) + energy(1);
        if (f >= 560) late += energy(0) + energy(1);
    }
    CHECK(early > 1e-3);
    CHECK(tail > 1e-4);           /* it rings on: the reverb was there */
    CHECK(late < tail * 1e-3);    /* and dies away (2 s: -60 dB) */
    /* switched off: the input as it is, and on again it starts over (the SDK initialises it) */
    call(REVERB_ENABLED, EFFECT, 0, 0, 0, 0, 0, 0);
    update();
    const float step[2] = {0.25f, -0.25f};
    frame(step, 2);
    CHECK(mixes[M].buf[0][0] == 0.25f && mixes[M].buf[1][0] == -0.25f && nonzero_after(0, 1) < 0);
}

/* A mono reverb: all four late lines reach its one channel (the console mixes them down; one line only was Eden's). */
static void reverb_mono_late(void) {
    reset(1);
    CHECK(call(ADD_REVERB, 0, EFFECT, (uintptr_t)work, sizeof work, (uintptr_t)&mix_object, 1, 0) == 0);
    call(REVERB_IO, EFFECT, (uintptr_t)ins, (uintptr_t)outs, 1, 0, 0, 0);
    call(REVERB_LATE_MODE, EFFECT, 0, 0, 0, 0, 0, 0);    /* (room: lines of 53.95, 79.19, 116.24 and 130.62 ms) */
    call(REVERB_DECAY, EFFECT, 1000000000ull, 0, 0, 0, 0, 0);
    with_float(REVERB_LATE_GAIN, 1.0f);
    with_float(REVERB_GAIN, 1.0f);
    with_float(REVERB_OUT_GAIN, 1.0f);
    with_float(REVERB_DRY_GAIN, 0.0f);
    with_float(REVERB_HF, 1.0f);
    update();   /* (enabled as added) */
    const float impulse[1] = {0.5f};
    frame(impulse, 1);
    /* at once, each line's all-pass passes 0.6 of what goes in (colouration 0): four lines' worth, 4 x 0.6 x 0.5 */
    CHECK(fabsf(mixes[M].buf[0][0] - 1.2f) < 1e-3f);
}

/* A delay: the impulse dry at once, its echo the delay time later, the echo's echo fed back, nothing between. */
static void delay(void) {
    reset(1);
    CHECK(call(ADD_DELAY, 0, EFFECT, (uintptr_t)work, sizeof work, (uintptr_t)&mix_object, 500000000ull, 1) == 0);
    call(DELAY_IO, EFFECT, (uintptr_t)ins, (uintptr_t)outs, 1, 0, 0, 0);
    call(DELAY_TIME, EFFECT, 100000000ull, 0, 0, 0, 0, 0);   /* 100 ms: 4800 samples, 20 frames */
    CHECK(call(DELAY_GET_TIME, EFFECT, 0, 0, 0, 0, 0, 0) == 100000000ull);
    with_float(DELAY_IN_GAIN, 1.0f);
    with_float(DELAY_FEEDBACK, 0.5f);
    update();
    const float impulse[1] = {0.5f};
    frame(impulse, 1);
    CHECK(fabsf(mixes[M].buf[0][0] - 0.5f) < 1e-4f && nonzero_after(0, 1) < 0);
    for (int f = 1; f < 20; f++) {
        frame(NULL, 0);
        CHECK(nonzero_after(0, 0) < 0);   /* (nothing before the echo) */
    }
    frame(NULL, 0);
    CHECK(fabsf(mixes[M].buf[0][0] - 0.5f) < 1e-3f && nonzero_after(0, 1) < 0);   /* the echo, the delay time on */
    for (int f = 21; f < 40; f++) frame(NULL, 0);
    frame(NULL, 0);
    CHECK(fabsf(mixes[M].buf[0][0] - 0.25f) < 1e-3f);   /* fed back: 0.5 x 0.5 (mono: the feedback gain as set) */
}

/* A biquad filter on both buffers: b0 = 0.5, the rest 0, halves them; its parameter's bool off, the input passes. */
static void biquad(void) {
    reset(2);
    CHECK(call(ADD_BIQUAD, 0, EFFECT, (uintptr_t)&mix_object, 0, 0, 0, 0) == 0);
    call(BIQUAD_IO, EFFECT, (uintptr_t)ins, (uintptr_t)outs, 2, 0, 0, 0);
    struct { uint8_t on, pad[3]; float b[3], a[2]; } p = {1, {0}, {0.5f, 0, 0}, {0, 0}};
    call(BIQUAD_PARAM, EFFECT, (uintptr_t)&p, 0, 0, 0, 0, 0);
    update();
    const float step[2] = {0.5f, -0.25f};
    frame(step, 2);
    CHECK(fabsf(mixes[M].buf[0][0] - 0.25f) < 1e-4f && fabsf(mixes[M].buf[1][0] + 0.125f) < 1e-4f);
    p.on = 0;
    call(BIQUAD_PARAM, EFFECT, (uintptr_t)&p, 0, 0, 0, 0, 0);
    update();
    frame(step, 2);
    CHECK(mixes[M].buf[0][0] == 0.5f && mixes[M].buf[1][0] == -0.25f);
}

int main(int argc, char **argv) {
    const int dry = argc > 1 && !strcmp(argv[1], "dry");
    reverb(dry);
    if (dry) {
        puts("ok: HOS_AUDIO_NO_EFFECTS=1 leaves the mix dry");
        return 0;
    }
    reverb_mono_late();
    delay();
    biquad();
    puts("ok: reverb, delay and biquad filter on a sub mix");
    return 0;
}
