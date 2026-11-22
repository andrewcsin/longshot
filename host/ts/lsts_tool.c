/* lsts_tool: the game's TypeScript compiler (longshot_ts.h) on the command line, linked with the same liblongshot_ts.a
   the game links. nx2/mod_ts.py builds it and runs it: a player's build fills the game's cache of compiled modules for
   the installed mods with it (modcache/js/), and tests/test_modapi_ts.py compares what it makes with the fake game's
   oxc-transform. Nothing of the game is in it.

     lsts_tool version                  the compiler's version line (lsts_version)
     lsts_tool compile <root> <rel>...  each file <root>/<rel> compiled as the game compiles it (named <rel>, TSX when it
                                        ends in .tsx), written to stdout one after another as
                                          "ok <rel>\t<code bytes> <map bytes>\n" <code> <map>
                                          "error <rel>\t<message bytes> 0\n" <message>
   Exit status: 0 when every file compiled, 1 when one did not, 2 for a wrong command line or a file not read.
   Paths are UTF-8 (the W functions on Windows). */
#include "longshot_ts.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

#define FILE_MAX (16u << 20)

static FILE *open_utf8(const char *path) {
#ifdef _WIN32
    wchar_t w[4096];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, 4096)) return NULL;
    return _wfopen(w, L"rb");
#else
    return fopen(path, "rb");
#endif
}

static char *read_all(const char *path, size_t *n) {
    FILE *f = open_utf8(path);
    if (!f) return NULL;
    size_t cap = 1 << 16, len = 0;
    char *buf = (char *)malloc(cap);
    for (size_t r; buf && (r = fread(buf + len, 1, cap - len, f)) > 0;) {
        len += r;
        if (len > FILE_MAX) {
            free(buf);
            buf = NULL;
            break;
        }
        if (len == cap) {
            char *more = (char *)realloc(buf, cap *= 2);
            if (!more) free(buf);
            buf = more;
        }
    }
    fclose(f);
    *n = len;
    return buf;
}

static int ends_with(const char *s, const char *tail) {
    const size_t a = strlen(s), b = strlen(tail);
    return a >= b && !strcmp(s + a - b, tail);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc == 2 && !strcmp(argv[1], "version")) {
        printf("%s\n", lsts_version());
        return 0;
    }
    if (argc < 3 || strcmp(argv[1], "compile")) {
        fprintf(stderr, "usage: lsts_tool version | lsts_tool compile <root> <rel>...\n");
        return 2;
    }
    int status = 0;
    for (int i = 3; i < argc; i++) {
        const char *rel = argv[i];
        char path[4096];
        if ((size_t)snprintf(path, sizeof path, "%s/%s", argv[2], rel) >= sizeof path) {
            fprintf(stderr, "lsts_tool: %s: the path is too long\n", rel);
            return 2;
        }
        size_t n = 0;
        char *src = read_all(path, &n);
        if (!src) {
            fprintf(stderr, "lsts_tool: %s: not read\n", path);
            return 2;
        }
        char *out = NULL, *map = NULL, *err = NULL;
        size_t out_len = 0, map_len = 0;
        if (lsts_transform(src, n, rel, ends_with(rel, ".tsx"), &out, &out_len, &map, &map_len, &err)) {
            printf("ok %s\t%zu %zu\n", rel, out_len, map_len);
            fwrite(out, 1, out_len, stdout);
            fwrite(map, 1, map_len, stdout);
        } else {
            const size_t el = err ? strlen(err) : 0;
            printf("error %s\t%zu 0\n", rel, el);
            fwrite(err ? err : "", 1, el, stdout);
            status = 1;
        }
        lsts_free(out), lsts_free(map), lsts_free(err);
        free(src);
    }
    fflush(stdout);
    return status;
}
