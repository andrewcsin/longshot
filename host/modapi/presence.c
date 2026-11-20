/* longshot/presence (modapi/schema/presence.toml): the player's Discord status, for Longshot's own Discord mod
   (system/discord, modapi/system/discord; docs/modding/system-mods.md#the-discord-status). The mod chooses what the
   status says; these copy it, whole, to the host's transport (host/discord_rpc.c, through modrt_presence_hook), which
   owns the connection and its rate: a change written within 15 s and at most once in 15 s, the last one again every 60 s.
   So a call costs a copy under a short lock and nothing more, however often the mod makes it.

   The permission, presence, is system-only (lsapi_permissions[].system): the loader refuses before it starts every mod
   that lists it but a system mod the build's table trusts, and each call checks here, in C, both the grant (the generated
   thunk) and that the caller is a system mod. Nothing here runs unless system/discord calls it, and system/discord runs
   only while a Discord client answers with Gameplay > Discord status on (host/discord_rpc.c starts and stops it). */
#include "modrt_internal.h"
#include "modrt.h"
#include "../discord_activity.h"

#include <stdio.h>
#include <string.h>

static const ModRtPresence *host;   /* (set once, before any mod runs: hos_discord_hook) */

void modrt_presence_hook(const ModRtPresence *p) { host = p; }

/* NULL when the call may go on; else its status, with the message said */
static int refused(lsapi_ctx *ctx, const char *what, lsapi_status *st) {
    if (ctx->mod && ctx->mod->system) return 0;
    modrt_message(ctx, "longshot/presence %s needs presence, which only Longshot's built-in mods may hold", what);
    modrt_error_fields(ctx, "presence", NULL);
    *st = LSAPI_E_PERMISSION;
    return 1;
}

/* one text of the activity into out, or its LimitError */
static int text_of(lsapi_ctx *ctx, const char *field, bool has, lsapi_str s, char *out) {
    out[0] = 0;
    if (!has) return 1;
    if (s.len > PRESENCE_TEXT_MAX) {
        modrt_message(ctx, "longshot/presence set(): %s is %zu bytes, more than %d", field, s.len, PRESENCE_TEXT_MAX);
        return 0;
    }
    memcpy(out, s.ptr, s.len);
    out[s.len] = 0;   /* (a NUL inside ends it there: Discord's JSON has none) */
    return 1;
}

lsapi_status lsapi_impl_presence_set(lsapi_ctx *ctx, const lsapi_presence_activity *activity, bool *out) {
    lsapi_status st = LSAPI_OK;
    *out = false;
    if (refused(ctx, "set()", &st)) return st;
    static DiscordActivity a;   /* (the main thread's: 4 KiB, off the stack) */
    if (!text_of(ctx, "details", activity->has_details, activity->details, a.details) ||
        !text_of(ctx, "state", activity->has_state, activity->state, a.state) ||
        !text_of(ctx, "largeImage", activity->has_large_image, activity->large_image, a.large_image) ||
        !text_of(ctx, "largeText", activity->has_large_text, activity->large_text, a.large_text))
        return LSAPI_E_LIMIT;
    a.has_start = activity->has_start_timestamp;
    a.start = activity->has_start_timestamp ? (long long)activity->start_timestamp : 0;
    *out = host ? host->set(&a) != 0 : false;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_presence_clear(lsapi_ctx *ctx) {
    lsapi_status st = LSAPI_OK;
    if (refused(ctx, "clear()", &st)) return st;
    if (host) host->clear();
    return LSAPI_OK;
}

lsapi_status lsapi_impl_presence_options(lsapi_ctx *ctx, lsapi_presence_options *out) {
    lsapi_status st = LSAPI_OK;
    memset(out, 0, sizeof *out);
    if (refused(ctx, "options()", &st)) return st;
    static DiscordLines l;   /* (the strings stay valid until the next call: the runtime copies them at once) */
    long long started = 0;
    memset(&l, 0, sizeof l);
    if (host) host->options(&l, &started);
    out->has_text = l.has_text != 0, out->text = (lsapi_str){l.text, strlen(l.text)};
    out->has_image = l.has_image != 0, out->image = (lsapi_str){l.image, strlen(l.image)};
    out->has_image_text = l.has_image_text != 0, out->image_text = (lsapi_str){l.image_text, strlen(l.image_text)};
    out->game_started = started;
    return LSAPI_OK;
}
