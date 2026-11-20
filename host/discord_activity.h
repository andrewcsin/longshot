/* (longshot) The Discord status's frames (discord_activity.c): the player's lines of longshot_options.ini, and the
   SET_ACTIVITY frame's JSON for an activity system/discord chose (modapi/system/discord, through longshot/presence:
   host/modapi/presence.c). What the status says is the mod's: the template, the place, the hearts, the version. Here are
   only Discord's own rules, which hold whatever the mod asks: a line cut to 128 bytes at a whole letter and left out
   under 2, a picture that is an art asset's key or an https:// link, the JSON escaped. No I/O and no game state:
   host/discord_rpc.c reads the file and owns the connection. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define DISCORD_LINE_MAX 128     /* Discord's: a line's bytes at most (details, state, the hover text) */
#define PRESENCE_TEXT_MAX 1024   /* longshot/presence: a text the mod hands over, bytes at most (LimitError past it) */

/* The status's texts, from longshot_options.ini: discord_text=, discord_image=, discord_image_text= (the mod's
   presence.options()). Each has_* 0 when its line is not in the file (the mod then has its default); a line that is
   there but empty is "" (no status but the picture). Not discord_status=: that is the Insert menu's own row, the
   status on or off. */
typedef struct DiscordLines_ {
    char text[512];
    char image[260], image_text[256];
    int has_text, has_image, has_image_text;
} DiscordLines;

/* One line of the options file: a discord_text=, discord_image= or discord_image_text= line sets it (its end of line off, a
   0x1e a space, cut at a whole letter); any other line is left alone. 1 when the line was one of these. */
int discord_lines_line(DiscordLines *l, const char *line);

/* What the status shows (longshot/presence's PresenceActivity): each text NUL-terminated, "" when left out */
typedef struct DiscordActivity_ {
    char details[PRESENCE_TEXT_MAX + 1], state[PRESENCE_TEXT_MAX + 1];
    char large_image[PRESENCE_TEXT_MAX + 1], large_text[PRESENCE_TEXT_MAX + 1];
    int has_start;
    long long start;   /* Unix seconds: Discord's elapsed time */
} DiscordActivity;

/* s cut to Discord's 128 bytes at a whole UTF-8 letter, into out (cap bytes) */
void discord_line(const char *s, char *out, size_t cap);

/* A picture Discord takes: an art asset's key (1 to 32 letters, digits, _ and -) or an https:// link (no space, quote or
   backslash, at most 256 bytes) */
int discord_image_ok(const char *s);

/* The SET_ACTIVITY frame's JSON: a's details and state (each left out under 2 bytes), its start, its picture ("longshot"
   when it is none Discord takes) and the picture's text; a NULL a, no activity (the status cleared). Its length, 0 when it
   does not fit. */
size_t discord_activity_json(const DiscordActivity *a, unsigned nonce, unsigned long pid, char *out, size_t cap);
