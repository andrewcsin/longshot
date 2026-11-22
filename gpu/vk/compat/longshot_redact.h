// What a line of the logs leaves out, one implementation for the host (C) and the renderer (C++), run on every line of every
// output (the saved log, the Bug report's copy of it, the crash window's clipboard report and the JSON it posts): the home
// folder, as a whole, written ~ (%USERPROFILE% on Windows); the user's name as a folder of any path <user> (/run/media/<user>,
// D:\Users\<user>, /var/home/<user>); the label of a mount point <disk> (/mnt/<label>, /run/media/<user>/<label>,
// /media/<user>/<label>, which is a disk's name and often a person's); the host of a UNC path <host> (\\NAS-NAME\share,
// \\?\UNC\NAS-NAME\share, //NAS-NAME/share); the name a player gave their controller or a sound device <device>
// (hid: controller "Janes DualSense", audio: output on Janes Speakers (3 devices), audio in: Private Mic open (48000 Hz)).
// The rest of the line, the rest of each path too, stays as it is: the drive, the folders around a mount point, the guid and
// mapping of a controller, the audio line's own shape. Used by the game's log as it writes it (host/log_redact.c), the crash
// window (host/hos_crash_dialog.h hos_crash_redact_line) and the Insert menu's Bug report (gpu/vk/vk_bug_report.cpp redact).
// A line redacted again comes out the same: ~, %USERPROFILE%, <user>, <disk>, <host> and <device> are never a home folder, a
// name, a label, a host or a device to take out.
#ifndef LONGSHOT_REDACT_H
#define LONGSHOT_REDACT_H

#include <stddef.h>
#include <string.h>

static inline int longshot_redact_sep(char c) { return c == '/' || c == '\\'; }
/* (a character a file or folder name has: a name ends at any other) */
static inline int longshot_redact_name_char(char c) {
    const unsigned char u = (unsigned char)c;
    return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || c == '.' || c == '_' || c == '-' || u >= 0x80;
}
/* (Windows: either separator for either, in any case) */
static inline int longshot_redact_matches_at(const char *s, size_t n, size_t at, const char *what, size_t wn, int windows) {
    if (!wn || at + wn > n) return 0;
    for (size_t i = 0; i < wn; i++) {
        char a = s[at + i], b = what[i];
        if (longshot_redact_sep(a) && longshot_redact_sep(b)) {
            if (!windows && a != b) return 0;
            continue;
        }
        if (windows) {
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        }
        if (a != b) return 0;
    }
    return 1;
}
/* (the text ending at sep, a separator, is lit, a whole path's root: it starts the text or follows a character that is no
   name's and no separator's) */
static inline int longshot_redact_root_at(const char *s, size_t sep, const char *lit) {
    const size_t rn = strlen(lit);
    if (sep + 1 < rn || memcmp(s + sep + 1 - rn, lit, rn)) return 0;
    const size_t at = sep + 1 - rn;
    return at == 0 || (!longshot_redact_name_char(s[at - 1]) && !longshot_redact_sep(s[at - 1]));
}
/* (i starts a token: the text before it is nothing, or a space or punctuation a path follows in a line; a share right
   after an arrow, a pipe or a colon is a path too (->\\HOST\share, dir:\\HOST\share), while a URL's "//" is not a UNC
   path (https://example.com)) */
static inline int longshot_redact_token_start(const char *s, size_t n, size_t i) {
    if (i == 0) return 1;
    const char c = s[i - 1];
    if (c == ':') return !(i + 1 < n && s[i] == '/' && s[i + 1] == '/');
    return c == ' ' || c == '\t' || c == '"' || c == '\'' || c == '(' || c == '[' || c == '{' || c == '=' || c == ',' ||
           c == ';' || c == '>' || c == '|';
}
/* (i: the first byte of a path component, after its separator. Whether that component is a mount point's label: the first
   under /mnt, or the one after the user's own under /media/<user> and /run/media/<user>. A label is a disk's name, and a
   player's disk is often named after them; the root and the folders below the label stay) */
static inline int longshot_redact_mount_label(const char *s, size_t i) {
    if (i < 5 || !longshot_redact_sep(s[i - 1])) return 0;
    size_t k = i - 1;   /* (a separator: the root's last one is this component's own, or the one before it) */
    for (size_t n = 0;; n++) {
        if (n == 0 && longshot_redact_root_at(s, k, "/mnt/")) return 1;
        if (n == 1 && (longshot_redact_root_at(s, k, "/media/") || longshot_redact_root_at(s, k, "/run/media/"))) return 1;
        if (n) return 0;   /* (deeper than a label: a folder of a disk's) */
        size_t p = k;      /* (the separator before the component that ends at k) */
        while (p > 0 && !longshot_redact_sep(s[p - 1])) p--;
        if (p == 0) return 0;
        k = p - 1;
    }
}
/* (where the name an audio line gives ends: audio: output on <name> (N devices), and audio in: <name> open (48000 Hz),
   <name> is back, <name>: why, tried again from time to time. at: the name's first byte; output: the output line's shape.
   1 with *end set, 0: no name here) */
