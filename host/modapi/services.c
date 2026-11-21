/* The services of API 0.1 the host gives itself (host/modapi/longshot_api.h's lsapi_impl_*), and which features this game
   has (has(), a manifest's "requires"): the module longshot's has() and version, the log (which never throws: past 100
   lines a second a mod's lines are dropped and counted, spec 12.6), and the frame and update events (fired at the acquire
   phase by host/modapi/loader.c).

   storage.* is host/modapi/storage.c's. The services that read the game (game.state, game.flags.*, player.state) are
   host/modapi/services_game.c's, over the game services of milestone M3 (host/game/); the game-free tests put a scripted
   game in its place (tests/modrt_test.c). */
#include "modrt_internal.h"
#include "together.h"
#include "storage.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- which features exist ---- */

bool modrt_service_has(lsapi_feature f) {
    switch (f) {
    case LSAPI_FEATURE_NONE:
    case LSAPI_FEATURE_LOG:
    case LSAPI_FEATURE_LOG_DEBUG:
    case LSAPI_FEATURE_LOG_INFO:
    case LSAPI_FEATURE_LOG_WARN:
    case LSAPI_FEATURE_LOG_ERROR:
    case LSAPI_FEATURE_GAME:
    case LSAPI_FEATURE_GAME_FRAME:    /* (the acquire phase: host/game/phases.h) */
    case LSAPI_FEATURE_GAME_UPDATE:
    /* (the host's own: settings.c, perms.c, dev.c, timers.c) */
    case LSAPI_FEATURE_SETTINGS:
    case LSAPI_FEATURE_SETTINGS_GET:
    case LSAPI_FEATURE_SETTINGS_SET:
    case LSAPI_FEATURE_SETTINGS_CHANGED:
    case LSAPI_FEATURE_PERMISSIONS:
    case LSAPI_FEATURE_PERMISSIONS_HAS:
    case LSAPI_FEATURE_PERMISSIONS_REQUEST:
    case LSAPI_FEATURE_PERMISSIONS_CHANGED:
    case LSAPI_FEATURE_DEV:
    case LSAPI_FEATURE_DEV_KEEP:
    case LSAPI_FEATURE_DEV_ENABLED:
    case LSAPI_FEATURE_DEV_RELOADING:
    case LSAPI_FEATURE_TIME:
    case LSAPI_FEATURE_TIME_AFTER:
    case LSAPI_FEATURE_TIME_EVERY:
    case LSAPI_FEATURE_LIFECYCLE:            /* (the loader's own: the Mods tab's switches, host/modapi/loader.c) */
    case LSAPI_FEATURE_LIFECYCLE_STOPPING:
    case LSAPI_FEATURE_MODS:      /* (longshot/mods and longshot/worker are the host's own: host/modapi/together.c) */
    case LSAPI_FEATURE_WORKER:
    case LSAPI_FEATURE_GFX:       /* (screen effects are the host's own list, which the renderer draws: host/modapi/gfx.c) */
    case LSAPI_FEATURE_GFX_EFFECT:
    case LSAPI_FEATURE_GFX_WORLD:        /* (the world layer is the host's own list too: host/modapi/gfx_world.c) */
    case LSAPI_FEATURE_GFX_WORLD_LINE:
    case LSAPI_FEATURE_GFX_WORLD_BOX:
    case LSAPI_FEATURE_GFX_WORLD_CIRCLE:
    case LSAPI_FEATURE_GFX_WORLD_BILLBOARD:
    case LSAPI_FEATURE_CONTENT:   /* (longshot/content: the content stage is the host's own, host/modapi/content.c) */
    case LSAPI_FEATURE_CONTENT_ITEM:
    case LSAPI_FEATURE_CONTENT_ACTOR:
    case LSAPI_FEATURE_CONTENT_MODEL:
    case LSAPI_FEATURE_CONTENT_PLACE:
    case LSAPI_FEATURE_CONTENT_TEXT:
    case LSAPI_FEATURE_CONTENT_FLAG:   /* (its flags patch: the content stage's too; has() was false for it in the game) */
    case LSAPI_FEATURE_CONTENT_TREE:   /* (the actor kit's behaviour trees: the content stage's too, host/mod_ainb.c) */
    case LSAPI_FEATURE_CONTENT_READ:   /* (the game's data after the mods': host/modapi/content_read.c) */
    case LSAPI_FEATURE_CONTENT_READ_ROW:
    case LSAPI_FEATURE_CONTENT_READ_TEXT:
    case LSAPI_FEATURE_CONTENT_READ_ACTOR_NAME:
    case LSAPI_FEATURE_CONTENT_READ_COMPONENT:   /* (an actor's component from its pack, content_read.c) */
    case LSAPI_FEATURE_CONTENT_READ_PLACEMENTS:  /* (a map's placements from its Banc files, content_read.c) */
    case LSAPI_FEATURE_AUDIO:     /* (the host's own too: host/modapi/audio.c over audio_mix.c, mixed by host/nn_audio.c) */
    case LSAPI_FEATURE_AUDIO_LOAD:
    case LSAPI_FEATURE_AUDIO_PLAY:
    case LSAPI_FEATURE_AUDIO_PLAY_AT:
    case LSAPI_FEATURE_AUDIO_PLAY_ON:
        return true;
    case LSAPI_FEATURE_TIME_GAME_STARTED:   /* (the host's clock: host/modapi/timers.c) */
    case LSAPI_FEATURE_MEMORY:    /* (the unsafe tier's raw access is the host's own: host/modapi/memory.c over hos_mem.c) */
    case LSAPI_FEATURE_MEMORY_READ:
    case LSAPI_FEATURE_MEMORY_WRITE:
    case LSAPI_FEATURE_MEMORY_REGIONS:
    case LSAPI_FEATURE_ROMFS:     /* (the files the game is served: memory.c over host/romfs_layers.c) */
    case LSAPI_FEATURE_ROMFS_READ:
    case LSAPI_FEATURE_ROMFS_SIZE:
    case LSAPI_FEATURE_HOOKS:     /* (a mod's own sites: host/modapi/hooks.c; one whose sites are not built is held whole) */
    case LSAPI_FEATURE_HOOKS_LISTEN:
    case LSAPI_FEATURE_HOOKS_SET_VALUE:
    case LSAPI_FEATURE_HOOKS_SITES:
        return true;
    case LSAPI_FEATURE_NET:       /* (an engine for longshot/net: host/broker_net.h, asked through host/modapi/net.c) */
    case LSAPI_FEATURE_NET_CONNECT:
    case LSAPI_FEATURE_NET_FETCH:
        return modnet_available() != 0;
    case LSAPI_FEATURE_IPC:       /* (longshot/ipc: the same engine's local endpoints, which need no TLS library: net.c) */
    case LSAPI_FEATURE_IPC_CONNECT:
        return modnet_ipc_available() != 0;
    case LSAPI_FEATURE_NATIVE:        /* (native source mods: host/modapi/native.c; a call with none loaded is a ModCallError) */
    case LSAPI_FEATURE_NATIVE_CALL:
        return true;
    default:
        return modstore_has(f) || modrt_game_has(f);   /* (storage is the host's own: host/modapi/storage.c) */
    }
}

