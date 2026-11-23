/* The old engine's Discord text logic (host/discord_activity.c, oot_area_names.c, discord_rpc.c activity_now) run on a
   table of states: each line of stdin a command, its fields hex-encoded ("-" NULL), each answer one line of stdout. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "oot_area_names.h"
#include "discord_activity.h"

static char *unhex(const char *s) {
    if (!strcmp(s, "-")) return NULL;
    if (!strcmp(s, "~")) s = "";
    size_t n = strlen(s) / 2;
    char *o = malloc(n + 1);
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        sscanf(s + 2 * i, "%2x", &v);
        o[i] = (char)v;
    }
    o[n] = 0;
    return o;
}
static void hexout(const char *s) {
    if (!*s) { printf("~"); return; }
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) printf("%02x", *p);
}

int main(void) {
    static char line[1 << 16];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        char *f[32];
        int n = 0;
        for (char *t = strtok(line, " "); t && n < 32; t = strtok(NULL, " ")) f[n++] = t;
        if (!n) continue;
        if (!strcmp(f[0], "A")) {
            char *map = unhex(f[1]), out[256];
            hos_oot_area_name(map, out, sizeof out);
            hexout(out), printf("\n");
        } else if (!strcmp(f[0], "H")) {
            char out[16];
            discord_hearts_text(atoi(f[1]), out, sizeof out);
            hexout(out), printf("\n");
        } else if (!strcmp(f[0], "V")) {
            char *raw = unhex(f[1]), v[64], b[64], c[64], r[64];
            discord_version_parts(raw, v, b, c, r, sizeof v);
            hexout(v), printf(" "), hexout(b), printf(" "), hexout(c), printf(" "), hexout(r), printf("\n");
        } else if (!strcmp(f[0], "L")) {
            char *tmpl = unhex(f[1]), *v[12];
            for (int i = 0; i < 12; i++) v[i] = unhex(f[2 + i]);
            const DiscordFields d = {v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11]};
            char a[200], b[200];
            discord_lines(tmpl, &d, a, sizeof a, b, sizeof b);
            hexout(a), printf(" "), hexout(b), printf("\n");
        } else if (!strcmp(f[0], "S")) {
            /* S map seen flags child life max rupees tokens pieces version text image image_text */
            char *map = unhex(f[1]);
            const int seen = atoi(f[2]), flags = atoi(f[3]), child = atoi(f[4]);
            const int life = atoi(f[5]), max_life = atoi(f[6]), rupees = atoi(f[7]), tokens = atoi(f[8]), pieces = atoi(f[9]);
            char *raw = unhex(f[10]), *text = unhex(f[11]), *image = unhex(f[12]), *image_text = unhex(f[13]);
            DiscordSettings s;
            discord_settings_default(&s);
            char opt[1200];
            if (text) snprintf(opt, sizeof opt, "discord_text=%s", text), discord_settings_line(&s, opt);
            if (image) snprintf(opt, sizeof opt, "discord_image=%s", image), discord_settings_line(&s, opt);
            if (image_text) snprintf(opt, sizeof opt, "discord_image_text=%s", image_text), discord_settings_line(&s, opt);
            char version[64], build[64], commit[64], release[64], area[128] = "";
            discord_version_parts(raw, version, build, commit, release, sizeof version);
            const int known = map && *map;
            if (known) hos_oot_area_name(map, area, sizeof area);
            const int in_map = discord_in_map(known, seen ? 1000 : 0, 1000 + (seen ? 1 : 0));
            char hearts[16] = "", max_hearts[16] = "", rupee_text[16] = "", token_text[16] = "", piece_text[16] = "";
            if (in_map && flags) {
                if (life >= 0 && max_life > 0) discord_hearts_text(life, hearts, sizeof hearts), discord_hearts_text(max_life, max_hearts, sizeof max_hearts);
                if (rupees >= 0) snprintf(rupee_text, sizeof rupee_text, "%d", rupees);
                if (tokens >= 0) snprintf(token_text, sizeof token_text, "%d", tokens);
                if (pieces >= 0) snprintf(piece_text, sizeof piece_text, "%d", pieces);
            }
            const DiscordFields d = {in_map ? area : "", in_map ? map : "", in_map && flags ? (child ? "Child" : "Adult") : "",
                                     version, build, commit, release, hearts, max_hearts, rupee_text, token_text, piece_text};
            char json[1600];
            if (!discord_activity_json(&s, &d, 0, 42, 1700000000, json, sizeof json)) {
                DiscordSettings plain;
                discord_settings_default(&plain);
                discord_activity_json(&plain, &d, 0, 42, 1700000000, json, sizeof json);
            }
            hexout(json), printf("\n");
        }
        fflush(stdout);
    }
    return 0;
}
