// What a line of the logs leaves out, one implementation for the host (C) and the renderer (C++): the home folder, as a whole,
// written ~ (%USERPROFILE% on Windows); the user's name as a folder of any path <user> (/run/media/<user>, D:\Users\<user>,
// /var/home/<user>); the label of a mount point <disk> (/mnt/<label>, /run/media/<user>/<label>, /media/<user>/<label>, which
// is a disk's name and often a person's); the host of a UNC path <host> (\\NAS-NAME\share); and the name a player gave their
// controller <device> (hid: controller "Janes DualSense"). The rest of the line, the rest of each path too, stays as it is:
// the drive, the folders around a mount point, the guid and mapping of a controller. Used by the game's log as it writes it
// (host/log_redact.c), the crash window (host/hos_crash_dialog.h hos_crash_redact_line) and the Insert menu's Bug report
// (gpu/vk/vk_bug_report.cpp redact). A line redacted again comes out the same: ~, %USERPROFILE%, <user>, <disk>, <host> and
// <device> are never a home folder, a name, a label, a host or a device to take out.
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
/* (i starts a token: the text before it is nothing, or a space or punctuation a path follows in a line) */
static inline int longshot_redact_token_start(const char *s, size_t i) {
    if (i == 0) return 1;
    const char c = s[i - 1];
    return c == ' ' || c == '\t' || c == '"' || c == '\'' || c == '(' || c == '[' || c == '{' || c == '=' || c == ',' ||
           c == ';';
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
        /* (a mount point's label, before the user's name: /mnt/<label> is a label even when it is spelt as the user) */
        if (longshot_redact_name_char(line[i]) && longshot_redact_mount_label(line, i)) {
            LONGSHOT_REDACT_OUT("<disk>", 6);
            while (i < n && longshot_redact_name_char(line[i])) i++;
            continue;
        }
        /* (the user's name as a folder of any path) */
        if (un && i > 0 && longshot_redact_sep(line[i - 1]) && longshot_redact_matches_at(line, n, i, user, un, windows) &&
            (i + un >= n || !longshot_redact_name_char(line[i + un]))) {
            LONGSHOT_REDACT_OUT("<user>", 6);
            i += un;
            continue;
        }
        /* (the host of a UNC path; \\?\ is Windows' long-path prefix, which names no host) */
        if (line[i] == '\\' && i + 2 < n && line[i + 1] == '\\' && line[i + 2] != '.' &&
            longshot_redact_name_char(line[i + 2]) && longshot_redact_token_start(line, i)) {
            LONGSHOT_REDACT_OUT("\\\\<host>", 8);
            i += 2;
            while (i < n && !longshot_redact_sep(line[i])) i++;
            continue;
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
        LONGSHOT_REDACT_OUT(line + i, 1);
        i++;
    }
#undef LONGSHOT_REDACT_OUT
    out[o] = 0;
    return o;
}

#endif
