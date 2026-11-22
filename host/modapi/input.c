/* longshot/input (Modding API spec 9.9): the API's half of the controller for script mods. The game's half is
   services_input.c (host/game/pad.h over host/nn_hid.c, the rumble of host/pad_sdl.c, the mouse of host/display.c);
   docs/dev/reference/mods-input.md says where each piece comes from, assets/modding/docs/input.md is the authors' guide.

     input.action(setting)       a keybind setting of the mod's manifest (input.read: it reads a key): its key (the
                                 setting's value) or its controller chord ("pad") held. Evaluated once a frame, after
                                 update (modrt_input_frame), where its pressed and released fire (orders 14 and 15, after
                                 settings.changed and permissions.changed). `consume` keeps the chord's buttons from the
                                 game while the chord holds it, from the next read on (input.write).
     input.pad.state()           the player's controller at the game's last read, before any mod (frozen per frame by the
                                 adapter). The game's reads are recorded while a running mod holds input.read or input.write
                                 (modrt_input_settle), so the first state() of a mod already sees the controller.
     input.pad.intercept(f)      the filters (bindings.c lsapi_host_filter) run on a draft of that state after the actions;
                                 what they leave is what the game reads until the next frame (game_pad_set): at most one
                                 frame late, and only while a filter is on. A cancelled draft gives the game nothing.
     input.press(b, {seconds})   a button held for the game until a time, added at every read (game_pad_press); kept per
                                 mod, so a stopped mod's presses are taken back.
     input.rumble(...)           the player's controller rumbles (over the game's own, which resumes), 10 a second a mod;
                                 a stopped mod's rumble ends.
     input.pointer.capture()     the mouse's movement, taken from the game's mouse look while the mod has an open window or
                                 holds the camera (the look leaves it then: game_pointer_hold), given as `moved` (order 16).

   Everything here runs on the game's main thread at the acquire phase. With no mod holding an input permission and none of
   these in use, modrt_input_frame and modrt_input_settle look at the running mods' grants and return, and the game's read
   costs one relaxed load (host/game/pad.h). */
#include "modrt_internal.h"
#include "ui.h"

#include <stdio.h>
#include <string.h>

#define ACTIONS 64            /* actions of all mods at once */
#define ACTIONS_A_MOD 16      /* actions of one mod at once (each reads a key: bounded) */
#define PRESS_RECORDS 256     /* presses held at once, all mods together */
#define PRESSES_A_FRAME 64    /* input.press calls of one mod in one frame (more: LimitError) */
#define RUMBLES_A_SECOND 10

typedef struct {
    ModRt *m;                 /* NULL: free */
    uint32_t gen;
    char key[24];             /* "" none, or a name the host does not know (never held by key) */
    uint32_t chord;           /* lsapi_pad_button bits; 0 none */
    int consume, held, by_pad;
    int wait_up;              /* (its key or chord held from while the input was not the game's: no press until let go) */
    int pressed_once;         /* (its first press is logged: the log says whether the player's key reached it) */
    char setting[64];         /* (its keybind setting's id, for the log) */
} Action;

typedef struct {
    ModRt *m;
    uint32_t gen;
} Capture;

typedef struct {
    ModRt *m;                 /* NULL: free */
    int button;
    int64_t until;
} Press;

typedef struct { ModRt *m; int64_t frame; int presses; int64_t second; int rumbles; } Count;

static Action actions[ACTIONS];
static Capture captures[ACTIONS];
static Press presses[PRESS_RECORDS];
static Count counts[ACTIONS];
static uint32_t next_gen;
static int nlive;             /* actions and captures live */
static int pad_watching, camera_watching, published, pointer_on;
static int64_t pad_frame = -1;
static ModRtPad pad_now;
static int have_pad;
static ModRt *rumble_owner;   /* the mod whose rumble plays now (until rumble_until), ended with its stop */
static int64_t rumble_until;

static uint32_t gen_of(void) {
    if (!++next_gen) ++next_gen;
    return next_gen;
}

static int granted(const ModRt *m, lsapi_permission p) { return (m->granted >> p & 1u) != 0; }

/* The player's controller in this frame, read once a frame (state() and the frame's work see the same). A torn copy keeps
   the last frame's */