int modrt_release(uint32_t *major, uint32_t *minor, uint32_t *patch) {
    const char *v = hos_version();
    unsigned long a, b, c;
    char *end;
    if (!v) return 0;
    if (*v == 'v') v++;
    if (!isdigit((unsigned char)*v)) return 0;
    a = strtoul(v, &end, 10);
    if (*end != '.' || !isdigit((unsigned char)end[1])) return 0;
    b = strtoul(end + 1, &end, 10);
    if (*end != '.' || !isdigit((unsigned char)end[1])) return 0;
    c = strtoul(end + 1, &end, 10);
    if (a > 65535 || b > 65535 || c > 65535) return 0;
    *major = (uint32_t)a, *minor = (uint32_t)b, *patch = (uint32_t)c;
    return 1;
}

/* ---- the module longshot ---- */

lsapi_status lsapi_impl_has(lsapi_ctx *ctx, lsapi_feature feature, bool *out) {
    (void)ctx;
    /* (LSAPI_FEATURE_NONE: a name this API version does not have, from a mod for a newer one: false, not an error) */
    *out = feature != LSAPI_FEATURE_NONE && lsapi_host_feature(feature);
    return LSAPI_OK;
}

lsapi_status lsapi_impl_const_version(lsapi_ctx *ctx, lsapi_version *out) {
    (void)ctx;
    /* (the strings stay valid until the next call: the runtime copies them into the script's at once) */
    static char build[80], release[96];
    size_t n = 0;
    for (const char *p = hos_main_build_id; *p && n < sizeof build - 1; p++) build[n++] = (char)tolower((unsigned char)*p);
    build[n] = 0;
    const char *v = hos_version();
    const char *cut = v ? strstr(v, " (") : NULL;   /* "<release> (source <fingerprint>)": the release */
    snprintf(release, sizeof release, "%.*s", cut ? (int)(cut - v) : (int)(v ? strlen(v) : 0), v ? v : "");
    out->api = (lsapi_str){LSAPI_VERSION, strlen(LSAPI_VERSION)};
    out->longshot = (lsapi_str){release, strlen(release)};
    out->game_build = (lsapi_str){build, n};
    return LSAPI_OK;
}

