/* (longshot) The text of the overlay panel (the control bridge's `overlay` command, docs/control.md; vk_menu.cpp draws it) and
   the rules both sides hold it to: the bridge (host/control.c) checks what a client sends and hands the renderer only what
   passes, and the renderer, which draws whatever it is handed, runs the same function over it. Plain C and C++ (control.c
   is C), no state. tests/control_test.c checks it (control_test <folder> overlay). */
#pragma once

#include <stddef.h>
#include <string.h>

#define OVERLAY_TEXT_MAX 2048    /* bytes of text kept, without the NUL */
#define OVERLAY_TEXT_LINES 16    /* lines kept */
enum { OVERLAY_TEXT_BAD_UTF8 = -1, OVERLAY_TEXT_TOO_LONG = -2, OVERLAY_TEXT_TOO_MANY_LINES = -3 };

/* The character at p (n bytes left): its length in bytes and its code point in *cp, or 0 when it is not well-formed UTF-8
   (strict: no overlong form, no surrogate half, nothing past U+10FFFF, no stray or missing continuation byte) */
static inline int overlay_text_decode(const unsigned char *p, size_t n, unsigned *cp) {
    const unsigned c = p[0];
    int len;
    unsigned v;
    if (c < 0x80) return *cp = c, 1;
    if (c >= 0xC2 && c <= 0xDF) len = 2, v = c & 0x1F;
    else if (c >= 0xE0 && c <= 0xEF) len = 3, v = c & 0x0F;
    else if (c >= 0xF0 && c <= 0xF4) len = 4, v = c & 0x07;
    else return 0;
    if (n < (size_t)len) return 0;
    for (int i = 1; i < len; i++) {
        if ((p[i] & 0xC0) != 0x80) return 0;
        v = v << 6 | (p[i] & 0x3F);
    }
    if ((len == 3 && v < 0x800) || (len == 4 && v < 0x10000) || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return 0;
    return *cp = v, len;
}

/* A character the panel leaves out: the control characters (C0, DEL, C1; the newline is kept apart, as a line's end), and
   the invisible formatting ones that change how text reads or hide it (the Arabic letter mark, zero-width and direction
   marks, the line and paragraph separators and the embeddings and overrides, the word joiner and invisible operators and the
   isolates, the byte order mark) */
static inline int overlay_text_dropped(unsigned cp) {
    return cp < 0x20 || (cp >= 0x7F && cp <= 0x9F) || cp == 0x061C || (cp >= 0x200B && cp <= 0x200F) ||
           (cp >= 0x2028 && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x2069) || cp == 0xFEFF;
}

/* The text a client sent (n bytes, no NUL needed) as the panel keeps it, into out (OVERLAY_TEXT_MAX + 1 bytes, NUL
   ended): lines end at a \n; the dropped characters are gone (a \r with them); blank lines at the end are cut, at the start
   kept. Returns the bytes kept and the lines in *lines. A text with nothing to see (only spaces, newlines and dropped
   characters) is empty: 0 bytes, 0 lines, a clear. A negative code instead: OVERLAY_TEXT_BAD_UTF8 (anywhere in it),
   OVERLAY_TEXT_TOO_LONG (more than OVERLAY_TEXT_MAX bytes of what is kept: the cap is on what stays, a character is
   never cut), OVERLAY_TEXT_TOO_MANY_LINES (more than OVERLAY_TEXT_LINES). out is left unspecified then. */
static inline int overlay_text_clean(const char *in, size_t n, char *out, int *lines) {
    const unsigned char *p = (const unsigned char *)in;
    size_t kept = 0, pending = 0;   /* (pending: newlines read, written once a character follows them: none at the end) */
    int visible = 0, rows = 0;
    *lines = 0;
    out[0] = 0;
    for (size_t i = 0; i < n;) {
        unsigned cp;
        const int len = overlay_text_decode(p + i, n - i, &cp);
        if (!len) return OVERLAY_TEXT_BAD_UTF8;
        if (cp == '\n') pending++;
        else if (!overlay_text_dropped(cp)) {
            if (kept + pending + (size_t)len > OVERLAY_TEXT_MAX) return OVERLAY_TEXT_TOO_LONG;
            const int total = rows ? rows + (int)pending : (int)pending + 1;   /* (the line this character is on) */
            if (total > OVERLAY_TEXT_LINES) return OVERLAY_TEXT_TOO_MANY_LINES;
            rows = total;
            while (pending) out[kept++] = '\n', pending--;
            memcpy(out + kept, p + i, (size_t)len);
            kept += (size_t)len;
            visible |= cp != ' ' && cp != 0xA0;
        }
        i += (size_t)len;
    }
    if (!visible) return out[0] = 0, 0;
    out[kept] = 0;
    *lines = rows;
    return (int)kept;
}
