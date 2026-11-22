/* The module longshot/audio (modapi/schema/audio.toml): a mod's own sounds, the API's half. Below it,
   host/modapi/audio_mix.c decodes the files on its own thread and mixes the voices into the game's output (host/nn_audio.c
   calls modaudio_mix after the game's frame); docs/dev/reference/mods-audio.md says how the two fit, assets/modding/docs/audio.md
   is the guide.

     audio.load(path)       the path checked here (relative, '/'-separated, .wav or .ogg), the file read and decoded on the
                            decoding thread (modrt_read_file: inside the mod's folder, no link); a Sound handle at once
     sound.play...(...)     a voice in audio_mix's table; a placed one (playAt, playOn, moveTo) also has its place here:
                            each frame after update (modrt_audio_frame) its gain and side come from the camera (the view
                            the game last built: services_input.c modrt_game_camera_read) and, for playOn, from where its
                            actor is now (actors.c modrt_actor_position: the actor service is watched while a mod holds
                            actors.read, which its Actor handle came with)
     the Sound volume       the mod's row in the Mods tab (settings.c modrt_sound_volume), read when its audio starts and
                            set again when the player moves it (modrt_audio_volume, the menu's thread)

   A Sound is a mod's resource (released: StaleHandleError); a Voice is not released, it ends (its methods answer false).
   Everything runs on the game's main thread at the acquire phase but modrt_audio_volume. */
#include "modrt_internal.h"
#include "audio_mix.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- the mods' entries: audio_mix's owner of each mod that loaded a sound ---- */

static ModAudioRef owner_of(ModRt *m, lsapi_ctx *ctx) {
    ModAudioRef o = {0, 0};
    if (!modaudio_owner(m->id, modrt_sound_volume(m->id), &o)) {
        modrt_message(ctx, "%d mods use longshot/audio already: no room for another", MODAUDIO_OWNERS);
        o.id = 0;
    }
    return o;
}

static ModAudioRef ref(lsapi_handle h) { return (ModAudioRef){h.id, h.generation}; }

/* Which mod a sound is (its owner's id): a handle crosses only within its mod's runtime, and audio_mix keeps each sound's
   owner, so a sound is always the calling mod's; a released one is stale */
static lsapi_status stale(lsapi_ctx *ctx) {
    modrt_message(ctx, "the sound was released");
    return LSAPI_E_STALE_HANDLE;
}

/* A path a mod's sound may have: '/'-separated inside its folder, no empty part, no "." or "..", no '\\' or ':', at most
   255 bytes, ending in .wav or .ogg (any case). 1, or 0 with the message set */
static int path_ok(lsapi_ctx *ctx, lsapi_str path, char *out, size_t cap) {
    if (!path.len || path.len >= cap || path.len > 255) {
        modrt_message(ctx, "path is a file of the mod's folder, 1 to 255 bytes: \"sounds/chime.ogg\"");
        return 0;
    }
    memcpy(out, path.ptr, path.len);
    out[path.len] = 0;
    if (strlen(out) != path.len || strchr(out, '\\') || strchr(out, ':') || out[0] == '/') {
        modrt_message(ctx, "path \"%s\" is not relative to the mod's folder with '/' between folders", out);
        return 0;
    }
    for (const char *p = out; *p;) {
        const char *e = strchr(p, '/');
        const size_t n = e ? (size_t)(e - p) : strlen(p);
        if (!n || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) {
            modrt_message(ctx, "path \"%s\" has an empty, \".\" or \"..\" part: name a file inside the mod's folder", out);
            return 0;
        }
        p += n + (e ? 1 : 0);
    }
    const size_t n = path.len;
    char ext[5] = "";
    for (int i = 0; n >= 5 && i < 4; i++) ext[i] = (char)(out[n - 4 + i] >= 'A' && out[n - 4 + i] <= 'Z' ? out[n - 4 + i] + 32 : out[n - 4 + i]);
    if (strcmp(ext, ".wav") && strcmp(ext, ".ogg")) {
        modrt_message(ctx, "path \"%s\" is not a .wav or .ogg file", out);
        return 0;
    }
    return 1;
}