static int pad_read(ModRtPad *out) {
    if (pad_frame != modrt_frame_no) {
        pad_frame = modrt_frame_no;
        ModRtPad p;
        const int r = pad_watching ? modrt_game_pad_read(&p) : 0;
        if (r > 0) pad_now = p, have_pad = 1;
        else if (r == 0) memset(&pad_now, 0, sizeof pad_now), have_pad = 0;
    }
    *out = pad_now;
    return have_pad;
}

static Count *counter(ModRt *m) {
    int free_slot = -1;
    for (int i = 0; i < ACTIONS; i++) {
        if (counts[i].m == m) return &counts[i];
        if (!counts[i].m && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) return NULL;
    memset(&counts[free_slot], 0, sizeof counts[free_slot]);
    counts[free_slot].m = m;
    return &counts[free_slot];
}

static int same_name(const char *a, const char *b, size_t n) {   /* (ASCII, any case: "L+R" is "l+r") */
    for (size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y || !y) return 0;
    }
    return !b[n];
}

/* A chord's buttons by lsapi_pad_button's names (any case), joined with '+': 1, or 0 when a name is not one */
static int parse_chord(const char *text, uint32_t *out) {
    *out = 0;
    while (*text) {
        const char *end = strchr(text, '+');
        const size_t n = end ? (size_t)(end - text) : strlen(text);
        int found = -1;
        for (int i = 0; i < LSAPI_PAD_BUTTON_COUNT && found < 0; i++)
            if (same_name(text, lsapi_pad_button_names[i], n)) found = i;
        if (found < 0) return 0;
        *out |= 1u << found;
        text += n + (end ? 1 : 0);
        if (end && !*text) return 0;
    }
    return 1;
}

static Action *action_of(ModRt *m, lsapi_handle h) {
    for (int i = 0; i < ACTIONS; i++)
        if (actions[i].m == m && actions[i].gen == h.generation && (uint32_t)i + 1 == h.id) return &actions[i];
    return NULL;
}

static Capture *capture_of(ModRt *m, lsapi_handle h) {
    for (int i = 0; i < ACTIONS; i++)
        if (captures[i].m == m && captures[i].gen == h.generation && (uint32_t)i + 1 == h.id) return &captures[i];
    return NULL;
}

/* The buttons the actions keep from the game: a consuming action's chord while the chord holds it (not its key) */
static uint32_t consumed(void) {
    uint32_t c = 0;
    for (int i = 0; i < ACTIONS; i++)
        if (actions[i].m && actions[i].consume && actions[i].held && actions[i].by_pad) c |= actions[i].chord;
    return c;
}

static int live_captures(void) {
    for (int i = 0; i < ACTIONS; i++)
        if (captures[i].m) return 1;
    return 0;
}

void modrt_input_settle(void) {
    int want_pad = 0, want_camera = 0;
    for (int k = 0; k < modrt_nrunning; k++) {
        const ModRt *m = modrt_running[k];
        if (m->stopped) continue;
        want_pad |= granted(m, LSAPI_PERM_INPUT_READ) || granted(m, LSAPI_PERM_INPUT_WRITE);
        /* (ui.hud too: a World root is placed through the view: ui.c, camera.c modrt_camera_project; and audio: a placed
           sound is heard from it, audio.c) */
        want_camera |= granted(m, LSAPI_PERM_STATE_READ) || granted(m, LSAPI_PERM_CAMERA_WRITE) || granted(m, LSAPI_PERM_UI_HUD) ||
                       granted(m, LSAPI_PERM_AUDIO);
    }
    if (want_pad != pad_watching) {
        modrt_game_pad_watch(want_pad);
        pad_watching = want_pad, pad_frame = -1, have_pad = 0;
    }
    if (want_camera != camera_watching) {
        modrt_game_camera_watch(want_camera);
        camera_watching = want_camera;
    }
    /* nothing of a mod's left: the game reads the controller as it always did, and its mouse look has the mouse */
    if (published && !modrt_filter_subscribed(LSAPI_FILTER_INPUT_PAD_INTERCEPT) && !consumed()) {
        modrt_game_pad_publish(0, NULL, 0);
        published = 0;
    }
    if (pointer_on && !live_captures()) {
        modrt_game_pointer_hold(0);
        pointer_on = 0;
    }
}

