/* The module "longshot/settings" (Modding API spec 11.5): a mod's declared settings, as its mod.json's "settings" declares
   them (host/mod_manifest.c reads and checks them, by the rules the launcher keeps too: assets/modding/docs/settings.md), their
   values, and settings.changed. The values live in a store of the mod's own beside its data (host/modapi/storage.c
   modstore_setting_*), each setting in its scope's file, so they persist across reloads and restarts and the launcher can
   read and write them with the game closed; a value read back is checked against its setting again, and one that is not
   one of its values any more (the launcher's, a newer mod's) reads as the default.

   Three places change a value: the mod (settings.set, on the game's main thread at the acquire phase), the player in the
   mod's page of the Mods tab (modrt_setting_set, on the menu's thread), and a save (a setting of scope "save" follows the
   game's save slot). Each change is queued, and settings.changed is fired for it at the next acquire phase after update and
   the items' events (modrt_settings_fire, host/modapi/loader.c), once a setting a frame, to the mod alone (scope "mod").

   longshot/ui's useSetting reads and sets them through the same functions (host/modapi/ui_module.c: native.settings). The
   fake game's twin is assets/modding/packages/mod-tools/lib/fake-game.js (setSetting, the services' settings.*).

   A mod whose manifest asks for `audio` (required or optional) has one row more on its page, after its own: the host's
   Sound volume (0 to 100%, in steps of 5), a slider no mod declares and no script reads, kept in its settings store as
   "$soundVolume" (a key no declared id can be: ids begin with a letter) and applied to its voices by host/modapi/audio.c
   (modrt_sound_volume).

   A mod whose manifest asks for `ui.settings` has one more, the host's too, not counted in its rows: "Open debug page", a
   keybind with no key and no button by default, kept as "$debugKey" (gpu/vk/modpage.h MKWVK_MOD_SETTING_DEBUG_KEY is its
   k). The Mods tab shows it while the mod has a debug page mounted (longshot/ui's DebugPage), and the renderer opens the
   page in play by its key (gpu/vk/vk_menu.cpp mods_debug_keys). No script reads it and no settings.changed tells of it. */
#include "modrt_internal.h"
#include "modrt.h"
#include "storage.h"
#include "mod_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the changes waiting for settings.changed: any thread, under a short spin lock ---- */

#define CHANGES 256   /* changes waiting at once; more are dropped (logged): a mod hears of them as its next change */

typedef struct {
    char mod[136];
    int setting;          /* its index in the manifest's settings */
    int by;               /* lsapi_setting_source */
} Change;
static Change changes[CHANGES];
static int nchanges, dropped;
static char lock;

static void queue_change(const char *mod, int setting, int by) {
    while (__atomic_test_and_set(&lock, __ATOMIC_ACQUIRE)) {}
    int i = 0;
    while (i < nchanges && !(changes[i].setting == setting && !strcmp(changes[i].mod, mod))) i++;
    if (i < nchanges) changes[i].by = by;   /* (once a frame: the last who changed it) */
    else if (nchanges < CHANGES) {
        snprintf(changes[nchanges].mod, sizeof changes[nchanges].mod, "%s", mod);
        changes[nchanges].setting = setting, changes[nchanges].by = by;
        nchanges++;
    } else {
        dropped++;
    }
    __atomic_clear(&lock, __ATOMIC_RELEASE);
}

/* ---- the declared settings and their values ---- */

static const ModSetting *find(const ModManifest *man, const char *id, size_t len, int *index) {
    for (int i = 0; man && i < man->nsettings; i++)
        if (strlen(man->settings[i].id) == len && !memcmp(man->settings[i].id, id, len)) {
            if (index) *index = i;
            return &man->settings[i];
        }
    return NULL;
}

/* A setting's value now, as JSON text (malloc'd; NULL out of memory): what is stored when it is still one of its values,
   else its default. *stored: something valid was stored */
static char *value_of(const char *mod, const ModSetting *s, int *stored) {
    char *json = NULL;
    if (stored) *stored = 0;
    if (modstore_setting_get(mod, s->scope, s->id, &json) == 1) {
        char why[160];
        ModJson *v = mod_json_parse(json, strlen(json), why, sizeof why);
        const int ok = v && mod_setting_value_ok(s, v, why, sizeof why);
        mod_json_free(v);
        if (ok) {
            if (stored) *stored = 1;
            return json;
        }
        free(json);
    }
    return mod_setting_default_json(s);
}

/* A new value from JSON text (NULL or "null": the default again), checked: 1 kept (*was_new: it changed), 0 refused with
   why (status for the API), -1 refused because its scope's file is a newer one's */
