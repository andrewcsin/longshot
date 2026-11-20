/* (longshot) The Discord status's frames (discord_activity.h).

   Discord shows the application's name in bold ("Playing Longshot": the Discord application of discord_app_id=, its
   name and its art; host/discord_rpc.c), and under it the status's two lines. What those say is system/discord's
   (modapi/system/discord/src/status.ts: the player's template of longshot_options.ini filled in with the place Link is,
   his age, his hearts and the version), handed over through longshot/presence (host/modapi/presence.c). This file reads the
   player's lines for the mod, and makes Discord's frame of what the mod chose:
     discord_text=        the two lines, a template (the mod's DEFAULT_TEXT when the line is not there)
     discord_image=       the large picture: an art asset's key of the Discord application, or an https:// link to a
                          picture (the mod's default: longshot, the application's art)
     discord_image_text=  the picture's hover text, a template
   Discord takes 2 to 128 bytes a line: a shorter line is left out, a longer one cut at a whole letter. (Not
   discord_status=: that is the Insert menu's own row, Discord status on or off.) */
#include "discord_activity.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define BREAK '\x1e'   /* (the mod's {break} in a filled template: no line of the file may hold it) */

/* (a cut that does not split a UTF-8 letter: back to the start of the letter at n) */
static size_t utf8_cut(const char *s, size_t n) {
    while (n && ((unsigned char)s[n] & 0xc0) == 0x80) n--;
    return n;
}

int discord_lines_line(DiscordLines *l, const char *line) {
    static const struct { const char *key; size_t at, size, has; } keys[] = {
        {"discord_text=", offsetof(DiscordLines, text), sizeof l->text, offsetof(DiscordLines, has_text)},
        {"discord_image=", offsetof(DiscordLines, image), sizeof l->image, offsetof(DiscordLines, has_image)},
        {"discord_image_text=", offsetof(DiscordLines, image_text), sizeof l->image_text, offsetof(DiscordLines, has_image_text)},
    };
    for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) {
        const size_t n = strlen(keys[i].key);
        if (strncmp(line, keys[i].key, n)) continue;
        char *dst = (char *)l + keys[i].at;
        const char *v = line + n;
        size_t len = strcspn(v, "\r\n");
        if (len > keys[i].size - 1) len = utf8_cut(v, keys[i].size - 1);   /* (a whole letter: the mod gets UTF-8) */
        memcpy(dst, v, len);
        dst[len] = 0;
        for (char *p = dst; *p; p++)
            if (*p == BREAK) *p = ' ';
        *(int *)((char *)l + keys[i].has) = 1;
        return 1;
    }
    return 0;
}

void discord_line(const char *s, char *out, size_t cap) {
    if (!cap) return;
    size_t len = s ? strlen(s) : 0;
    if (len > DISCORD_LINE_MAX) len = utf8_cut(s, DISCORD_LINE_MAX);
    if (len > cap - 1) len = utf8_cut(s, cap - 1);
    if (len) memcpy(out, s, len);
    out[len] = 0;
}

/* s as a JSON string's inside (quotes, backslashes and control characters escaped) after out[*o]: 0 when it does not fit */
static int json_text(char *out, size_t cap, size_t *o, const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        char esc[8];
        const char *put_s = esc;
        if (*p == '"') put_s = "\\\"";
        else if (*p == '\\') put_s = "\\\\";
        else if (*p < 0x20) snprintf(esc, sizeof esc, "\\u%04x", *p);
        else esc[0] = (char)*p, esc[1] = 0;
        const size_t n = strlen(put_s);
        if (*o + n + 1 > cap) return 0;
        memcpy(out + *o, put_s, n), *o += n;
    }
    out[*o] = 0;
    return 1;
}

static int put(char *out, size_t cap, size_t *o, const char *s) {
    const size_t n = strlen(s);
    if (*o + n + 1 > cap) return 0;
    memcpy(out + *o, s, n + 1), *o += n;
    return 1;
}

int discord_image_ok(const char *s) {
    const size_t n = s ? strlen(s) : 0;
    if (!n || n > 256) return 0;
    if (!strncmp(s, "https://", 8)) {
        for (const char *p = s; *p; p++)
            if ((unsigned char)*p <= ' ' || *p == '"' || *p == '\\') return 0;
        return n > 8;
    }
    if (n > 32) return 0;
    for (const char *p = s; *p; p++)
        if (!(isalnum((unsigned char)*p) || *p == '_' || *p == '-')) return 0;
    return 1;
}

size_t discord_activity_json(const DiscordActivity *a, unsigned nonce, unsigned long pid, char *out, size_t cap) {
    char head[160];
    size_t o = 0;
    snprintf(head, sizeof head, "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"%u\",\"args\":{\"pid\":%lu", nonce, pid);
    int ok = put(out, cap, &o, head);
    if (!a) {   /* (no activity: Discord clears the status, "Playing Longshot" alone) */
        ok = ok && put(out, cap, &o, "}}");
    } else {
        char details[DISCORD_LINE_MAX + 1], state[DISCORD_LINE_MAX + 1], text[DISCORD_LINE_MAX + 1], stamp[64];
        discord_line(a->details, details, sizeof details);
        discord_line(a->state, state, sizeof state);
        discord_line(a->large_text, text, sizeof text);
        const char *image = discord_image_ok(a->large_image) ? a->large_image : "longshot";
        ok = ok && put(out, cap, &o, ",\"activity\":{");
        if (strlen(details) >= 2) ok = ok && put(out, cap, &o, "\"details\":\"") && json_text(out, cap, &o, details) && put(out, cap, &o, "\",");
        if (strlen(state) >= 2) ok = ok && put(out, cap, &o, "\"state\":\"") && json_text(out, cap, &o, state) && put(out, cap, &o, "\",");
        if (a->has_start) {
            snprintf(stamp, sizeof stamp, "\"timestamps\":{\"start\":%lld},", a->start);
            ok = ok && put(out, cap, &o, stamp);
        }
        ok = ok && put(out, cap, &o, "\"assets\":{\"large_image\":\"") && json_text(out, cap, &o, image) && put(out, cap, &o, "\"");
        if (strlen(text) >= 2) ok = ok && put(out, cap, &o, ",\"large_text\":\"") && json_text(out, cap, &o, text) && put(out, cap, &o, "\"");
        ok = ok && put(out, cap, &o, "}}}}");
    }
    if (!ok) {
        if (cap) out[0] = 0;
        return 0;
    }
    return o;
}
