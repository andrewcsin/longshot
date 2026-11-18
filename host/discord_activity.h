/* (longshot) What the Discord status says (discord_activity.c): the player's settings, the templates filled in, the
   activity's JSON. No I/O and no game state: host/discord_rpc.c reads the settings and the game's place and sends it. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* The status's text, from longshot_options.ini (discord_*= lines, see discord_activity.c). Each text is a template:
   {area} the place Link is (Kakariko Village), {map} the game's own name for the map, {age} Child or Adult, {version}
   Longshot's release (v3.0.0); {{ and }} a brace. */
typedef struct {
    char details[256], state[256];               /* in a map */
    char title_details[256], title_state[256];   /* anywhere else: the title, before Link is first seen */
    char image[260], image_text[256];            /* the large picture (an art asset's key or an https:// link) and its text */
} DiscordSettings;

/* What the templates are filled with ("" when not known). */
typedef struct {
    const char *area, *map, *age, *version;
    int in_map;
} DiscordFields;

void discord_settings_default(DiscordSettings *s);
/* One line of the options file: a discord_*= line sets its text (an empty value: that line of the status left out); any
   other line is left alone. 1 when the line was one of these. */
int discord_settings_line(DiscordSettings *s, const char *line);

/* tmpl filled in (unknown {names} kept as they are), cut to Discord's 128 bytes at a whole UTF-8 letter, its outer
   spaces taken off. Its length. */
size_t discord_expand(const char *tmpl, const DiscordFields *f, char *out, size_t cap);

/* The SET_ACTIVITY frame's JSON for these settings and fields. A text shorter than Discord's 2 letters is left out. Its
   length, 0 when it does not fit. */
size_t discord_activity_json(const DiscordSettings *s, const DiscordFields *f, unsigned nonce, unsigned long pid,
                             long long started, char *out, size_t cap);

/* Whether the player is in a map: one known, and Link's update ran within the last DISCORD_IN_MAP_NS (the pause menu, a
   cutscene and a load keep him out of it for a while; the title, for good). */
#define DISCORD_IN_MAP_NS 90000000000LL
int discord_in_map(int map_known, int64_t link_seen_ns, int64_t now_ns);
