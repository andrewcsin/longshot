/* (longshot) What the Discord status says (discord_activity.h).

   In a map: the place Link is ("Kakariko Village"). Anywhere else (the title, the start before Link is first seen):
   "Longshot" and the release, as before. Both are the player's to change in longshot_options.ini (kept as they are by the
   menu's saves):
     discord_details=        the first line in a map             (default: {area} - {age})
     discord_state=          the second line in a map            (default: Longshot {version} {build})
     discord_title_details=  the first line anywhere else        (default: Longshot)
     discord_title_state=    the second line anywhere else       (default: Longshot {version} {build})
     discord_image=          the large picture: an art asset's key of the Discord application, or an https:// link to a
                             picture (default: longshot, the application's art)
     discord_image_text=     the picture's text                  (default: Longshot {version} {build} [{commit}])
   The version comes in parts: {version} v3.0.0, {build} RC7, {commit} 25-g7a029028, {release} all of it
   (v3.0.0-rc.7-25-g7a029028); a part that is empty takes with it the brackets around it and its extra space ("Longshot
   {version} {build} [{commit}]" on a release: "Longshot v3.0.0"). An empty value leaves that line out. The application itself (its name above the status, its art) is discord_app_id=
   (host/discord_rpc.c). Discord takes 2 to 128 letters a line; longer is cut. */
#include "discord_activity.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

void discord_settings_default(DiscordSettings *s) {
    memset(s, 0, sizeof *s);
    snprintf(s->details, sizeof s->details, "{area} - {age}");
    snprintf(s->state, sizeof s->state, "Longshot {version} {build}");
    snprintf(s->title_details, sizeof s->title_details, "Longshot");
    snprintf(s->title_state, sizeof s->title_state, "Longshot {version} {build}");
    snprintf(s->image, sizeof s->image, "longshot");
    snprintf(s->image_text, sizeof s->image_text, "Longshot {version} {build} [{commit}]");
}

int discord_settings_line(DiscordSettings *s, const char *line) {
    static const struct { const char *key; size_t at; size_t size; } keys[] = {
        {"discord_details=", offsetof(DiscordSettings, details), sizeof s->details},
        {"discord_state=", offsetof(DiscordSettings, state), sizeof s->state},
        {"discord_title_details=", offsetof(DiscordSettings, title_details), sizeof s->title_details},
        {"discord_title_state=", offsetof(DiscordSettings, title_state), sizeof s->title_state},
        {"discord_image=", offsetof(DiscordSettings, image), sizeof s->image},
        {"discord_image_text=", offsetof(DiscordSettings, image_text), sizeof s->image_text},
    };
    for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) {
        const size_t n = strlen(keys[i].key);
        if (strncmp(line, keys[i].key, n)) continue;
        char *dst = (char *)s + keys[i].at;
        snprintf(dst, keys[i].size, "%s", line + n);
        dst[strcspn(dst, "\r\n")] = 0;
        return 1;
    }
    return 0;
}

/* (a cut that does not split a UTF-8 letter: back to the start of the letter at n) */
static size_t utf8_cut(const char *s, size_t n) {
    while (n && ((unsigned char)s[n] & 0xc0) == 0x80) n--;
    return n;
}