static int put(const char *mod, const ModSetting *s, const char *json, size_t len, int now, int *was_new, char *why,
               size_t why_cap, lsapi_status *status) {
    *was_new = 0;
    *status = LSAPI_E_ARGUMENT;
    char *before = value_of(mod, s, NULL), *text = NULL;
    int r;
    if (!json || (len == 4 && !memcmp(json, "null", 4))) {
        r = modstore_setting_put(mod, s->scope, s->id, NULL, now);
        text = mod_setting_default_json(s);
    } else {
        ModJson *v = mod_json_parse(json, len, why, why_cap);
        if (!v || !mod_setting_value_ok(s, v, why, why_cap)) {
            mod_json_free(v);
            free(before);
            return 0;
        }
        text = mod_setting_json_of(s, v);
        mod_json_free(v);
        r = text ? modstore_setting_put(mod, s->scope, s->id, text, now) : 0;
    }
    if (r == 1) *was_new = !before || !text || strcmp(before, text);
    else if (r < 0) {
        snprintf(why, why_cap, "the %s settings of this mod were written by a newer version (of the mod or of Longshot): "
                 "they are kept as they are and not changed", mod_setting_scope_name(s->scope));
        *status = LSAPI_E_NEWER_DATA;
    } else {
        snprintf(why, why_cap, "it could not be kept (out of memory, or the scope holds too many keys)");
        *status = LSAPI_E_QUOTA;
    }
    free(before);
    free(text);
    return r == 1 ? 1 : r < 0 ? -1 : 0;
}


/* ---- the host's Sound volume row (a mod that asks for `audio`) ---- */

static const ModSetting sound_volume = {
    .id = "$soundVolume", .label = "Sound volume",
    .help = "How loud this mod's own sounds are, over the game's (after the Audio tab's Volume).",
    .type = MOD_SETTING_SLIDER, .scope = MOD_SCOPE_GLOBAL, .min = 0, .max = 100, .step = 5, .has_min = 1, .has_max = 1,
    .unit = "%", .def_num = 100,
};

/* ---- the host's Open debug page row (a mod that asks for `ui.settings`: its DebugPage's key) ---- */

static const ModSetting debug_key = {
    .id = "$debugKey", .label = "Open debug page",
    .help = "A key that opens this mod's debug page over the game, and closes it again. None until you set one.",
    .type = MOD_SETTING_KEYBIND, .scope = MOD_SCOPE_GLOBAL,
};

/* Whether the mod's manifest asks for perm (required or optional) */
static int asks(const ModManifest *man, const char *perm) {
    for (int i = 0; man && i < man->npermissions; i++)
        if (!strcmp(man->permissions[i], perm)) return 1;
    for (int i = 0; man && i < man->noptional_permissions; i++)
        if (!strcmp(man->optional_permissions[i], perm)) return 1;
    return 0;
}
static int asks_audio(const ModManifest *man) { return asks(man, "audio"); }

void modrt_settings_attach(const char *id, const ModManifest *man) {
    if (man && (man->nsettings || asks_audio(man) || asks(man, "ui.settings")))
        modstore_settings_attach(id, man->version.major, man->version.minor, man->version.patch);
}

/* ---- a system mod's settings that were the engine's (mod.json's "legacyOption": assets/modding/docs/system-mods.md) ---- */

const char *hos_options_file(void);   /* (host/options_path.c: longshot_options.ini's path, "" none) */

/* The line "<key>=" of the options file: its text (malloc'd, the line's end off), NULL when the file has no such line */
static char *options_line(const char *key) {
    const char *path = hos_options_file();
    FILE *f = path && path[0] ? fopen(path, "rb") : NULL;   /* (a UTF-8 path: the game's code page is UTF-8, as items.c reads) */
    if (!f) return NULL;
    const size_t kl = strlen(key);
    char line[MOD_SETTING_TEXT_MAX + 80], *found = NULL;
    while (!found && fgets(line, sizeof line, f))
        if (!strncmp(line, key, kl) && line[kl] == '=') {
            line[strcspn(line, "\r\n")] = 0;
            found = (char *)malloc(strlen(line + kl + 1) + 1);
            if (found) strcpy(found, line + kl + 1);
        }
    fclose(f);
    return found;
}

/* A line's text (the options file's, a switch's) as the setting's value, JSON text (malloc'd), or NULL when it is not one
   of the setting's values: a toggle's 0/1/false/true, a number, a text */