lsapi_status lsapi_impl_input_action(lsapi_ctx *ctx, lsapi_str setting, const lsapi_action_options *options,
                                     lsapi_handle *out) {
    ModRt *m = ctx->mod;
    char name[160], key[64], pad[96];
    if (setting.len >= sizeof name) {
        modrt_message(ctx, "no keybind setting \"%.40s...\" in mod.json's \"settings\"", setting.ptr);
        return LSAPI_E_UNKNOWN_NAME;
    }
    memcpy(name, setting.ptr, setting.len);
    name[setting.len] = 0;
    const int found = modrt_keybind_setting(m->id, name, key, sizeof key, pad, sizeof pad);
    if (found == 0) {
        modrt_message(ctx, "no setting \"%s\" in mod.json's \"settings\"", name);
        return LSAPI_E_UNKNOWN_NAME;
    }
    if (found < 0) {
        modrt_message(ctx, "the setting \"%s\" is not a keybind (its \"type\" is not \"keybind\")", name);
        return LSAPI_E_ARGUMENT;
    }
    uint32_t chord = 0;
    if (pad[0] && !parse_chord(pad, &chord)) {
        modrt_message(ctx, "the setting \"%s\"'s \"pad\" is \"%s\": PadButton names joined with +, such as \"l+r\"", name, pad);
        return LSAPI_E_ARGUMENT;
    }
    const int consume = options->has_consume && options->consume;
    if (consume && !lsapi_host_granted(ctx, LSAPI_PERM_INPUT_WRITE)) {
        modrt_message(ctx, "consume needs the permission \"input.write\": the mod's mod.json must ask for it in "
                      "\"permissions\", and the player must grant it");
        modrt_error_fields(ctx, "input.write", NULL);
        return LSAPI_E_PERMISSION;
    }
    int mine = 0, slot = -1;
    for (int i = 0; i < ACTIONS; i++) {
        mine += actions[i].m == m;
        if (!actions[i].m && slot < 0) slot = i;
    }
    if (mine >= ACTIONS_A_MOD || slot < 0) {
        modrt_message(ctx, mine >= ACTIONS_A_MOD ? "a mod may have %d actions at once" : "the mods have %d actions at once "
                      "already", mine >= ACTIONS_A_MOD ? ACTIONS_A_MOD : ACTIONS);
        return LSAPI_E_LIMIT;
    }
    Action *a = &actions[slot];
    memset(a, 0, sizeof *a);
    a->m = m, a->gen = gen_of(), a->chord = chord, a->consume = consume;
    snprintf(a->key, sizeof a->key, "%s", key);
    snprintf(a->setting, sizeof a->setting, "%s", name);
    nlive++;
    *out = (lsapi_handle){(uint32_t)slot + 1, a->gen};
    /* (what holds it, as the game will read it: the setting's value, the player's choice or mod.json's default) */
    if (key[0] && pad[0]) hos_log_at(MODRT_LOG_INFO, "mods: %s: action %s on key %s and pad %s", m->id, name, key, pad);
    else if (key[0] || pad[0]) hos_log_at(MODRT_LOG_INFO, "mods: %s: action %s on %s %s", m->id, name, key[0] ? "key" : "pad",
                                          key[0] ? key : pad);
    else hos_log_at(MODRT_LOG_INFO, "mods: %s: action %s on no key and no pad: nothing holds it", m->id, name);
    if (key[0] && modrt_game_key_down(key) < 0)
        hos_log_at(MODRT_LOG_WARN, "mod runtime: %s: the action \"%s\"'s key \"%s\" is not a key Longshot knows: only its "
                   "controller buttons hold it", m->id, name, key);
    return LSAPI_OK;
}

