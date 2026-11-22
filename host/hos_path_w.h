/* (longshot) A host path for Windows' W calls, by one rule for every file Longshot opens itself: host/nn_fs.c's opens of the
   game's files, host/zs.c's reads of .zs files, content.read's look at a map's files (host/modapi/content_read.c). Windows
   takes a path past 260 characters only under the extended-length prefix \\?\ (the executable's manifest has no
   longPathAware), and under it a / is no separator and a doubled separator an invalid name. So a long path (HOS_PATH_W_LONG
   characters or more: some room before 260 for what a caller adds) that is absolute is given \\?\, or \\?\UNC\ for a share
   (\\server\share or //server/share), with each / made \ and each run of separators made one; a long relative path is made
   absolute first (hos_path_w); a short path, a device path (\\.\) and one already extended are as they are.

   hos_path_w_rule is the rule alone, over a path already in UTF-16 (tests/test_host_path_w.py runs it on Linux through the
   callers' code, with stand-ins for the W calls). hos_path_w converts a UTF-8 path and applies it: Windows only, included
   after <windows.h>. Header only. */
#ifndef HOS_PATH_W_H
#define HOS_PATH_W_H

#include <stddef.h>
#include <stdlib.h>
#include <wchar.h>

#define HOS_PATH_W_LONG 240

static inline int hos_path_w_sep(wchar_t c) { return c == L'\\' || c == L'/'; }

/* 1 when in is absolute: a drive's (C:\ or C:/), a share's (\\server, //server) or an extended or device path */
static inline int hos_path_w_absolute(const wchar_t *in) {
    return (in[0] && in[1] == L':' && hos_path_w_sep(in[2])) || (hos_path_w_sep(in[0]) && hos_path_w_sep(in[1]));
}

/* in by the rule into out (cap characters, its NUL among them): its length, or (size_t)-1 when it does not fit */
static inline size_t hos_path_w_rule(const wchar_t *in, wchar_t *out, size_t cap) {
    const int special = in[0] == L'\\' && in[1] == L'\\' && (in[2] == L'?' || in[2] == L'.') && in[3] == L'\\';
    const int unc = !special && hos_path_w_sep(in[0]) && hos_path_w_sep(in[1]) && in[2] && !hos_path_w_sep(in[2]);
    const int drive = in[0] && in[1] == L':' && hos_path_w_sep(in[2]);
    const int ext = !special && (drive || unc) && wcslen(in) >= HOS_PATH_W_LONG;
    const wchar_t *head = !ext ? L"" : unc ? L"\\\\?\\UNC" : L"\\\\?\\";
    const wchar_t *q = in + (ext && unc ? 1 : 0);   /* (\\server\share -> \\?\UNC\server\share) */
    size_t at = 0;
    for (; *head; head++) {
        if (at + 1 >= cap) return (size_t)-1;
        out[at++] = *head;
    }
    const size_t start = at;
    for (; *q; q++) {
        wchar_t c = *q;
        if (ext && hos_path_w_sep(c)) {
            c = L'\\';
            if (at > start && out[at - 1] == L'\\') continue;
        }
        if (at + 1 >= cap) return (size_t)-1;
        out[at++] = c;
    }
    out[at] = 0;
    return at;
}

#ifdef _WIN32
/* A UTF-8 path by the rule, malloc'd (a long relative one made absolute first); NULL when it is not UTF-8 or out of memory */
static inline wchar_t *hos_path_w(const char *utf8) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    wchar_t *w = n > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)n) : NULL;
    if (!w || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, w, n)) {
        free(w);
        return NULL;
    }
    if ((size_t)n - 1 >= HOS_PATH_W_LONG && !hos_path_w_absolute(w)) {   /* (\\?\ takes only an absolute path) */
        const DWORD k = GetFullPathNameW(w, 0, NULL, NULL);
        wchar_t *a = k ? (wchar_t *)malloc(sizeof *a * (size_t)k) : NULL;
        if (a && GetFullPathNameW(w, k, a, NULL) < k) free(w), w = a;
        else free(a);
    }
    const size_t cap = wcslen(w) + 8;
    wchar_t *out = (wchar_t *)malloc(sizeof *out * cap);
    if (out && hos_path_w_rule(w, out, cap) == (size_t)-1) free(out), out = NULL;
    free(w);
    return out;
}
#endif

#endif