static char *line_json(const ModSetting *s, char *text) {
    ModJson v;
    memset(&v, 0, sizeof v);
    int ok = 1;
    char *end = NULL;
    if (s->type == MOD_SETTING_TOGGLE) {
        if (!strcmp(text, "0") || !strcmp(text, "false")) v.type = MOD_JSON_FALSE;
        else if (!strcmp(text, "1") || !strcmp(text, "true")) v.type = MOD_JSON_TRUE;
        else ok = 0;
    } else if (s->type == MOD_SETTING_NUMBER) {
        v.type = MOD_JSON_NUMBER, v.num = strtod(text, &end);
        ok = end && end != text && !*end;
    } else if (s->type == MOD_SETTING_TEXT) {
        v.type = MOD_JSON_STRING, v.str = text;
    } else {
        ok = 0;
    }
    char why[160];
    return ok && mod_setting_value_ok(s, &v, why, sizeof why) ? mod_setting_json_of(s, &v) : NULL;
}

void modrt_settings_migrate(const char *id, const ModManifest *man) {
    for (int i = 0; man && i < man->nsettings; i++) {
        const ModSetting *s = &man->settings[i];
        if (!s->legacy_option) continue;
        char *json = NULL;
        const int stored = modstore_setting_get(id, s->scope, s->id, &json);
        free(json);
        if (stored != 0) continue;   /* (a value is stored, or the file is a newer one's: the store wins, once and for all) */
        char *text = options_line(s->legacy_option);
        if (!text) continue;
        char why[160];
        char *value = line_json(s, text);
        int was_new = 0;
        lsapi_status st;
        if (value && put(id, s, value, strlen(value), 1, &was_new, why, sizeof why, &st) == 1)
            hos_log_at(MODRT_LOG_INFO, "mods: %s: its setting %s takes the options file's %s= once, as its first value", id,
                       s->id, s->legacy_option);
        else
            hos_log_at(MODRT_LOG_WARN, "mods: %s: the options file's %s= is not one of %s's values: left as the default", id,
                       s->legacy_option, s->id);
        free(value);
        free(text);
    }
}

int modrt_setting_rows(const char *id) {
    const ModManifest *man = modrt_manifest(id);
    return man ? man->nsettings + asks_audio(man) : 0;
}

/* Setting k of the page: a declared one, or past them the Sound volume row, or the Open debug page row (NULL: none) */
static const ModSetting *row_setting(const ModManifest *man, int k) {
    if (!man || k < 0) return NULL;
    if (k == MKWVK_MOD_SETTING_DEBUG_KEY) return asks(man, "ui.settings") ? &debug_key : NULL;
    if (k < man->nsettings) return &man->settings[k];
    return k == man->nsettings && asks_audio(man) ? &sound_volume : NULL;
}

double modrt_sound_volume(const char *id) {
    char *json = value_of(id, &sound_volume, NULL), why[64];
    ModJson *v = json ? mod_json_parse(json, strlen(json), why, sizeof why) : NULL;
    double percent = v && v->type == MOD_JSON_NUMBER ? v->num : 100;
    mod_json_free(v);
    free(json);
    if (!(percent >= 0)) percent = 0;
    if (percent > 100) percent = 100;
    return percent / 100.0 * (percent / 100.0);   /* (the Audio tab's Volume's curve: 50% is a quarter, -12 dB) */
}

/* ---- the API (main thread, at the acquire phase) ---- */

int modrt_setting_keybind(const char *mod, const char *setting, char *key, size_t key_cap, char *pad, size_t pad_cap) {
    if (key_cap) key[0] = 0;
    if (pad_cap) pad[0] = 0;
    const ModSetting *s = mod && setting ? find(modrt_manifest(mod), setting, strlen(setting), NULL) : NULL;
    if (!s) return 0;
    if (s->type != MOD_SETTING_KEYBIND) return -1;
    char *json = value_of(mod, s, NULL), why[160];
    ModJson *v = json ? mod_json_parse(json, strlen(json), why, sizeof why) : NULL;
    const ModJson *k = v ? mod_json_get(v, "key") : NULL, *p = v ? mod_json_get(v, "pad") : NULL;
    if (k && k->type == MOD_JSON_STRING) snprintf(key, key_cap, "%s", k->str);
    if (p && p->type == MOD_JSON_STRING) snprintf(pad, pad_cap, "%s", p->str);
    mod_json_free(v);
    free(json);
    return 1;
}

/* A system mod's setting this run: its switch's value when the table names one and it is set to one of the setting's
   values ("settingSwitches", host/modapi/system.c: a switch from before the mod was one), else what value_of says. What
   the mod reads; the store and the Mods tab keep the player's own value */