lsapi_status lsapi_impl_action_held(lsapi_ctx *ctx, lsapi_handle self, bool *out) {
    const Action *a = action_of(ctx->mod, self);
    if (!a) {
        modrt_message(ctx, "the action was released");
        return LSAPI_E_STALE_HANDLE;
    }
    *out = a->held != 0;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_action_release(lsapi_ctx *ctx, lsapi_handle self) {
    Action *a = action_of(ctx->mod, self);
    if (a) {
        memset(a, 0, sizeof *a);
        nlive--;
    }
    return LSAPI_OK;
}

/* A button's end over every mod's presses still held: what the game's hook holds it until */
static int64_t press_end(int button, int64_t now) {
    int64_t end = 0;
    for (int i = 0; i < PRESS_RECORDS; i++)
        if (presses[i].m && presses[i].button == button && presses[i].until > now && presses[i].until > end)
            end = presses[i].until;
    return end;
}

lsapi_status lsapi_impl_input_press(lsapi_ctx *ctx, lsapi_pad_button button, const lsapi_press_options *options) {
    const double seconds = options->has_seconds ? options->seconds : 0.1;
    if (!(seconds >= 0.01 && seconds <= 60)) {
        modrt_message(ctx, "seconds is from 0.01 to 60, given %g", seconds);
        return LSAPI_E_ARGUMENT;
    }
    Count *c = counter(ctx->mod);
    if (c && c->frame != modrt_frame_no) c->frame = modrt_frame_no, c->presses = 0;
    if (!c || ++c->presses > PRESSES_A_FRAME) {
        modrt_message(ctx, "a mod may press %d times a frame", PRESSES_A_FRAME);
        return LSAPI_E_LIMIT;
    }
    const int64_t now = hos_now_ns(), until = now + (int64_t)(seconds * 1e9);
    int slot = -1;
    for (int i = 0; i < PRESS_RECORDS && slot < 0; i++)
        if (!presses[i].m || presses[i].until <= now) slot = i;
    if (slot < 0) {
        modrt_message(ctx, "the mods hold %d presses at once already", PRESS_RECORDS);
        return LSAPI_E_LIMIT;
    }
    presses[slot] = (Press){ctx->mod, (int)button, until};
    modrt_game_pad_press((int)button, until);
    return LSAPI_OK;
}

lsapi_status lsapi_impl_input_rumble(lsapi_ctx *ctx, const lsapi_rumble_options *options) {
    const double strength = options->has_strength ? options->strength : 0.5;
    const double seconds = options->has_seconds ? options->seconds : 0.2;
    if (!(strength >= 0 && strength <= 1)) {
        modrt_message(ctx, "strength is from 0 to 1, given %g", strength);
        return LSAPI_E_ARGUMENT;
    }
    if (!(seconds >= 0.01 && seconds <= 2)) {
        modrt_message(ctx, "seconds is from 0.01 to 2, given %g", seconds);
        return LSAPI_E_ARGUMENT;
    }
    Count *c = counter(ctx->mod);
    const int64_t now = hos_now_ns();
    if (c && c->second != now / 1000000000LL) c->second = now / 1000000000LL, c->rumbles = 0;
    if (!c || ++c->rumbles > RUMBLES_A_SECOND) return LSAPI_OK;   /* (dropped, not refused: the guide says so) */
    rumble_owner = ctx->mod, rumble_until = now + (int64_t)(seconds * 1e9);
    modrt_game_rumble(strength, (int)(seconds * 1000));
    return LSAPI_OK;
}

lsapi_status lsapi_impl_input_pad_state(lsapi_ctx *ctx, lsapi_pad_state *out) {
    (void)ctx;
    ModRtPad p;
    memset(out, 0, sizeof *out);
    out->frame = modrt_frame_no;
    if (!pad_read(&p)) return LSAPI_OK;   /* (not read yet since watching: no controller, all at rest) */
    out->connected = p.connected != 0;
    bool *fields[LSAPI_PAD_BUTTON_COUNT] = {
        &out->buttons.a, &out->buttons.b, &out->buttons.x, &out->buttons.y, &out->buttons.l, &out->buttons.r,
        &out->buttons.zl, &out->buttons.zr, &out->buttons.plus, &out->buttons.minus, &out->buttons.ls,
        &out->buttons.rs, &out->buttons.dpad_left, &out->buttons.dpad_up, &out->buttons.dpad_right,
        &out->buttons.dpad_down};
    for (int i = 0; i < LSAPI_PAD_BUTTON_COUNT; i++) *fields[i] = (p.buttons >> i & 1u) != 0;
    out->left.x = p.stick[0], out->left.y = p.stick[1];
    out->right.x = p.stick[2], out->right.y = p.stick[3];
    return LSAPI_OK;
}

lsapi_status lsapi_impl_input_pointer_capture(lsapi_ctx *ctx, lsapi_handle *out) {
    ModRt *m = ctx->mod;
    for (int i = 0; i < ACTIONS; i++)
        if (captures[i].m == m) {
            modrt_message(ctx, "the mod has a pointer capture already: release it first");
            return LSAPI_E_CONTEXT;
        }
    for (int i = 0; i < ACTIONS; i++) {
        if (captures[i].m) continue;
        captures[i].m = m, captures[i].gen = gen_of();
        nlive++;
        *out = (lsapi_handle){(uint32_t)i + 1, captures[i].gen};
        return LSAPI_OK;
    }
    modrt_message(ctx, "the mods have %d pointer captures at once already", ACTIONS);
    return LSAPI_E_LIMIT;
}

lsapi_status lsapi_impl_pointer_capture_release(lsapi_ctx *ctx, lsapi_handle self) {
    Capture *c = capture_of(ctx->mod, self);
    if (c) {
        memset(c, 0, sizeof *c);
        nlive--;
    }
    return LSAPI_OK;
}

static void pad_of_draft(const lsapi_pad_state *d, ModRtPad *out) {
    const bool b[LSAPI_PAD_BUTTON_COUNT] = {
        d->buttons.a, d->buttons.b, d->buttons.x, d->buttons.y, d->buttons.l, d->buttons.r, d->buttons.zl,
        d->buttons.zr, d->buttons.plus, d->buttons.minus, d->buttons.ls, d->buttons.rs, d->buttons.dpad_left,
        d->buttons.dpad_up, d->buttons.dpad_right, d->buttons.dpad_down};
    memset(out, 0, sizeof *out);
    out->connected = 1;
    for (int i = 0; i < LSAPI_PAD_BUTTON_COUNT; i++)
        if (b[i]) out->buttons |= 1u << i;
    out->stick[0] = (float)d->left.x, out->stick[1] = (float)d->left.y;
    out->stick[2] = (float)d->right.x, out->stick[3] = (float)d->right.y;
}

/* Shift+F8 reloads every folder mod, for every player (host/modapi/dev.c reload_key): an action on F8 is not held while
   Shift is, so the built-in mod inspector (or any mod) on F8 takes plain F8 only */
static int reload_key(const char *key) { return !strcmp(key, "F8") && modrt_game_key_down("Shift") > 0; }

void modrt_input_frame(void) {
    modrt_input_settle();
    modrt_hud_frame();   /* (camera.c: the game's HUD kept hidden while a mod hides it) */
    const int filters = modrt_filter_subscribed(LSAPI_FILTER_INPUT_PAD_INTERCEPT);
    if (!nlive && !filters) return;   /* (settle gave the game its own read back) */
    ModRtPad p;
    const int have = pad_read(&p);
    /* the actions, in the order they were made: held by key or chord; pressed and released fire on the change. While the
       input is not the game's (the Insert menu or a mod's window has it) none is held, and a key or chord still held when
       the game has it back is no press until it is let go: the key that closed a mod's window (its own, as the mod
       inspector's F8; gpu/vk/vk_modui.cpp) would press the action that opens it again */
    const int taken = modrt_game_input_taken();
    for (int i = 0; i < ACTIONS; i++) {
        Action *a = &actions[i];
        if (!a->m || a->m->stopped) continue;
        const int by_key = !taken && a->key[0] && modrt_game_key_down(a->key) > 0 && !reload_key(a->key);
        const int by_pad = !taken && a->chord && (p.buttons & a->chord) == a->chord;
        if (taken) a->wait_up = 1;
        else if (a->wait_up && !by_key && !by_pad) a->wait_up = 0;
        a->by_pad = by_pad && !a->wait_up;
        const int held = (by_key && !a->wait_up) || a->by_pad;
        if (held == a->held) continue;
        a->held = held;
        if (held && !a->pressed_once++)
            hos_log_at(MODRT_LOG_INFO, "mods: %s: action %s pressed, its first time (by %s%s)", a->m->id, a->setting,
                       by_key ? "key " : "its pad chord", by_key ? a->key : "");
        const lsapi_action_event ev = {modrt_frame_no};
        const lsapi_handle h = {(uint32_t)i + 1, a->gen};
        if (held) lsapi_fire_action_pressed(h, &ev);
        else lsapi_fire_action_released(h, &ev);
    }
    /* the pointer: only for a mod with an open window or the camera; the game's mouse look leaves it meanwhile */
    int applies = 0;
    for (int i = 0; i < ACTIONS && !applies; i++) {
        Capture *c = &captures[i];
        if (!c->m || c->m->stopped) continue;
        const char *holder = modrt_claim_holder("camera");
        if (!modui_window_open(c->m) && !(holder && !strcmp(holder, c->m->id))) continue;
        applies = 1;   /* (one capture takes the frame's movement) */
        double dx = 0, dy = 0;
        if (!modrt_game_pointer_take(&dx, &dy) || (dx == 0 && dy == 0)) continue;
        const lsapi_pointer_moved ev = {modrt_frame_no, dx, dy};
        lsapi_fire_pointer_capture_moved((lsapi_handle){(uint32_t)i + 1, c->gen}, &ev);
    }
    if (applies != pointer_on) {
        modrt_game_pointer_hold(applies);
        pointer_on = applies;
    }
    /* the filters, on a draft of the player's controller; what they leave the game reads until the next frame */
    const uint32_t consume = consumed();
    if (filters && have) {   /* (none before the game's first read since watching: the game keeps its own for that frame) */
        lsapi_pad_state draft;
        lsapi_impl_input_pad_state(NULL, &draft);
        ModRtPad out;
        memset(&out, 0, sizeof out);
        const int kept = lsapi_filter_input_pad_intercept(&draft);
        if (kept) pad_of_draft(&draft, &out);
        else out.connected = p.connected;   /* (cancelled: no button, the sticks at rest, the controller still there) */
        /* (a filter's mod stopped in this round, its last fault: what it left is not the game's, nor are the others' a
           replacement of a read no mod filters any more; the next frame's filters, if any, make one again) */
        if (modrt_filter_subscribed(LSAPI_FILTER_INPUT_PAD_INTERCEPT)) {
            modrt_game_pad_publish(1, &out, consume);
            published = 1;
        } else if (consume || published) {
            modrt_game_pad_publish(0, NULL, consume);
            published = consume != 0;
        }
    } else if (consume) {
        modrt_game_pad_publish(0, NULL, consume);
        published = 1;
    } else if (published) {
        modrt_game_pad_publish(0, NULL, 0);
        published = 0;
    }
}

/* Called from modrt_destroy, during the reap: nothing here looks at the running mods (modrt_input_settle, after the reap,
   gives the game what is left) */
void modrt_input_gone(ModRt *m) {
    for (int i = 0; i < ACTIONS; i++) {
        if (actions[i].m == m) memset(&actions[i], 0, sizeof actions[i]), nlive--;
        if (captures[i].m == m) memset(&captures[i], 0, sizeof captures[i]), nlive--;
        if (counts[i].m == m) memset(&counts[i], 0, sizeof counts[i]);
    }
    /* its presses taken back: each button it held is held until the other mods' end, or not at all */
    const int64_t now = hos_now_ns();
    uint32_t touched = 0;
    for (int i = 0; i < PRESS_RECORDS; i++)
        if (presses[i].m == m) {
            if (presses[i].until > now) touched |= 1u << presses[i].button;
            memset(&presses[i], 0, sizeof presses[i]);
        }
    for (int b = 0; b < LSAPI_PAD_BUTTON_COUNT; b++)
        if (touched >> b & 1u) modrt_game_pad_press_set(b, press_end(b, now));
    if (rumble_owner == m) {
        if (now < rumble_until) modrt_game_rumble(0, 0);
        rumble_owner = NULL;
    }
    /* (its filters are its subscriptions, gone with its runtime) */
}