/* ---- log ---- */

/* A number as JavaScript's String(n) writes it: the shortest digits that read back as the same number, in plain notation
   from 1e-6 to below 1e21 and in exponent notation outside it ("0.1", "1e+21", "1.5e-7"); -0 is "0" */
static void js_number(double d, char *out, size_t cap) {
    if (isnan(d)) {
        snprintf(out, cap, "NaN");
        return;
    }
    if (isinf(d)) {
        snprintf(out, cap, d < 0 ? "-Infinity" : "Infinity");
        return;
    }
    if (d == 0) {
        snprintf(out, cap, "0");
        return;
    }
    char e[40];
    int p = 1;
    for (; p <= 17; p++) {
        snprintf(e, sizeof e, "%.*e", p - 1, d);
        if (strtod(e, NULL) == d) break;
    }
    /* e: [-]d[.ddd]e[+-]xx: its digits and its exponent */
    const int neg = e[0] == '-';
    char digits[24];
    int k = 0;
    const char *q = e + neg;
    for (; *q && *q != 'e'; q++)
        if (*q != '.') digits[k++] = *q;
    while (k > 1 && digits[k - 1] == '0') k--;
    digits[k] = 0;
    const int n = atoi(q + 1) + 1;   /* (the decimal point's place after the first digit, as ECMA-262's Number::toString) */
    size_t o = 0;
#define PUT(...) (o += (size_t)snprintf(out + o, o < cap ? cap - o : 0, __VA_ARGS__), o = o < cap ? o : cap - 1)
    if (neg) PUT("-");
    if (k <= n && n <= 21) {
        PUT("%s", digits);
        for (int i = 0; i < n - k; i++) PUT("0");
    } else if (0 < n && n <= 21) {
        PUT("%.*s.%s", n, digits, digits + n);
    } else if (-6 < n && n <= 0) {
        PUT("0.");
        for (int i = 0; i < -n; i++) PUT("0");
        PUT("%s", digits);
    } else {
        PUT("%c", digits[0]);
        if (k > 1) PUT(".%s", digits + 1);
        PUT("e%c%d", n - 1 < 0 ? '-' : '+', abs(n - 1));
    }
#undef PUT
}

enum { LINE_MAX_BYTES = 4096 };

/* The bytes of a character at s a log line must not carry as it is, or 0: C0 and C1 controls (NEL among them), DEL, the
   line and paragraph separators, and the marks and overrides that turn text's direction (a line could otherwise be
   broken in two, or shown in another order than it is written) */
static size_t hidden(const char *s, size_t n) {
    const unsigned char a = (unsigned char)s[0], b = n > 1 ? (unsigned char)s[1] : 0, c = n > 2 ? (unsigned char)s[2] : 0;
    if (a < 0x20 || a == 0x7f) return 1;
    if (a == 0xC2 && b >= 0x80 && b <= 0x9F) return 2;                       /* U+0080..U+009F */
    if (a == 0xD8 && b == 0x9C) return 2;                                    /* U+061C ARABIC LETTER MARK */
    if (a == 0xE2 && b == 0x80 && ((c >= 0x8E && c <= 0x8F) || (c >= 0xA8 && c <= 0xAE))) return 3;   /* U+200E-F, 2028-202E */
    if (a == 0xE2 && b == 0x81 && c >= 0xA6 && c <= 0xA9) return 3;         /* U+2066..U+2069 */
    return 0;
}

void modrt_log_tick(ModRt *m, int64_t now) {
    if (now - m->log_window < 1000000000LL && now >= m->log_window) return;
    if (m->log_dropped)
        hos_log_at(MODRT_LOG_WARN, "script runtime: %s: %d log lines dropped (more than %d in a second)", m->id,
                   m->log_dropped, MODRT_LOG_LINES);
    m->log_window = now, m->log_lines = 0, m->log_dropped = 0;
}