static char *run_value_of(const char *mod, const ModSetting *s) {
    const char *sw = modrt_system_setting_switch(mod, s->id);
    if (sw) {
        char text[MOD_SETTING_TEXT_MAX + 1];
        snprintf(text, sizeof text, "%s", sw);
        char *json = strlen(sw) < sizeof text ? line_json(s, text) : NULL;
        if (json) return json;
        static int told;
        if (!told++)
            hos_log_at(MODRT_LOG_WARN, "mods: %s: the switch for its setting %s is not one of its values: the setting's own",
                       mod, s->id);
    }
    return value_of(mod, s, NULL);
}

/* (native source mods: host/modapi/native.c) The declared setting's value now as JSON text (malloc'd) into *json: 1; 0 when
   the mod declares no such setting, -1 out of memory */
int modrt_setting_value(const char *mod, const char *setting, char **json) {
    const ModSetting *s = find(modrt_manifest(mod), setting, strlen(setting), NULL);
    if (!s) return 0;
    *json = run_value_of(mod, s);
    return *json ? 1 : -1;
}

lsapi_status lsapi_impl_settings_get(lsapi_ctx *ctx, lsapi_str id, lsapi_json *out) {
    static char *held;   /* (valid until the next call: the adapter copies it into the script's at once) */
    *out = (lsapi_json){"null", 4};
    const ModSetting *s = find(modrt_manifest(ctx->mod->id), id.ptr, id.len, NULL);
    if (!s) {
        modrt_message(ctx, "mod.json declares no setting \"%.*s\"", (int)(id.len > 64 ? 64 : id.len), id.ptr);
        return LSAPI_E_UNKNOWN_NAME;
    }
    char *text = run_value_of(ctx->mod->id, s);
    if (!text) {
        modrt_message(ctx, "out of memory");
        return LSAPI_E_LIMIT;
    }
    free(held);
    held = text;
    *out = (lsapi_json){text, strlen(text)};
    return LSAPI_OK;
}

lsapi_status lsapi_impl_settings_set(lsapi_ctx *ctx, lsapi_str id, lsapi_json value) {
    int index = -1;
    const ModSetting *s = find(modrt_manifest(ctx->mod->id), id.ptr, id.len, &index);
    if (!s) {
        modrt_message(ctx, "mod.json declares no setting \"%.*s\"", (int)(id.len > 64 ? 64 : id.len), id.ptr);
        return LSAPI_E_UNKNOWN_NAME;
    }
    char why[200] = "";
    int was_new = 0;
    lsapi_status st;
    const int r = put(ctx->mod->id, s, value.ptr, value.len, 0, &was_new, why, sizeof why, &st);
    if (r != 1) {
        modrt_message(ctx, "setting \"%s\" (a %s): %s", s->id, mod_setting_type_name(s->type), why);
        if (st == LSAPI_E_NEWER_DATA) modrt_error_fields(ctx, mod_setting_scope_name(s->scope), "unknown");
        if (st == LSAPI_E_QUOTA) modrt_error_fields(ctx, mod_setting_scope_name(s->scope), NULL);
        return st;
    }
    if (was_new) queue_change(ctx->mod->id, index, LSAPI_SETTING_SOURCE_MOD);
    return LSAPI_OK;
}

void modrt_settings_fire(void) {
    /* a save's values: each running mod's settings of scope "save" took the slot's (or none's) */
    static unsigned save_seen;
    const unsigned save_now = modstore_save_serial();
    if (save_now != save_seen) {
        save_seen = save_now;
        for (int k = 0; k < modrt_nrunning; k++) {
            const ModManifest *man = modrt_manifest(modrt_running[k]->id);
            for (int i = 0; man && i < man->nsettings; i++)
                if (man->settings[i].scope == MOD_SCOPE_SAVE) queue_change(modrt_running[k]->id, i, LSAPI_SETTING_SOURCE_SAVE);
        }
    }
    while (__atomic_test_and_set(&lock, __ATOMIC_ACQUIRE)) {}
    Change now[CHANGES];
    const int n = nchanges, lost = dropped;
    memcpy(now, changes, sizeof *now * (size_t)n);
    nchanges = 0, dropped = 0;
    __atomic_clear(&lock, __ATOMIC_RELEASE);
    if (lost) hos_log_at(MODRT_LOG_WARN, "script runtime: %d settings changes were not told (more than %d in a frame)", lost, CHANGES);
    for (int i = 0; i < n; i++) {
        ModRt *m = modrt_running_find(now[i].mod);
        const ModManifest *man = m ? modrt_manifest(m->id) : NULL;
        if (!m || m->stopped || !man || now[i].setting >= man->nsettings) continue;
        const char *id = man->settings[now[i].setting].id;
        const lsapi_setting_changed e = {{id, strlen(id)}, (lsapi_setting_source)now[i].by};
        lsapi_fire_settings_changed(&m->api, &e);
    }
}