lsapi_status lsapi_impl_audio_load(lsapi_ctx *ctx, lsapi_str path, lsapi_handle *out) {
    char rel[256], why[200];
    if (!path_ok(ctx, path, rel, sizeof rel)) return LSAPI_E_ARGUMENT;
    const ModAudioRef o = owner_of(ctx->mod, ctx);
    if (!o.id) return LSAPI_E_LIMIT;
    ModAudioRef s;
    if (!modaudio_load(o, ctx->mod->root, rel, &s, why, sizeof why)) {
        modrt_message(ctx, "%s", why);
        return LSAPI_E_LIMIT;
    }
    *out = (lsapi_handle){s.id, s.gen, LSAPI_HANDLE_SOUND};
    return LSAPI_OK;
}

/* ---- the voices' places ---- */

enum { PLACE_NONE, PLACE_AT, PLACE_ON };
static struct {
    uint32_t gen;         /* the voice's (its handle's generation) */
    int kind;
    double at[3];
    uint32_t actor_id, actor_gen;
    double near_m, far_m;
} places[MODAUDIO_VOICES];
static int nplaced;       /* entries in use: modrt_audio_frame does nothing while none is */

/* the last view read whole (a torn read keeps it; no camera keeps every voice where it was heard last) */
static struct { int have; double eye[3], target[3]; } view;

static int range_ok(lsapi_ctx *ctx, const lsapi_play_options *o, double *near_m, double *far_m) {
    *near_m = o->has_near_ ? o->near_ : 2, *far_m = o->has_far_ ? o->far_ : 50;
    if (!(*near_m >= 0.1 && *near_m <= 1000)) {
        modrt_message(ctx, "options.near is from 0.1 to 1000 metres, given %g", *near_m);
        return 0;
    }
    if (!(*far_m > *near_m && *far_m <= 10000)) {
        modrt_message(ctx, "options.far is more than near (%g) and at most 10000 metres, given %g", *near_m, *far_m);
        return 0;
    }
    return 1;
}

static int options_ok(lsapi_ctx *ctx, const lsapi_play_options *o, ModAudioPlay *p) {
    p->volume = o->has_volume ? o->volume : 1, p->pan = o->has_pan ? o->pan : 0, p->pitch = o->has_pitch ? o->pitch : 1;
    p->loop = o->has_loop && o->loop, p->placed = 0;
    if (!(p->volume >= 0 && p->volume <= 2)) return modrt_message(ctx, "options.volume is from 0 to 2, given %g", p->volume), 0;
    if (!(p->pan >= -1 && p->pan <= 1)) return modrt_message(ctx, "options.pan is from -1 to 1, given %g", p->pan), 0;
    if (!(p->pitch >= 0.25 && p->pitch <= 4)) return modrt_message(ctx, "options.pitch is from 0.25 to 4, given %g", p->pitch), 0;
    return 1;
}

static int far_off(const double v[3]) {
    for (int k = 0; k < 3; k++)
        if (!(fabs(v[k]) <= 100000.0)) return 1;   /* (camera.c's CAMERA_FAR: past it is no place in a map) */
    return 0;
}

/* A voice's place now: its gain and side from the view, its actor's position when it has one */
static void place_now(int k) {
    double gain, pan;
    if (places[k].kind == PLACE_ON) {
        double p[3];
        if (modrt_actor_position(places[k].actor_id, places[k].actor_gen, p)) memcpy(places[k].at, p, sizeof p);
    }
    if (!view.have) return;   /* (no camera: where it was heard last) */
    modaudio_spatial(view.eye, view.target, places[k].at, places[k].near_m, places[k].far_m, &gain, &pan);
    modaudio_voice_place((ModAudioRef){(uint32_t)k + 1, places[k].gen}, gain, pan);
}

static void read_view(void) {
    double eye[3], target[3], fov = 0;
    int has_fov = 0;
    const int r = modrt_game_camera_read(eye, target, &fov, &has_fov);
    if (r > 0) {
        view.have = 1;
        memcpy(view.eye, eye, sizeof eye), memcpy(view.target, target, sizeof target);
    } else if (r == 0) {
        view.have = 0;
    }
}