static lsapi_status log_line(lsapi_ctx *ctx, int level, const char *what, const lsapi_value *parts, size_t n) {
    ModRt *m = ctx->mod;
    modrt_log_tick(m, hos_now_ns());
    if (++m->log_lines > MODRT_LOG_LINES) {   /* (dropped and counted: logging never throws) */
        m->log_dropped++;
        return LSAPI_OK;
    }
    if (level == MODRT_LOG_DEBUG && !modrt_dev_mode()) return LSAPI_OK;   /* (shown with dev mode on: HOS_MODS_DEV=1, dev.c) */
    char line[LINE_MAX_BYTES];
    size_t o = 0;
    for (size_t i = 0; i < n && o < sizeof line - 1; i++) {
        char num[40];
        const char *s = num;
        size_t len = 0;
        switch (parts[i].kind) {
        case LSAPI_V_STRING:
        case LSAPI_V_TEXT: s = parts[i].as.s.ptr ? parts[i].as.s.ptr : "", len = parts[i].as.s.len; break;
        case LSAPI_V_INT: snprintf(num, sizeof num, "%lld", (long long)parts[i].as.i); break;
        case LSAPI_V_NUMBER: js_number(parts[i].as.n, num, sizeof num); break;
        case LSAPI_V_BOOL: s = parts[i].as.b ? "true" : "false"; break;
        case LSAPI_V_NULL: s = "null"; break;
        default: s = "[handle]"; break;
        }
        if (s == num || parts[i].kind == LSAPI_V_BOOL || parts[i].kind == LSAPI_V_NULL || parts[i].kind == LSAPI_V_HANDLE)
            len = strlen(s);
        if (i) line[o++] = ' ';
        for (size_t k = 0; k < len && o < sizeof line - 1;) {
            const size_t n = hidden(s + k, len - k);
            if (n) {   /* (one line, shown as it reads: no line of the mod's may pass as the host's) */
                line[o++] = ' ';
                k += n;
            } else {
                line[o++] = s[k++];
            }
        }
    }
    /* (cut at a character's start, not inside one) */
    while (o && o == sizeof line - 1 && ((unsigned char)line[o - 1] & 0xC0) == 0x80) o--;
    if (o && o == sizeof line - 1 && (unsigned char)line[o - 1] >= 0xC0) o--;
    line[o] = 0;
    /* (a warning or an error with a stack in it: its frames named by the mods' source maps, sourcemap.c; a line with no
       frame of the mod's own, or a mod with no map, is as it was) */
    if (level <= MODRT_LOG_WARN && strstr(line, ".js:")) {
        char mapped[LINE_MAX_BYTES];
        if (modrt_srcmap_text(m, line, o, mapped, sizeof mapped)) memcpy(line, mapped, sizeof line);
    }
    /* (longshot) its last lines, for a system mod's longshot/mods logs() (host/modapi/inspect.c): a worker's are its mod's */
    modinspect_log(m->parent ? m->parent->id : m->id, level, line);
    if (level == MODRT_LOG_DEBUG)   /* (dev mode's: at info, marked, so the game's log level does not hide it) */
        level = MODRT_LOG_INFO, what = "debug";
    hos_log_at(level, "mod runtime: %s: %s%s%s", m->id, what, *what ? ": " : "", line);
    return LSAPI_OK;
}

lsapi_status lsapi_impl_log_debug(lsapi_ctx *ctx, const lsapi_value *parts, size_t n) {
    return log_line(ctx, MODRT_LOG_DEBUG, "", parts, n);
}
lsapi_status lsapi_impl_log_info(lsapi_ctx *ctx, const lsapi_value *parts, size_t n) {
    return log_line(ctx, MODRT_LOG_INFO, "", parts, n);
}
lsapi_status lsapi_impl_log_warn(lsapi_ctx *ctx, const lsapi_value *parts, size_t n) {
    return log_line(ctx, MODRT_LOG_WARN, "", parts, n);
}
lsapi_status lsapi_impl_log_error(lsapi_ctx *ctx, const lsapi_value *parts, size_t n) {
    return log_line(ctx, MODRT_LOG_ERROR, "", parts, n);
}

/* ---- longshot/native (native source mods): host/modapi/native.c's, set when one loads ---- */

lsapi_status (*modrt_native_call)(lsapi_ctx *ctx, lsapi_str name, lsapi_json args, lsapi_json *out);

lsapi_status lsapi_impl_native_call(lsapi_ctx *ctx, lsapi_str name, lsapi_json args, lsapi_json *out) {
    lsapi_status (*const call)(lsapi_ctx *, lsapi_str, lsapi_json, lsapi_json *) = modrt_native_call;
    if (call) return call(ctx, name, args, out);
    modrt_error_fields(ctx, ctx->mod->id, "not-running");
    modrt_message(ctx, "no native mod runs in this game (none is built and accepted)");
    return LSAPI_E_MOD_CALL;
}