/* ---- the Mods tab (the menu's thread) ---- */

int modrt_setting(const char *id, int k, MkwVkModSetting *out) {
    static char *text;   /* (the value's strings: valid until the next call) */
    static char key[MOD_SETTING_KEY + 1], pad[MOD_SETTING_KEY + 1], str[MOD_SETTING_TEXT_MAX + 1];
    const ModManifest *man = modrt_manifest(id);
    const ModSetting *s = row_setting(man, k);
    if (!s) return 0;
    memset(out, 0, sizeof *out);
    out->id = s->id, out->label = s->label, out->help = s->help ? s->help : "";
    out->type = s->type, out->scope = s->scope, out->restart = s->restart, out->secret = s->secret;
    out->noptions = s->noptions, out->options = (const char *const *)s->options;
    out->min = s->min, out->max = s->max, out->step = s->step, out->has_min = s->has_min, out->has_max = s->has_max;
    out->unit = s->unit ? s->unit : "";
    out->max_length = s->max_length;
    /* (a save's setting is changed here only while a playthrough is open, and its mod runs to hear of it: else the change
       would go to no save) */
    out->editable = s->scope != MOD_SCOPE_SAVE || (modrt_runs(id) && modstore_save_open());
    int stored = 0;
    free(text);
    text = value_of(id, s, &stored);
    out->is_default = !stored;
    str[0] = key[0] = pad[0] = 0;
    out->text = str, out->key = key, out->pad = pad;
    char why[64];
    ModJson *v = text ? mod_json_parse(text, strlen(text), why, sizeof why) : NULL;
    if (v) {
        switch (s->type) {
        case MOD_SETTING_TOGGLE: out->on = v->type == MOD_JSON_TRUE; break;
        case MOD_SETTING_CHOICE:
        case MOD_SETTING_SLIDER:
        case MOD_SETTING_NUMBER: out->number = v->type == MOD_JSON_NUMBER ? v->num : 0; break;
        case MOD_SETTING_TEXT:
        case MOD_SETTING_COLOR:
            if (v->type == MOD_JSON_STRING) snprintf(str, sizeof str, "%s", v->str);
            break;
        case MOD_SETTING_KEYBIND: {
            const ModJson *kk = mod_json_get(v, "key"), *pp = mod_json_get(v, "pad");
            if (kk && kk->type == MOD_JSON_STRING) snprintf(key, sizeof key, "%s", kk->str);
            if (pp && pp->type == MOD_JSON_STRING) snprintf(pad, sizeof pad, "%s", pp->str);
            break;
        }
        }
    }
    mod_json_free(v);
    return 1;
}

int modrt_setting_set(const char *id, int k, const char *json) {
    const ModManifest *man = modrt_manifest(id);
    const ModSetting *s = row_setting(man, k);
    if (!s) return 0;
    MkwVkModSetting row;
    if (!modrt_setting(id, k, &row) || !row.editable) return 0;
    char why[200] = "";
    int was_new = 0;
    lsapi_status st;
    const int r = put(id, s, json, json ? strlen(json) : 0, 1, &was_new, why, sizeof why, &st);
    if (r != 1) {
        hos_log_at(MODRT_LOG_WARN, "mods: %s: the setting %s was not changed: %s", id, s->id, why);
        return 0;
    }
    if (s == &debug_key) {   /* (the host's row: no settings.changed; the renderer reads it for the key, mods_debug_keys) */
        if (was_new) hos_log_at(MODRT_LOG_INFO, "mods: %s: the player set its debug page's key to %s", id, json ? json : "none");
        return 1;
    }
    if (s == &sound_volume) {   /* (the host's row: no settings.changed, the mod's voices follow it at once) */
        if (was_new) hos_log_at(MODRT_LOG_INFO, "mods: %s: the player set its Sound volume to %s", id, json ? json : "100");
        modrt_audio_volume(id);
        return 1;
    }
    if (was_new) {
        /* (a secret's value never reaches the log) */
        hos_log_at(MODRT_LOG_INFO, "mods: %s: the player set %s%s%s", id, s->id, s->secret ? "" : " to ",
                   s->secret ? "" : json ? json : "its default");
        queue_change(id, k, LSAPI_SETTING_SOURCE_PLAYER);
    }
    return 1;
}