static inline int longshot_redact_device_end(const char *s, size_t n, size_t at, int output, size_t *end) {
    if (output) {
        for (size_t q = at; q + 2 < n; q++) {
            if (s[q] != ' ' || s[q + 1] != '(') continue;
            size_t d = q + 2;
            while (d < n && s[d] >= '0' && s[d] <= '9') d++;
            if (d > q + 2 && d + 7 <= n && !memcmp(s + d, " device", 7)) return *end = q, 1;
        }
        return 0;
    }
    static const char open[] = " open (", back[] = " is back", again[] = ", tried again from time to time";
    for (size_t q = at; q + sizeof open - 1 <= n; q++)
        if (!memcmp(s + q, open, sizeof open - 1)) return *end = q, 1;
    for (size_t q = at; q + sizeof back - 1 <= n; q++)
        if (!memcmp(s + q, back, sizeof back - 1)) {
            size_t e = q + sizeof back - 1;
            while (e < n && (s[e] == '\n' || s[e] == '\r')) e++;
            if (e >= n) return *end = q, 1;
        }
    for (size_t q = at; q + sizeof again - 1 <= n; q++)
        if (!memcmp(s + q, again, sizeof again - 1)) {
            for (size_t c = at; c + 1 < q; c++)
                if (s[c] == ':' && s[c + 1] == ' ') return *end = c, 1;
            return 0;
        }
    return 0;
}
/* (the head of an audio line a device's name follows: at: the line's start; *head its length, *end the name's end) */
static inline int longshot_redact_audio(const char *s, size_t n, size_t at, size_t *head, size_t *end) {
    static const char outs[] = "audio: output on ", ins[] = "audio in: ";
    for (int k = 0; k < 2; k++) {
        const char *lit = k ? ins : outs;
        const size_t h = k ? sizeof ins - 1 : sizeof outs - 1;
        if (at + h > n || memcmp(s + at, lit, h)) continue;
        if (!longshot_redact_device_end(s, n, at + h, !k, end)) return 0;
        *head = h;
        return 1;
    }
    return 0;
}
/* (the byte after a label's word keeps that word part of the path: a separator, the line's end, or punctuation only a path
   would meet there (a space before such punctuation too: "My Disk (read-only)"); a space before a separator is prose and
   keeps its word out ("SD and /x")) */
static inline int longshot_redact_label_close(const char *s, size_t n, size_t at) {
    if (at >= n || longshot_redact_sep(s[at]) || s[at] == '\n' || s[at] == '\r') return 1;
    if (s[at] == '(' || s[at] == ')' || s[at] == ':' || s[at] == ',' || s[at] == ';' || s[at] == '.' || s[at] == ']' ||
        s[at] == '}' || s[at] == '=')
        return 1;
    if (s[at] != ' ' || at + 1 >= n) return 0;
    const char c = s[at + 1];
    return c == '(' || c == ')' || c == ':' || c == ',' || c == ';' || c == '.' || c == ']' || c == '}' || c == '=';
}
/* (i: the first byte of a mount point's label. Where the label ends: a name character (an apostrophe too) and, between
   words, a space that joins only when the word after it is part of the path (longshot_redact_label_close: it ends at a
   separator, the line's end or punctuation, /mnt/John Smith/games or /mnt/My Disk (read-only)), so prose after a label
   (", /var/home/…", " and /x") is left as it is) */
static inline size_t longshot_redact_label_end(const char *s, size_t n, size_t i) {
    size_t at = i;
    while (at < n && !longshot_redact_sep(s[at])) {
        if (longshot_redact_name_char(s[at]) || s[at] == '\'') {
            at++;
            continue;
        }
        if (s[at] == ' ' && at + 1 < n && (longshot_redact_name_char(s[at + 1]) || s[at + 1] == '\'')) {
            size_t q = at + 1;
            while (q < n && (longshot_redact_name_char(s[q]) || s[q] == '\'')) q++;
            if (longshot_redact_label_close(s, n, q)) {
                at = q;
                continue;
            }
        }
        break;
    }
    return at;
}
/* line (n bytes) into out (cap bytes, NUL-terminated, cut to fit) with what the top of this file leaves out. The length
   written. home and user may be NULL or empty (then nothing of theirs is taken out). out needs at most n * 7 + 1 bytes: a
   home of 2 bytes becomes %USERPROFILE%'s 13, a name of 1 byte <user>'s 6 */