static lsapi_status play(lsapi_ctx *ctx, lsapi_handle sound, int kind, const double at[3], lsapi_handle actor,
                         const lsapi_play_options *options, lsapi_handle *out) {
    ModAudioPlay p;
    double near_m = 2, far_m = 50;
    if (!options_ok(ctx, options, &p)) return LSAPI_E_ARGUMENT;
    if (kind != PLACE_NONE && !range_ok(ctx, options, &near_m, &far_m)) return LSAPI_E_ARGUMENT;
    if (kind == PLACE_AT && far_off(at)) {
        modrt_message(ctx, "the position is more than 100000 m from the world's origin");
        return LSAPI_E_ARGUMENT;
    }
    p.placed = kind != PLACE_NONE;
    ModAudioRef v;
    char why[200];
    const int r = modaudio_play(ref(sound), &p, &v, why, sizeof why);
    if (r < 0) return stale(ctx);
    if (r == 0) {
        modrt_message(ctx, "%s", why);
        return LSAPI_E_LIMIT;
    }
    if (kind != PLACE_NONE && v.id && modaudio_voice_playing(v)) {
        const int k = (int)v.id - 1;
        if (places[k].kind == PLACE_NONE) nplaced++;
        places[k].gen = v.gen, places[k].kind = kind, places[k].near_m = near_m, places[k].far_m = far_m;
        places[k].actor_id = actor.id, places[k].actor_gen = actor.generation;
        if (kind == PLACE_AT) memcpy(places[k].at, at, sizeof places[k].at);
        else if (!modrt_actor_position(actor.id, actor.generation, places[k].at)) {
            /* (an actor gone or with no position yet: at the camera until it has one, heard in the middle) */
            if (view.have) memcpy(places[k].at, view.eye, sizeof places[k].at);
            else memset(places[k].at, 0, sizeof places[k].at);
        }
        read_view();
        place_now(k);   /* (heard from its place from its first audio frame, not the next game frame's) */
    }
    *out = (lsapi_handle){v.id, v.gen, LSAPI_HANDLE_VOICE};
    return LSAPI_OK;
}

lsapi_status lsapi_impl_audio_play(lsapi_ctx *ctx, lsapi_handle sound, const lsapi_play_options *options, lsapi_handle *out) {
    const lsapi_handle none = {0, 0, LSAPI_HANDLE_ACTOR};
    return play(ctx, sound, PLACE_NONE, NULL, none, options, out);
}

lsapi_status lsapi_impl_audio_play_at(lsapi_ctx *ctx, lsapi_handle sound, const lsapi_vec3 *position,
                                      const lsapi_play_options *options, lsapi_handle *out) {
    const double at[3] = {position->x, position->y, position->z};
    const lsapi_handle none = {0, 0, LSAPI_HANDLE_ACTOR};
    return play(ctx, sound, PLACE_AT, at, none, options, out);
}

lsapi_status lsapi_impl_audio_play_on(lsapi_ctx *ctx, lsapi_handle sound, lsapi_handle actor,
                                      const lsapi_play_options *options, lsapi_handle *out) {
    return play(ctx, sound, PLACE_ON, NULL, actor, options, out);
}

/* ---- Sound's methods ---- */

