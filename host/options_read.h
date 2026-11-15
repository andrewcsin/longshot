/* (longshot) What the player's settings file says, longshot_options.ini at hos_options_file()'s path (host/options_path.c: where it
   is): its key=value lines, read at startup before anything is initialised. Header-only, so tests/test_options_file.py runs it
   as it is with its own hos_options_file; a caller (and a check that pastes code that calls it) declares hos_options_file
   (host/options_path.h) first.

   A line is read as fgets reads it into the caller's buffer: a longer one comes in pieces, and each piece is a line. A line
   without an '=' says nothing. The key is what comes before the first '='; the value is what follows it, up to the line's end
   (\r\n cut). No file (an empty path included) says nothing. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HOS_OPTIONS_LINE 80   /* (the line buffer of hos_options_text and hos_options_int, and of the callers that keep to it) */

typedef void (*HosOptionVisit)(const char *key, const char *value, void *context);

/* visits every line of the file with its key and value, in order, line (size bytes) the buffer they are read into and the
   key's cut into: 1, or 0 when the file does not open */
static inline int hos_options_each(char *line, size_t size, HosOptionVisit visit, void *context) {
    FILE *f = fopen(hos_options_file(), "r");
    if (!f) return 0;
    while (fgets(line, (int)size, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        eq[1 + strcspn(eq + 1, "\r\n")] = 0;
        visit(line, eq + 1, context);
    }
    fclose(f);
    return 1;
}

typedef struct {
    const char *key;
    char *out;
    size_t size;
    int found;
} HosOptionText;

static inline void hos_options_take_text(const char *key, const char *value, void *context) {
    HosOptionText *t = (HosOptionText *)context;
    if (strcmp(key, t->key)) return;
    snprintf(t->out, t->size, "%s", value);
    t->found = 1;
}

/* the value of key in out (size bytes), from the last line that sets it: 1, or 0 when none does (out untouched) */
static inline int hos_options_text(const char *key, char *out, size_t size) {
    if (!size) return 0;
    char line[HOS_OPTIONS_LINE];
    HosOptionText t = {key, out, size, 0};
    hos_options_each(line, sizeof line, hos_options_take_text, &t);
    return t.found;
}

/* the value of key as atoi reads it, from the last line that sets it, else otherwise */
static inline int hos_options_int(const char *key, int otherwise) {
    char text[HOS_OPTIONS_LINE];
    return hos_options_text(key, text, sizeof text) ? atoi(text) : otherwise;
}