static inline size_t longshot_redact_line(char *out, size_t cap, const char *line, size_t n, const char *home, const char *user,
                                          int windows) {
    size_t hn = home ? strlen(home) : 0, un = user ? strlen(user) : 0, o = 0;
    while (hn > 1 && longshot_redact_sep(home[hn - 1])) hn--;
    const int with_home = hn > 1;
    if (!cap) return 0;
#define LONGSHOT_REDACT_OUT(s, k) do { for (size_t j_ = 0; j_ < (k) && o + 1 < cap; j_++) out[o++] = (s)[j_]; } while (0)
    for (size_t i = 0; i < n;) {
        /* (the home folder as a whole: not inside a longer name, not the end of another path) */
        if (with_home && (i == 0 || (!longshot_redact_name_char(line[i - 1]) && !longshot_redact_sep(line[i - 1]))) &&
            longshot_redact_matches_at(line, n, i, home, hn, windows) && (i + hn >= n || !longshot_redact_name_char(line[i + hn]))) {
            const char *w = windows ? "%USERPROFILE%" : "~";
            LONGSHOT_REDACT_OUT(w, strlen(w));
            i += hn;
            continue;
        }
        /* (a mount point's label, before the user's name: /mnt/<label> is a label even when it is spelt as the user; a label
           may hold spaces, so it runs to its end (longshot_redact_label_end)) */
        if (!longshot_redact_sep(line[i]) && longshot_redact_mount_label(line, i)) {
            const size_t le = longshot_redact_label_end(line, n, i);
            if (le > i) {   /* (le == i: punctuation where a label would start, as <disk> already is: copied below) */
                LONGSHOT_REDACT_OUT("<disk>", 6);
                i = le;
                continue;
            }
        }
        /* (the user's name as a folder of any path) */
        if (un && i > 0 && longshot_redact_sep(line[i - 1]) && longshot_redact_matches_at(line, n, i, user, un, windows) &&
            (i + un >= n || !longshot_redact_name_char(line[i + un]))) {
            LONGSHOT_REDACT_OUT("<user>", 6);
            i += un;
            continue;
        }
        /* (the host of a UNC path: \\HOST\share, \\?\UNC\HOST\share (Windows's long-path form, host/nn_fs.c) and
           //HOST/share; \\?\ alone is Windows's long-path prefix and names no host) */
        if ((line[i] == '\\' || line[i] == '/') && longshot_redact_token_start(line, n, i)) {
            size_t pn = 0;   /* (the prefix the host follows: its own text, copied as it is) */
            if (i + 2 < n && line[i] == '\\' && line[i + 1] == '\\') {
                if (line[i + 2] == '?' && i + 8 <= n && longshot_redact_matches_at(line, n, i + 4, "UNC\\", 4, 1)) pn = 8;
                else if (line[i + 2] != '.' && longshot_redact_name_char(line[i + 2])) pn = 2;
            } else if (i + 2 < n && line[i] == '/' && line[i + 1] == '/' && line[i + 2] != '.' &&
                       longshot_redact_name_char(line[i + 2])) {
                pn = 2;
            }
            if (pn) {
                LONGSHOT_REDACT_OUT(line + i, pn);
                LONGSHOT_REDACT_OUT("<host>", 6);
                i += pn;
                while (i < n && !longshot_redact_sep(line[i])) i++;
                continue;
            }
        }
        /* (the name a player gave their controller: hid: controller "<name>" ...) */
        if (line[i] == 'c' && i + 12 <= n && !memcmp(line + i, "controller \"", 12)) {
            size_t e = i + 12;
            while (e < n && line[e] != '"') e++;
            if (e < n) {   /* (the quoted name ends on this line) */
                LONGSHOT_REDACT_OUT("controller \"<device>\"", 21);
                i = e + 1;
                continue;
            }
        }
        /* (the name of a sound device: audio: output on <name> (3 devices), audio in: <name> open (48000 Hz)) */
        size_t ah = 0, ae = 0;
        if (line[i] == 'a' && longshot_redact_audio(line, n, i, &ah, &ae)) {
            LONGSHOT_REDACT_OUT(line + i, ah);
            LONGSHOT_REDACT_OUT("<device>", 8);
            i = ae;
            continue;
        }
        LONGSHOT_REDACT_OUT(line + i, 1);
        i++;
    }
#undef LONGSHOT_REDACT_OUT
    out[o] = 0;
    return o;
}

#endif