size_t discord_expand(const char *tmpl, const DiscordFields *f, char *out, size_t cap) {
    if (!cap) return 0;
    char buf[512];
    size_t o = 0;
    for (const char *p = tmpl ? tmpl : ""; *p && o + 1 < sizeof buf;) {
        if ((p[0] == '{' && p[1] == '{') || (p[0] == '}' && p[1] == '}')) {
            buf[o++] = *p, p += 2;
            continue;
        }
        const char *value = NULL;
        size_t len = 0;
        static const char *const fields[] = {"{area}", "{map}", "{age}", "{version}", "{build}", "{commit}", "{release}"};
        for (int k = 0; k < 7; k++) {
            len = strlen(fields[k]);
            if (!strncmp(p, fields[k], len)) {
                const char *const values[] = {f->area, f->map, f->age, f->version, f->build, f->commit, f->release};
                value = values[k] ? values[k] : "";
                break;
            }
        }
        if (value) {
            for (const char *v = value; *v && o + 1 < sizeof buf; v++) buf[o++] = *v;
            p += len;
        } else {
            buf[o++] = *p++;
        }
    }
    buf[o] = 0;
    {   /* (what an empty part leaves: "[]", "()", "[ ]" go, runs of spaces become one) */
        size_t w = 0;
        for (size_t r = 0; r < o;) {
            const char open = buf[r];
            if (open == '[' || open == '(') {
                size_t q = r + 1;
                while (q < o && buf[q] == ' ') q++;
                if (q < o && buf[q] == (open == '[' ? ']' : ')')) {
                    r = q + 1;
                    continue;
                }
            }
            if (buf[r] == ' ' && w && buf[w - 1] == ' ') {
                r++;
                continue;
            }
            buf[w++] = buf[r++];
        }
        buf[w] = 0, o = w;
    }
    /* (outer spaces off, and a dash left at either end by a field that was empty: "Kakariko Village - " with no age;
       then Discord's 128 bytes) */
    size_t a = 0, b = o;
    for (int again = 1; again;) {
        again = 0;
        while (a < b && (buf[a] == ' ' || buf[a] == '\t')) a++;
        while (b > a && (buf[b - 1] == ' ' || buf[b - 1] == '\t')) b--;
        if (b - a >= 2 && buf[b - 1] == '-' && buf[b - 2] == ' ') b -= 2, again = 1;
        if (b - a >= 2 && buf[a] == '-' && buf[a + 1] == ' ') a += 2, again = 1;
        if (b - a == 1 && buf[a] == '-') b = a;
    }
    size_t n = b - a;
    if (n > 128) n = utf8_cut(buf + a, 128);
    if (n > cap - 1) n = utf8_cut(buf + a, cap - 1);
    memcpy(out, buf + a, n);
    out[n] = 0;
    while (n && (out[n - 1] == ' ' || out[n - 1] == '\t')) out[--n] = 0;
    return n;
}