lsapi_status lsapi_impl_sound_state(lsapi_ctx *ctx, lsapi_handle self, lsapi_sound_state *out) {
    const int st = modaudio_sound_state(ref(self), NULL, NULL, 0);
    if (st < 0) return stale(ctx);
    *out = st == MODAUDIO_READY ? LSAPI_SOUND_STATE_READY : st == MODAUDIO_FAILED ? LSAPI_SOUND_STATE_FAILED
                                                                                 : LSAPI_SOUND_STATE_LOADING;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_sound_failure(lsapi_ctx *ctx, lsapi_handle self, lsapi_str *out) {
    static char why[200];   /* (valid until the next call: the adapter copies it at once) */
    if (modaudio_sound_state(ref(self), NULL, why, sizeof why) < 0) return stale(ctx);
    *out = (lsapi_str){why, strlen(why)};
    return LSAPI_OK;
}

lsapi_status lsapi_impl_sound_duration(lsapi_ctx *ctx, lsapi_handle self, bool *present, double *out) {
    double seconds = 0;
    const int st = modaudio_sound_state(ref(self), &seconds, NULL, 0);
    if (st < 0) return stale(ctx);
    *present = st == MODAUDIO_READY;
    *out = seconds;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_sound_release(lsapi_ctx *ctx, lsapi_handle self) {
    (void)ctx;
    modaudio_sound_release(ref(self));
    return LSAPI_OK;
}

/* ---- Voice's methods: an ended voice answers false ---- */

lsapi_status lsapi_impl_voice_playing(lsapi_ctx *ctx, lsapi_handle self, bool *out) {
    (void)ctx;
    *out = modaudio_voice_playing(ref(self)) != 0;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_voice_stop(lsapi_ctx *ctx, lsapi_handle self) {
    (void)ctx;
    modaudio_voice_stop(ref(self));
    return LSAPI_OK;
}

static lsapi_status set(lsapi_ctx *ctx, lsapi_handle self, int what, double v, double lo, double hi, const char *name,
                        bool *out) {
    if (!(v >= lo && v <= hi)) {
        modrt_message(ctx, "%s is from %g to %g, given %g", name, lo, hi, v);
        return LSAPI_E_ARGUMENT;
    }
    *out = modaudio_voice_set(ref(self), what, v) != 0;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_voice_set_volume(lsapi_ctx *ctx, lsapi_handle self, double volume, bool *out) {
    return set(ctx, self, MODAUDIO_SET_VOLUME, volume, 0, 2, "volume", out);
}

lsapi_status lsapi_impl_voice_set_pan(lsapi_ctx *ctx, lsapi_handle self, double pan, bool *out) {
    return set(ctx, self, MODAUDIO_SET_PAN, pan, -1, 1, "pan", out);
}

lsapi_status lsapi_impl_voice_set_pitch(lsapi_ctx *ctx, lsapi_handle self, double pitch, bool *out) {
    return set(ctx, self, MODAUDIO_SET_PITCH, pitch, 0.25, 4, "pitch", out);
}

lsapi_status lsapi_impl_voice_move_to(lsapi_ctx *ctx, lsapi_handle self, const lsapi_vec3 *position, bool *out) {
    const double at[3] = {position->x, position->y, position->z};
    if (far_off(at)) {
        modrt_message(ctx, "the position is more than 100000 m from the world's origin");
        return LSAPI_E_ARGUMENT;
    }
    const ModAudioRef v = ref(self);
    *out = modaudio_voice_playing(v) != 0;
    if (!*out || !v.id || v.id > MODAUDIO_VOICES) return LSAPI_OK;
    const int k = (int)v.id - 1;
    if (places[k].kind == PLACE_NONE || places[k].gen != v.gen) {   /* (a voice of play(): placed from now on) */
        if (places[k].kind == PLACE_NONE) nplaced++;
        places[k].near_m = 2, places[k].far_m = 50;
    }
    places[k].gen = v.gen, places[k].kind = PLACE_AT;
    memcpy(places[k].at, at, sizeof at);
    read_view();
    place_now(k);
    return LSAPI_OK;
}

/* ---- each frame, and a mod's end ---- */

void modrt_audio_frame(void) {
    if (!nplaced) return;
    read_view();
    for (int k = 0; k < MODAUDIO_VOICES; k++) {
        if (places[k].kind == PLACE_NONE) continue;
        if (!modaudio_voice_playing((ModAudioRef){(uint32_t)k + 1, places[k].gen})) {   /* (ended: its place goes) */
            places[k].kind = PLACE_NONE;
            nplaced--;
            continue;
        }
        place_now(k);
    }
}

void modrt_audio_gone(ModRt *m) {
    modaudio_owner_gone(m->id);   /* (its voices end at once: their places go at the next frame) */
}

void modrt_audio_volume(const char *id) { modaudio_volume(id, modrt_sound_volume(id)); }