/* s as a JSON string's inside (quotes, backslashes and control characters escaped) after out[*o]: 0 when it does not fit */
static int json_text(char *out, size_t cap, size_t *o, const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        char esc[8];
        const char *add = esc;
        if (*p == '"') add = "\\\"";
        else if (*p == '\\') add = "\\\\";
        else if (*p < 0x20) snprintf(esc, sizeof esc, "\\u%04x", *p);
        else esc[0] = (char)*p, esc[1] = 0;
        const size_t n = strlen(add);
        if (*o + n + 1 > cap) return 0;
        memcpy(out + *o, add, n), *o += n;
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

/* (a picture: an art asset's key, letters, digits, _ and -, or an https:// link with no space or quote) */
static int valid_image(const char *s) {
    const size_t n = strlen(s);
    if (!n || n > 256) return 0;
    if (!strncmp(s, "https://", 8)) {
        for (const char *p = s; *p; p++)
            if ((unsigned char)*p <= ' ' || *p == '"' || *p == '\\') return 0;
        return n > 8;
    }
    if (n > 32) return 0;
    for (const char *p = s; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-'))
            return 0;
    return 1;
}

size_t discord_activity_json(const DiscordSettings *s, const DiscordFields *f, unsigned nonce, unsigned long pid,
                             long long started, char *out, size_t cap) {
    char details[160], state[160], image_text[160], head[160];
    discord_expand(f->in_map ? s->details : s->title_details, f, details, sizeof details);
    discord_expand(f->in_map ? s->state : s->title_state, f, state, sizeof state);
    discord_expand(s->image_text, f, image_text, sizeof image_text);
    const char *image = valid_image(s->image) ? s->image : "longshot";
    size_t o = 0;
    snprintf(head, sizeof head, "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"%u\",\"args\":{\"pid\":%lu,\"activity\":{", nonce, pid);
    int ok = put(out, cap, &o, head);
    const char *sep = "";
    if (strlen(details) >= 2) ok = ok && put(out, cap, &o, "\"details\":\"") && json_text(out, cap, &o, details) && put(out, cap, &o, "\""), sep = ",";
    if (strlen(state) >= 2)
        ok = ok && put(out, cap, &o, sep) && put(out, cap, &o, "\"state\":\"") && json_text(out, cap, &o, state) && put(out, cap, &o, "\""), sep = ",";
    char stamp[64];
    snprintf(stamp, sizeof stamp, "\"timestamps\":{\"start\":%lld},", started);
    ok = ok && put(out, cap, &o, sep) && put(out, cap, &o, stamp) && put(out, cap, &o, "\"assets\":{\"large_image\":\"") &&
         json_text(out, cap, &o, image) && put(out, cap, &o, "\"");
    if (strlen(image_text) >= 2) ok = ok && put(out, cap, &o, ",\"large_text\":\"") && json_text(out, cap, &o, image_text) && put(out, cap, &o, "\"");
    ok = ok && put(out, cap, &o, "}}}}");
    if (!ok) {
        if (cap) out[0] = 0;
        return 0;
    }
    return o;
}

int discord_in_map(int map_known, int64_t link_seen_ns, int64_t now_ns) {
    return map_known && link_seen_ns && now_ns - link_seen_ns < DISCORD_IN_MAP_NS;
}

/* (a pre-release's name made readable: "rc.7" "RC7", "beta.2" "Beta 2", "nightly-70" "Nightly 70") */
static void pretty_build(const char *s, size_t n, char *out, size_t cap) {
    char word[32] = "", num[32] = "";
    size_t i = 0, w = 0, d = 0;
    while (i < n && isalpha((unsigned char)s[i]) && w + 1 < sizeof word) word[w++] = s[i++];
    word[w] = 0;
    while (i < n && (s[i] == '.' || s[i] == '-' || s[i] == '_')) i++;
    while (i < n && isdigit((unsigned char)s[i]) && d + 1 < sizeof num) num[d++] = s[i++];
    num[d] = 0;
    if (!w || i != n) {   /* (not a word and a number: as it is) */
        snprintf(out, cap, "%.*s", (int)n, s);
        return;
    }
    for (size_t k = 0; k < w; k++)
        word[k] = (char)(w <= 2 ? toupper((unsigned char)word[k]) : k ? tolower((unsigned char)word[k]) : toupper((unsigned char)word[k]));
    snprintf(out, cap, "%s%s%s", word, d && w > 2 ? " " : "", num);
}

static int is_hex(const char *s, size_t n) {
    if (!n) return 0;
    for (size_t i = 0; i < n; i++)
        if (!isxdigit((unsigned char)s[i])) return 0;
    return 1;
}

void discord_version_parts(const char *raw, char *version, char *build, char *commit, char *release, size_t cap) {
    if (!cap) return;
    version[0] = build[0] = commit[0] = release[0] = 0;
    if (!raw) return;
    size_t n = strcspn(raw, " +");   /* ("v3.0.0-rc.7 (source ...)": the release alone) */
    snprintf(release, cap, "%.*s", (int)n, raw);
    const char *s = release;
    n = strlen(s);
    /* (from the end: -dirty, then git describe's -<count>-g<hash>) */
    int dirty = 0;
    if (n >= 6 && !strcmp(s + n - 6, "-dirty")) dirty = 1, n -= 6;
    size_t tail = n;
    {
        size_t g = n;
        while (g && s[g - 1] != '-') g--;   /* (the last part) */
        if (g >= 2 && s[g] == 'g' && is_hex(s + g + 1, n - g - 1)) {
            size_t c = g - 1;
            while (c && s[c - 1] != '-') c--;   /* (the count before it) */
            int digits = c < g - 1;
            for (size_t k = c; k < g - 1; k++) digits &= isdigit((unsigned char)s[k]) != 0;
            if (c >= 2 && digits) tail = c - 1;
        }
    }
    if (tail < n) snprintf(commit, cap, "%.*s%s", (int)(n - tail - 1), s + tail + 1, dirty ? "-dirty" : "");
    else if (dirty) snprintf(commit, cap, "dirty");
    n = tail;
    /* (v<numbers>.<numbers>... then an optional -<pre-release>) */
    size_t v = 0;
    if (v < n && s[v] == 'v') v++;
    const size_t digits_at = v;
    while (v < n && (isdigit((unsigned char)s[v]) || s[v] == '.')) v++;
    if (v > digits_at && isdigit((unsigned char)s[digits_at]) && memchr(s + digits_at, '.', v - digits_at)) {
        snprintf(version, cap, "%s%.*s", s[0] == 'v' ? "" : "v", (int)v, s);
        if (v < n && s[v] == '-') pretty_build(s + v + 1, n - v - 1, build, cap);
        else if (v < n) snprintf(build, cap, "%.*s", (int)(n - v), s + v);
    } else if (!commit[0] && is_hex(s, n) && n >= 7) {
        snprintf(commit, cap, "%.*s%s", (int)n, s, dirty ? "-dirty" : "");   /* (a bare hash: a checkout with no tag) */
    } else {
        /* ("nightly-70": a name and a number, made readable, as the build; anything else as it is, the version) */
        size_t dash = 0;
        while (dash < n && s[dash] != '-') dash++;
        int named = dash && dash + 1 < n;
        for (size_t k = 0; k < dash && named; k++) named &= isalpha((unsigned char)s[k]) != 0;
        for (size_t k = dash + 1; k < n && named; k++) named &= isdigit((unsigned char)s[k]) != 0;
        if (named) pretty_build(s, n, build, cap);
        else snprintf(version, cap, "%.*s", (int)n, s);
    }
}
