/* (longshot) The system calls under `longshot mod`'s JavaScript (host/modtool/modtool.h): the module "longshot:native",
   which shim.js alone imports and makes into node:fs, node:os, node:zlib, node:crypto, node:child_process and process;
   and "longshot:host", the game's own parts. Paths and text are UTF-8 (the W functions on Windows). Plain C over the
   system, QuickJS-ng, miniz (deflate), zstd's decoder and the game's SHA-256 (host/mod_archive.c), TypeScript compiler
   (host/ts, when the build links it: LONGSHOT_TS) and manifest reader (host/mod_manifest.c). longshot:host also links a
   mod's modules without running them (link: `longshot mod check`'s link check, mod-tools' lib/link.js) and runs a script
   in a realm of its own (evalScript).

   Each function throws an Error with .code (ENOENT, EEXIST, ENOTDIR, EACCES, EIO, as Node names them) and .path when the
   system says no, so the tools' `catch (e) { if (e.code === "ENOENT") ... }` works as in Node. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "modtool.h"
#include "mod_archive.h"    /* (mod_sha256) */
#include "mod_manifest.h"
#ifdef LONGSHOT_TS
#include "ts/longshot_ts.h"
#endif
#include "miniz.h"
#include "zstd.h"   /* (third_party/zstd's decoder, which the game links: zlib.zstdDecompressSync) */

#ifdef _WIN32
#define _CRT_RAND_S   /* (rand_s: the system's random numbers) */
#endif
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <process.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

const char *hos_version(void);   /* (host/version.c) */

#ifndef ECONNREFUSED
#define ECONNREFUSED 111
#endif

#ifndef countof
#define countof(a) (sizeof(a) / sizeof *(a))
#endif

/* ---- errors, as Node's ---- */

static const char *code_of(int e) {
    switch (e) {
    case ENOENT: return "ENOENT";
    case EEXIST: return "EEXIST";
    case ENOTDIR: return "ENOTDIR";
    case EISDIR: return "EISDIR";
    case EACCES: return "EACCES";
    case EPERM: return "EPERM";
    case ENOTEMPTY: return "ENOTEMPTY";
    case EINVAL: return "EINVAL";
    case ECONNREFUSED: return "ECONNREFUSED";
    default: return "EIO";
    }
}
static JSValue throw_sys(JSContext *cx, int e, const char *what, const char *path) {
    JSValue err = JS_NewError(cx);
    char msg[1200];
    snprintf(msg, sizeof msg, "%s: %s, %s '%s'", code_of(e), strerror(e), what, path ? path : "");
    JS_SetPropertyStr(cx, err, "message", JS_NewString(cx, msg));
    JS_SetPropertyStr(cx, err, "code", JS_NewString(cx, code_of(e)));
    JS_SetPropertyStr(cx, err, "errno", JS_NewInt32(cx, -e));
    JS_SetPropertyStr(cx, err, "syscall", JS_NewString(cx, what));
    if (path) JS_SetPropertyStr(cx, err, "path", JS_NewString(cx, path));
    return JS_Throw(cx, err);
}

#ifdef _WIN32
static int win_errno(DWORD e) {
    switch (e) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: return ENOENT;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return EEXIST;
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: return EACCES;
    case ERROR_DIR_NOT_EMPTY: return ENOTEMPTY;
    case ERROR_DIRECTORY: return ENOTDIR;
    default: return EIO;
    }
}
/* UTF-8 to UTF-16 (malloc'd) and back */
static wchar_t *wide(const char *s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)n) : NULL;
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
static char *narrow(const wchar_t *w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = n > 0 ? (char *)malloc((size_t)n) : NULL;
    if (s) WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}
#endif

/* ---- arguments ---- */

typedef struct {
    const char *s;
    size_t n;
} Str;
/* a string argument (to JS_FreeCString), or NULL with a TypeError thrown */
static const char *str_arg(JSContext *cx, JSValueConst v, const char *what, size_t *len) {
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(cx, "%s: a string", what);
        return NULL;
    }
    return JS_ToCStringLen(cx, len, v);
}
/* bytes of an ArrayBuffer, a typed array (a Buffer) or a string (UTF-8): *tofree is set when a string was taken */
static const uint8_t *bytes_arg(JSContext *cx, JSValueConst v, size_t *n, const char **tofree) {
    *tofree = NULL;
    if (JS_IsString(v)) {
        const char *s = JS_ToCStringLen(cx, n, v);
        *tofree = s;
        return (const uint8_t *)s;
    }
    size_t size = 0;
    uint8_t *p = JS_GetArrayBuffer(cx, &size, v);
    if (p) {
        *n = size;
        return p;
    }
    JS_FreeValue(cx, JS_GetException(cx));
    size_t off = 0, len = 0, per = 0;
    JSValue ab = JS_GetTypedArrayBuffer(cx, v, &off, &len, &per);
    if (JS_IsException(ab)) return NULL;
    p = JS_GetArrayBuffer(cx, &size, ab);
    JS_FreeValue(cx, ab);
    if (!p) return NULL;
    *n = len;
    return p + off;
}

/* ---- the file system ---- */

static JSValue f_read_file(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    const char *path = str_arg(cx, argv[0], "readFile", NULL);
    if (!path) return JS_EXCEPTION;
#ifdef _WIN32
    wchar_t *w = wide(path);
    FILE *f = w ? _wfopen(w, L"rb") : NULL;
    free(w);
#else
    FILE *f = fopen(path, "rb");
#endif
    if (!f) {
        const int e = errno;
        JSValue r = throw_sys(cx, e, "open", path);
        JS_FreeCString(cx, path);
        return r;
    }
    size_t cap = 1 << 16, n = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    for (size_t got; buf && (got = fread(buf + n, 1, cap - n, f)) > 0;) {
        n += got;
        if (n == cap) {
            uint8_t *g = (uint8_t *)realloc(buf, cap * 2);
            if (!g) free(buf), buf = NULL;
            else buf = g, cap *= 2;
        }
    }
    const int bad = ferror(f);
    fclose(f);
    if (!buf || bad) {
        free(buf);
        JSValue r = throw_sys(cx, bad ? EISDIR : EIO, "read", path);
        JS_FreeCString(cx, path);
        return r;
    }
    JS_FreeCString(cx, path);
    JSValue out = JS_NewArrayBufferCopy(cx, buf, n);
    free(buf);
    return out;
}

static JSValue f_write_file(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    const char *path = str_arg(cx, argv[0], "writeFile", NULL);
    if (!path) return JS_EXCEPTION;
    size_t n = 0;
    const char *tofree = NULL;
    const uint8_t *p = bytes_arg(cx, argv[1], &n, &tofree);
    const int append = argc > 2 && JS_ToBool(cx, argv[2]);
    if (!p) {
        JS_FreeCString(cx, path);
        return JS_ThrowTypeError(cx, "writeFile: data is a string, a Buffer or an ArrayBuffer");
    }
#ifdef _WIN32
    wchar_t *w = wide(path);
    FILE *f = w ? _wfopen(w, append ? L"ab" : L"wb") : NULL;
    free(w);
#else
    FILE *f = fopen(path, append ? "ab" : "wb");
#endif
    int e = f ? 0 : errno;
    if (f && fwrite(p, 1, n, f) != n) e = EIO;
    if (f && fclose(f) && !e) e = EIO;
    if (tofree) JS_FreeCString(cx, tofree);
    JSValue r = e ? throw_sys(cx, e, "open", path) : JS_UNDEFINED;
    JS_FreeCString(cx, path);
    return r;
}

/* {type: "file" | "dir" | "link" | "other", size, mtimeMs, mode}, or null when there is nothing at path */
static JSValue f_stat(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    const char *path = str_arg(cx, argv[0], "stat", NULL);
    if (!path) return JS_EXCEPTION;
    const int follow = argc < 2 || JS_ToBool(cx, argv[1]);
    const char *type = "other";
    double size = 0, mtime = 0;
    int mode = 0;
#ifdef _WIN32
    wchar_t *w = wide(path);
    WIN32_FILE_ATTRIBUTE_DATA a;
    const int ok = w && GetFileAttributesExW(w, GetFileExInfoStandard, &a);
    free(w);
    JS_FreeCString(cx, path);
    if (!ok) return JS_NULL;
    if ((a.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && !follow) type = "link";
    else type = a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? "dir" : "file";
    size = (double)(((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow);
    const uint64_t t = ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    mtime = (double)(t / 10000) - 11644473600000.0;
    mode = a.dwFileAttributes & FILE_ATTRIBUTE_READONLY ? 0444 : 0666;
#else
    struct stat st;
    const int r = follow ? stat(path, &st) : lstat(path, &st);
    JS_FreeCString(cx, path);
    if (r) return JS_NULL;
    type = S_ISREG(st.st_mode) ? "file" : S_ISDIR(st.st_mode) ? "dir" : S_ISLNK(st.st_mode) ? "link" : "other";
    size = (double)st.st_size;
    mtime = (double)st.st_mtim.tv_sec * 1000.0 + (double)st.st_mtim.tv_nsec / 1e6;
    mode = (int)st.st_mode;
#endif
    JSValue o = JS_NewObject(cx);
    JS_SetPropertyStr(cx, o, "type", JS_NewString(cx, type));
    JS_SetPropertyStr(cx, o, "size", JS_NewFloat64(cx, size));
    JS_SetPropertyStr(cx, o, "mtimeMs", JS_NewFloat64(cx, mtime));
    JS_SetPropertyStr(cx, o, "mode", JS_NewInt32(cx, mode));
    return o;
}

static JSValue f_readdir(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    const char *path = str_arg(cx, argv[0], "readdir", NULL);
    if (!path) return JS_EXCEPTION;
    JSValue list = JS_NewArray(cx);
    uint32_t k = 0;
#ifdef _WIN32
    char pattern[2200];
    snprintf(pattern, sizeof pattern, "%s\\*", path);
    wchar_t *w = wide(pattern);
    WIN32_FIND_DATAW fd;
    HANDLE h = w ? FindFirstFileW(w, &fd) : INVALID_HANDLE_VALUE;
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        JS_FreeValue(cx, list);
        JSValue r = throw_sys(cx, win_errno(GetLastError()), "scandir", path);
        JS_FreeCString(cx, path);
        return r;
    }
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char *name = narrow(fd.cFileName);
        if (name) JS_SetPropertyUint32(cx, list, k++, JS_NewString(cx, name));
        free(name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(path);
    if (!d) {
        JS_FreeValue(cx, list);
        JSValue r = throw_sys(cx, errno, "scandir", path);
        JS_FreeCString(cx, path);
        return r;
    }
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        JS_SetPropertyUint32(cx, list, k++, JS_NewString(cx, e->d_name));
    }
    closedir(d);
#endif
    JS_FreeCString(cx, path);
    return list;
}

/* the one-path operations: mkdir, rmdir, unlink, chdir */
static JSValue f_path_op(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic) {
    (void)this_val, (void)argc;
    static const char *const names[] = {"mkdir", "rmdir", "unlink", "chdir"};
    const char *path = str_arg(cx, argv[0], names[magic], NULL);
    if (!path) return JS_EXCEPTION;
    int e = 0;
#ifdef _WIN32
    wchar_t *w = wide(path);
    const BOOL ok = !w ? FALSE : magic == 0 ? CreateDirectoryW(w, NULL) : magic == 1 ? RemoveDirectoryW(w)
                         : magic == 2 ? DeleteFileW(w) : SetCurrentDirectoryW(w);
    if (!ok) e = win_errno(GetLastError());
    free(w);
#else
    const int r = magic == 0 ? mkdir(path, 0777) : magic == 1 ? rmdir(path) : magic == 2 ? unlink(path) : chdir(path);
    if (r) e = errno;
#endif
    JSValue out = e ? throw_sys(cx, e, names[magic], path) : JS_UNDEFINED;
    JS_FreeCString(cx, path);
    return out;
}

/* the two-path operations: rename, copyFile */
static JSValue f_two_op(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic) {
    (void)this_val, (void)argc;
    const char *what = magic ? "copyfile" : "rename";
    const char *a = str_arg(cx, argv[0], what, NULL);
    if (!a) return JS_EXCEPTION;
    const char *b = str_arg(cx, argv[1], what, NULL);
    if (!b) {
        JS_FreeCString(cx, a);
        return JS_EXCEPTION;
    }
    int e = 0;
#ifdef _WIN32
    wchar_t *wa = wide(a), *wb = wide(b);
    const BOOL ok = wa && wb && (magic ? CopyFileW(wa, wb, FALSE) : MoveFileExW(wa, wb, MOVEFILE_REPLACE_EXISTING));
    if (!ok) e = win_errno(GetLastError());
    free(wa), free(wb);
#else
    if (!magic) {
        if (rename(a, b)) e = errno;
    } else {
        FILE *in = fopen(a, "rb"), *out = in ? fopen(b, "wb") : NULL;
        if (!in || !out) e = errno;
        char buf[65536];
        for (size_t n; !e && (n = fread(buf, 1, sizeof buf, in)) > 0;)
            if (fwrite(buf, 1, n, out) != n) e = EIO;
        if (in && ferror(in)) e = EIO;
        if (out && fclose(out) && !e) e = EIO;
        if (in) fclose(in);
        struct stat st;
        if (!e && !stat(a, &st)) chmod(b, st.st_mode & 07777);
    }
#endif
    JSValue r = e ? throw_sys(cx, e, what, a) : JS_UNDEFINED;
    JS_FreeCString(cx, a), JS_FreeCString(cx, b);
    return r;
}

static JSValue f_realpath(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    const char *path = str_arg(cx, argv[0], "realpath", NULL);
    if (!path) return JS_EXCEPTION;
#ifdef _WIN32
    wchar_t *w = wide(path), full[4096];
    const DWORD n = w ? GetFullPathNameW(w, countof(full), full, NULL) : 0;
    free(w);
    const DWORD attrs = n && n < countof(full) ? GetFileAttributesW(full) : INVALID_FILE_ATTRIBUTES;
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        JSValue r = throw_sys(cx, ENOENT, "realpath", path);
        JS_FreeCString(cx, path);
        return r;
    }
    char *s = narrow(full);
    JSValue out = JS_NewString(cx, s ? s : "");
    free(s);
#else
    char *s = realpath(path, NULL);
    if (!s) {
        JSValue r = throw_sys(cx, errno, "realpath", path);
        JS_FreeCString(cx, path);
        return r;
    }
    JSValue out = JS_NewString(cx, s);
    free(s);
#endif
    JS_FreeCString(cx, path);
    return out;
}

static JSValue f_cwd(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
#ifdef _WIN32
    wchar_t w[4096];
    if (!GetCurrentDirectoryW(countof(w), w)) return JS_NewString(cx, ".");
    char *s = narrow(w);
    JSValue out = JS_NewString(cx, s ? s : ".");
    free(s);
    return out;
#else
    char buf[4096];
    return JS_NewString(cx, getcwd(buf, sizeof buf) ? buf : ".");
#endif
}

/* ---- text ---- */

static JSValue f_utf8_encode(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    size_t n = 0;
    const char *s = JS_ToCStringLen(cx, &n, argv[0]);
    if (!s) return JS_EXCEPTION;
    JSValue out = JS_NewArrayBufferCopy(cx, (const uint8_t *)s, n);
    JS_FreeCString(cx, s);
    return out;
}

/* bytes as text: UTF-8, a broken sequence read as U+FFFD (as Node's toString does) */
static JSValue f_utf8_decode(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    size_t n = 0;
    const char *tofree = NULL;
    const uint8_t *p = bytes_arg(cx, argv[0], &n, &tofree);
    if (!p) return JS_ThrowTypeError(cx, "utf8Decode: bytes");
    char *out = (char *)malloc(n * 3 + 1);
    size_t k = 0;
    /* (WHATWG's decoder, as Node's: a lead byte and the continuations its bounds take, or one U+FFFD for the longest
       start of a sequence that breaks, the byte that broke it read again) */
    for (size_t i = 0; out && i < n;) {
        const uint8_t c = p[i];
        int need = 0;
        uint8_t lo = 0x80, hi = 0xBF;
        if (c < 0x80) {
            out[k++] = (char)c, i++;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF) need = 1;
        else if (c >= 0xE0 && c <= 0xEF) need = 2, lo = c == 0xE0 ? 0xA0 : 0x80, hi = c == 0xED ? 0x9F : 0xBF;
        else if (c >= 0xF0 && c <= 0xF4) need = 3, lo = c == 0xF0 ? 0x90 : 0x80, hi = c == 0xF4 ? 0x8F : 0xBF;
        size_t j = i + 1;
        int got = 0;
        while (need && got < need && j < n && p[j] >= lo && p[j] <= hi) j++, got++, lo = 0x80, hi = 0xBF;
        if (need && got == need) {
            memcpy(out + k, p + i, j - i);
            k += j - i;
        } else {
            memcpy(out + k, "\xEF\xBF\xBD", 3);
            k += 3;
        }
        i = j;
    }
    JSValue r = out ? JS_NewStringLen(cx, out, k) : JS_ThrowOutOfMemory(cx);
    free(out);
    if (tofree) JS_FreeCString(cx, tofree);
    return r;
}

/* ---- deflate (miniz), CRC-32, SHA-256, random bytes ---- */

static JSValue f_deflate(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic) {
    (void)this_val;
    size_t n = 0;
    const char *tofree = NULL;
    const uint8_t *p = bytes_arg(cx, argv[0], &n, &tofree);
    if (!p) return JS_ThrowTypeError(cx, "zlib: bytes");
    size_t out_len = 0;
    void *out;
    if (magic) {   /* (inflate: raw, or with zlib's header) */
        int zlib = argc > 1 && JS_ToBool(cx, argv[1]);
        out = tinfl_decompress_mem_to_heap(p, n, &out_len, zlib ? TINFL_FLAG_PARSE_ZLIB_HEADER : 0);
        /* (a whole stream that holds nothing: the heap call gives NULL for it, as for a broken one) */
        char none;
        if (!out && n && tinfl_decompress_mem_to_mem(&none, 1, p, n, zlib ? TINFL_FLAG_PARSE_ZLIB_HEADER : 0) == 0)
            out = malloc(1), out_len = 0;
    } else {
        int level = 6;
        if (argc > 1) JS_ToInt32(cx, &level, argv[1]);
        if (level < 0) level = 6;
        if (level > 9) level = 9;
        static const int probes[10] = {0, 1, 6, 32, 16, 32, 128, 256, 512, 768};
        int zlib = argc > 2 && JS_ToBool(cx, argv[2]);
        int flags = probes[level] | (level <= 3 ? TDEFL_GREEDY_PARSING_FLAG : 0) | (zlib ? TDEFL_WRITE_ZLIB_HEADER : 0);
        if (!level) flags |= TDEFL_FORCE_ALL_RAW_BLOCKS;
        out = n ? tdefl_compress_mem_to_heap(p, n, &out_len, flags) : NULL;
        if (!n) {   /* (nothing: one empty last block, as zlib writes it; with zlib's header and Adler-32 of nothing) */
            static const unsigned char raw[2] = {0x03, 0x00}, wrapped[8] = {0x78, 0x9c, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01};
            out_len = zlib ? sizeof wrapped : sizeof raw;
            if ((out = malloc(out_len))) memcpy(out, zlib ? wrapped : raw, out_len);
        }
    }
    if (tofree) JS_FreeCString(cx, tofree);
    if (!out) {
        JSValue err = JS_NewError(cx);
        JS_SetPropertyStr(cx, err, "message", JS_NewString(cx, magic ? "invalid compressed data" : "deflate failed"));
        JS_SetPropertyStr(cx, err, "code", JS_NewString(cx, magic ? "Z_DATA_ERROR" : "Z_MEM_ERROR"));
        return JS_Throw(cx, err);
    }
    JSValue r = JS_NewArrayBufferCopy(cx, (const uint8_t *)out, out_len);
    free(out);   /* (miniz allocates with malloc: MZ_MALLOC) */
    return r;
}

/* zstdDecompress(bytes, dict): the frames' content (one after the other, as zstd's command writes them), with a raw or
   zstd dictionary (bytes, or null); an Error with .code Z_DATA_ERROR when they do not decode */
static JSValue f_zstd(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    size_t n = 0, dn = 0;
    const char *tofree = NULL, *dfree = NULL;
    const uint8_t *p = bytes_arg(cx, argv[0], &n, &tofree);
    if (!p) return JS_ThrowTypeError(cx, "zstd: bytes");
    const uint8_t *d = argc > 1 && !JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1]) ? bytes_arg(cx, argv[1], &dn, &dfree) : NULL;
    ZSTD_DCtx *z = ZSTD_createDCtx();
    size_t cap = n * 4 + 4096, len = 0, err = z ? 0 : 1;
    uint8_t *out = (uint8_t *)malloc(cap);
    if (!out) err = 1;
    if (!err && d && ZSTD_isError(ZSTD_DCtx_loadDictionary(z, d, dn))) err = 1;
    ZSTD_inBuffer in = {p, n, 0};
    while (!err) {
        if (len == cap) {
            uint8_t *g = (uint8_t *)realloc(out, cap *= 2);
            if (!g) {
                err = 1;
                break;
            }
            out = g;
        }
        ZSTD_outBuffer o = {out + len, cap - len, 0};
        const size_t r = ZSTD_decompressStream(z, &o, &in);
        len += o.pos;
        if (ZSTD_isError(r)) err = r;
        else if (in.pos == in.size && (r == 0 || o.pos < o.size)) {
            if (r) err = 1;   /* (all the input taken, a frame not at its end, room left: a frame cut short) */
            break;
        }
    }
    if (tofree) JS_FreeCString(cx, tofree);
    if (dfree) JS_FreeCString(cx, dfree);
    ZSTD_freeDCtx(z);
    if (err) {
        free(out);
        JSValue e = JS_NewError(cx);
        JS_SetPropertyStr(cx, e, "message", JS_NewString(cx, err != 1 && ZSTD_isError(err) ? ZSTD_getErrorName(err)
                                                                                        : "zstd: not a whole zstd frame"));
        JS_SetPropertyStr(cx, e, "code", JS_NewString(cx, "Z_DATA_ERROR"));
        return JS_Throw(cx, e);
    }
    JSValue r = JS_NewArrayBufferCopy(cx, out, len);
    free(out);
    return r;
}

static JSValue f_crc32(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    size_t n = 0;
    const char *tofree = NULL;
    const uint8_t *p = bytes_arg(cx, argv[0], &n, &tofree);
    if (!p) return JS_ThrowTypeError(cx, "crc32: bytes");
    uint32_t start = 0;
    if (argc > 1) JS_ToUint32(cx, &start, argv[1]);
    uint32_t c = ~start;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    if (tofree) JS_FreeCString(cx, tofree);
    return JS_NewUint32(cx, ~c);
}

static JSValue f_sha256(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    size_t n = 0;
    const char *tofree = NULL;
    const uint8_t *p = bytes_arg(cx, argv[0], &n, &tofree);
    if (!p) return JS_ThrowTypeError(cx, "sha256: bytes");
    char hex[65];
    mod_sha256(p, n, hex);
    if (tofree) JS_FreeCString(cx, tofree);
    return JS_NewString(cx, hex);
}

static JSValue f_random_bytes(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    int32_t n = 0;
    if (JS_ToInt32(cx, &n, argv[0]) || n < 0 || n > (1 << 20)) return JS_ThrowRangeError(cx, "randomBytes: 0 to 1 MB");
    uint8_t *b = (uint8_t *)malloc((size_t)n + 1);
    if (!b) return JS_ThrowOutOfMemory(cx);
    int ok = 0;
#ifdef _WIN32
    ok = 1;
    for (int32_t i = 0; ok && i < n; i += 4) {
        unsigned int r = 0;
        ok = rand_s(&r) == 0;
        memcpy(b + i, &r, (size_t)(n - i < 4 ? n - i : 4));
    }
#else
    FILE *f = fopen("/dev/urandom", "rb");
    ok = f && fread(b, 1, (size_t)n, f) == (size_t)n;
    if (f) fclose(f);
#endif
    JSValue r = ok ? JS_NewArrayBufferCopy(cx, b, (size_t)n) : throw_sys(cx, EIO, "randomBytes", NULL);
    free(b);
    return r;
}

/* ---- the process: its output, the environment, exit, the system ---- */

static JSValue f_write(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    int32_t fd = 1;
    JS_ToInt32(cx, &fd, argv[0]);
    size_t n = 0;
    const char *tofree = NULL;
    const uint8_t *p = bytes_arg(cx, argv[1], &n, &tofree);
    if (!p) return JS_ThrowTypeError(cx, "write: a string or bytes");
    FILE *f = fd == 2 ? stderr : stdout;
    fwrite(p, 1, n, f);
    fflush(f);
    if (tofree) JS_FreeCString(cx, tofree);
    return JS_UNDEFINED;
}

static JSValue f_isatty(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    int32_t fd = 1;
    JS_ToInt32(cx, &fd, argv[0]);
#ifdef _WIN32
    return JS_NewBool(cx, _isatty(fd));
#else
    return JS_NewBool(cx, isatty(fd));
#endif
}

/* readLine(fd): a line of the input (fd 0: what the person types at the terminal) without its end, read a byte at a time
   so nothing after it is taken; null at the end of the input. `longshot mod allow`'s question */
static JSValue f_read_line(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    int32_t fd = 0;
    if (argc > 0) JS_ToInt32(cx, &fd, argv[0]);
    char buf[4096];
    size_t n = 0;
    int any = 0;
    for (;;) {
        char c;
#ifdef _WIN32
        const int r = _read(fd, &c, 1);
#else
        const ssize_t r = read(fd, &c, 1);
        if (r < 0 && errno == EINTR) continue;
#endif
        if (r <= 0) break;
        any = 1;
        if (c == '\n') break;
        if (n + 1 < sizeof buf) buf[n++] = c;
    }
    if (!any) return JS_NULL;
    while (n && buf[n - 1] == '\r') n--;
    return JS_NewStringLen(cx, buf, n);
}

static JSValue f_exit(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    int32_t code = 0;
    if (argc > 0) JS_ToInt32(cx, &code, argv[0]);
    fflush(stdout), fflush(stderr);
    exit(code);
    return JS_UNDEFINED;
}

static JSValue f_env(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    JSValue o = JS_NewObject(cx);
#ifdef _WIN32
    wchar_t *block = GetEnvironmentStringsW();
    for (const wchar_t *e = block; e && *e; e += wcslen(e) + 1) {
        char *s = narrow(e);
        const char *eq = s && s[0] ? strchr(s + 1, '=') : NULL;   /* (=C:=C:\x: a drive's folder, its name begins with =) */
        if (eq) {
            char name[512];
            snprintf(name, sizeof name, "%.*s", (int)(eq - s), s);
            JS_SetPropertyStr(cx, o, name, JS_NewString(cx, eq + 1));
        }
        free(s);
    }
    if (block) FreeEnvironmentStringsW(block);
#else
    for (char **e = environ; *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq) continue;
        char name[512];
        snprintf(name, sizeof name, "%.*s", (int)(eq - *e), *e);
        JS_SetPropertyStr(cx, o, name, JS_NewString(cx, eq + 1));
    }
#endif
    return o;
}

static JSValue f_system(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    JSValue o = JS_NewObject(cx);
#ifdef _WIN32
    JS_SetPropertyStr(cx, o, "platform", JS_NewString(cx, "win32"));
    wchar_t w[1024];
    char *s;
    const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", w, countof(w));
    s = n && n < countof(w) ? narrow(w) : NULL;
    JS_SetPropertyStr(cx, o, "homedir", JS_NewString(cx, s ? s : "C:\\"));
    free(s);
    const DWORD t = GetTempPathW(countof(w), w);
    if (t && t < countof(w) && w[t - 1] == L'\\') w[t - 1] = 0;
    s = t ? narrow(w) : NULL;
    JS_SetPropertyStr(cx, o, "tmpdir", JS_NewString(cx, s ? s : "C:\\Windows\\Temp"));
    free(s);
    char host[256] = "";
    DWORD hn = sizeof host;
    GetComputerNameA(host, &hn);
    JS_SetPropertyStr(cx, o, "hostname", JS_NewString(cx, host));
    JS_SetPropertyStr(cx, o, "pid", JS_NewInt32(cx, (int32_t)GetCurrentProcessId()));
#if defined(_M_ARM64) || defined(__aarch64__)
    JS_SetPropertyStr(cx, o, "arch", JS_NewString(cx, "arm64"));
#else
    JS_SetPropertyStr(cx, o, "arch", JS_NewString(cx, "x64"));
#endif
#else
    JS_SetPropertyStr(cx, o, "platform", JS_NewString(cx, "linux"));
    const char *home = getenv("HOME"), *tmp = getenv("TMPDIR");
    JS_SetPropertyStr(cx, o, "homedir", JS_NewString(cx, home && *home ? home : "/"));
    JS_SetPropertyStr(cx, o, "tmpdir", JS_NewString(cx, tmp && *tmp ? tmp : "/tmp"));
    char host[256] = "";
    gethostname(host, sizeof host - 1);
    JS_SetPropertyStr(cx, o, "hostname", JS_NewString(cx, host));
    JS_SetPropertyStr(cx, o, "pid", JS_NewInt32(cx, (int32_t)getpid()));
#if defined(__aarch64__)
    JS_SetPropertyStr(cx, o, "arch", JS_NewString(cx, "arm64"));
#else
    JS_SetPropertyStr(cx, o, "arch", JS_NewString(cx, "x64"));
#endif
#endif
    return o;
}

static JSValue f_sleep(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    int32_t ms = 0;
    JS_ToInt32(cx, &ms, argv[0]);
    if (ms <= 0) return JS_UNDEFINED;
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) && errno == EINTR) {}
#endif
    return JS_UNDEFINED;
}

static JSValue f_pid_alive(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    int32_t pid = 0;
    JS_ToInt32(cx, &pid, argv[0]);
    if (pid <= 0) return JS_FALSE;
#ifdef _WIN32
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    DWORD code = 0;
    const int alive = h && GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    if (h) CloseHandle(h);
    return JS_NewBool(cx, alive);
#else
    return JS_NewBool(cx, kill(pid, 0) == 0 || errno == EPERM);
#endif
}

/* ---- processes: spawnSync (its output taken, or the terminal's) and a detached start ---- */

/* argv[i]: file, args (an array), cwd (or undefined), env (an object, or undefined: this one's) */
typedef struct {
    char *file, *cwd;
    char **args;   /* NULL-ended, args[0] the file */
    int nargs;
    char **env;    /* "NAME=value", NULL-ended; NULL: this process's */
} Cmd;
static void cmd_free(Cmd *c) {
    for (int i = 0; c->args && c->args[i]; i++) free(c->args[i]);
    for (int i = 0; c->env && c->env[i]; i++) free(c->env[i]);
    free(c->args), free(c->env), free(c->file), free(c->cwd);
}
static char *dup_js(JSContext *cx, JSValueConst v) {
    const char *s = JS_ToCString(cx, v);
    char *d = s ? strdup(s) : NULL;
    if (s) JS_FreeCString(cx, s);
    return d;
}
static int cmd_of(JSContext *cx, int argc, JSValueConst *argv, Cmd *c) {
    memset(c, 0, sizeof *c);
    if (!JS_IsString(argv[0])) return JS_ThrowTypeError(cx, "spawn: the file, a string"), 0;
    c->file = dup_js(cx, argv[0]);
    int64_t n = 0;
    if (argc > 1 && JS_IsArray(argv[1])) JS_GetLength(cx, argv[1], &n);
    c->args = (char **)calloc((size_t)n + 2, sizeof *c->args);
    if (!c->file || !c->args) return JS_ThrowOutOfMemory(cx), 0;
    c->args[0] = strdup(c->file);
    for (int64_t i = 0; i < n; i++) {
        JSValue a = JS_GetPropertyUint32(cx, argv[1], (uint32_t)i);
        c->args[i + 1] = dup_js(cx, a);
        JS_FreeValue(cx, a);
        if (!c->args[i + 1]) return 0;
    }
    c->nargs = (int)n + 1;
    if (argc > 2 && JS_IsString(argv[2])) c->cwd = dup_js(cx, argv[2]);
    if (argc > 3 && JS_IsObject(argv[3])) {
        JSPropertyEnum *props = NULL;
        uint32_t count = 0;
        if (JS_GetOwnPropertyNames(cx, &props, &count, argv[3], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) return 0;
        c->env = (char **)calloc(count + 1, sizeof *c->env);
        for (uint32_t i = 0; c->env && i < count; i++) {
            const char *k = JS_AtomToCString(cx, props[i].atom);
            JSValue v = JS_GetProperty(cx, argv[3], props[i].atom);
            const char *s = JS_IsUndefined(v) ? NULL : JS_ToCString(cx, v);
            if (k && s) {
                const size_t len = strlen(k) + strlen(s) + 2;
                char *kv = (char *)malloc(len);
                if (kv) snprintf(kv, len, "%s=%s", k, s);
                c->env[i] = kv;
            }
            if (k) JS_FreeCString(cx, k);
            if (s) JS_FreeCString(cx, s);
            JS_FreeValue(cx, v);
        }
        /* (compacted: the names without a value left out) */
        uint32_t k = 0;
        for (uint32_t i = 0; c->env && i < count; i++)
            if (c->env[i]) c->env[k++] = c->env[i];
        if (c->env) c->env[k] = NULL;
        for (uint32_t i = 0; i < count; i++) JS_FreeAtom(cx, props[i].atom);
        js_free(cx, props);
    }
    return 1;
}

#ifdef _WIN32
/* The command line Windows passes (CommandLineToArgvW's rules: quotes and the backslashes before them) */
static wchar_t *command_line(const Cmd *c) {
    size_t cap = 16;
    for (int i = 0; i < c->nargs; i++) cap += strlen(c->args[i]) * 2 + 3;
    char *line = (char *)malloc(cap);
    size_t k = 0;
    for (int i = 0; line && i < c->nargs; i++) {
        const char *a = c->args[i];
        const int quote = !*a || strpbrk(a, " \t\"") != NULL;
        if (i) line[k++] = ' ';
        if (quote) line[k++] = '"';
        for (const char *p = a;; p++) {
            size_t slashes = 0;
            while (*p == '\\') p++, slashes++;
            if (!*p) {
                for (size_t s = 0; s < (quote ? slashes * 2 : slashes); s++) line[k++] = '\\';
                break;
            }
            if (*p == '"') {
                for (size_t s = 0; s < slashes * 2 + 1; s++) line[k++] = '\\';
            } else {
                for (size_t s = 0; s < slashes; s++) line[k++] = '\\';
            }
            line[k++] = *p;
        }
        if (quote) line[k++] = '"';
    }
    if (!line) return NULL;
    line[k] = 0;
    wchar_t *w = wide(line);
    free(line);
    return w;
}
/* The environment block CreateProcessW takes (UTF-16, sorted is not needed), NULL: this process's */
static wchar_t *env_block(const Cmd *c) {
    if (!c->env) return NULL;
    size_t total = 1;
    wchar_t *parts[4096];
    int n = 0;
    for (int i = 0; c->env[i] && n < 4096; i++)
        if ((parts[n] = wide(c->env[i]))) total += wcslen(parts[n++]) + 1;
    wchar_t *block = (wchar_t *)malloc(sizeof *block * total), *at = block;
    for (int i = 0; i < n; i++) {
        if (block) wcscpy(at, parts[i]), at += wcslen(parts[i]) + 1;
        free(parts[i]);
    }
    if (block) *at = 0;
    return block;
}
#endif

/* spawnSync(file, args, cwd, env, inherit, input): {status, stdout, stderr} (ArrayBuffers; empty when inherited), or
   {error} when it could not start. inherit: the child writes to this process's stdout and stderr */
static JSValue f_spawn_sync(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    Cmd c;
    if (!cmd_of(cx, argc, argv, &c)) return cmd_free(&c), JS_EXCEPTION;
    const int inherit = argc > 4 && JS_ToBool(cx, argv[4]);
    size_t in_n = 0;
    const char *tofree = NULL;
    const uint8_t *input = argc > 5 && !JS_IsUndefined(argv[5]) && !JS_IsNull(argv[5]) ? bytes_arg(cx, argv[5], &in_n, &tofree) : NULL;
    char *outs[2] = {NULL, NULL};
    size_t lens[2] = {0, 0}, caps[2] = {0, 0};
    int status = -1, started = 0, err = 0;
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd[2] = {NULL, NULL}, wr[2] = {NULL, NULL}, in_rd = NULL, in_wr = NULL;
    if (!inherit)
        for (int i = 0; i < 2; i++) CreatePipe(&rd[i], &wr[i], &sa, 0), SetHandleInformation(rd[i], HANDLE_FLAG_INHERIT, 0);
    if (input) CreatePipe(&in_rd, &in_wr, &sa, 0), SetHandleInformation(in_wr, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = input ? in_rd : GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = inherit ? GetStdHandle(STD_OUTPUT_HANDLE) : wr[0];
    si.hStdError = inherit ? GetStdHandle(STD_ERROR_HANDLE) : wr[1];
    PROCESS_INFORMATION pi;
    wchar_t *line = command_line(&c), *wcwd = c.cwd ? wide(c.cwd) : NULL, *block = env_block(&c);
    started = line && CreateProcessW(NULL, line, NULL, NULL, TRUE, CREATE_UNICODE_ENVIRONMENT, block, wcwd, &si, &pi);
    if (!started) err = win_errno(GetLastError());
    free(line), free(wcwd), free(block);
    for (int i = 0; i < 2; i++)
        if (wr[i]) CloseHandle(wr[i]);
    if (in_rd) CloseHandle(in_rd);
    if (in_wr) {
        DWORD put = 0;
        if (started && in_n) WriteFile(in_wr, input, (DWORD)in_n, &put, NULL);
        CloseHandle(in_wr);
    }
    /* (both pipes read in turn while either has data: a child that fills one while we wait on the other would stall) */
    for (int open[2] = {rd[0] != NULL, rd[1] != NULL}; started && (open[0] || open[1]);) {
        int any = 0;
        for (int i = 0; i < 2; i++) {
            DWORD avail = 0;
            if (!open[i]) continue;
            if (!PeekNamedPipe(rd[i], NULL, 0, NULL, &avail, NULL)) {
                open[i] = 0;
                continue;
            }
            if (!avail) continue;
            if (lens[i] + avail + 1 > caps[i]) {
                caps[i] = (lens[i] + avail + 1) * 2;
                char *g = (char *)realloc(outs[i], caps[i]);
                if (!g) {
                    open[i] = 0;
                    continue;
                }
                outs[i] = g;
            }
            DWORD got = 0;
            if (ReadFile(rd[i], outs[i] + lens[i], avail, &got, NULL)) lens[i] += got, any = 1;
        }
        if (!any) {
            if (WaitForSingleObject(pi.hProcess, 5) == WAIT_OBJECT_0) {
                int left = 0;
                for (int i = 0; i < 2; i++) {
                    DWORD avail = 0;
                    if (open[i] && PeekNamedPipe(rd[i], NULL, 0, NULL, &avail, NULL) && avail) left = 1;
                    else open[i] = 0;
                }
                if (!left) break;
            }
        }
    }
    for (int i = 0; i < 2; i++)
        if (rd[i]) CloseHandle(rd[i]);
    if (started) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        status = (int)code;
        CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    }
#else
    int out_p[2] = {-1, -1}, err_p[2] = {-1, -1}, in_p[2] = {-1, -1};
    if (!inherit && (pipe(out_p) || pipe(err_p))) err = errno;
    if (input && pipe(in_p)) err = errno;
    pid_t pid = -1;
    if (!err) {
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        if (!inherit) {
            posix_spawn_file_actions_adddup2(&fa, out_p[1], 1), posix_spawn_file_actions_adddup2(&fa, err_p[1], 2);
            posix_spawn_file_actions_addclose(&fa, out_p[0]), posix_spawn_file_actions_addclose(&fa, err_p[0]);
        }
        if (input) posix_spawn_file_actions_adddup2(&fa, in_p[0], 0), posix_spawn_file_actions_addclose(&fa, in_p[1]);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 29))
        if (c.cwd) posix_spawn_file_actions_addchdir_np(&fa, c.cwd);
#endif
        err = posix_spawnp(&pid, c.file, &fa, NULL, c.args, c.env ? c.env : environ);
        posix_spawn_file_actions_destroy(&fa);
        started = !err;
    }
    if (out_p[1] >= 0) close(out_p[1]);
    if (err_p[1] >= 0) close(err_p[1]);
    if (in_p[0] >= 0) close(in_p[0]);
    if (in_p[1] >= 0) {
        signal(SIGPIPE, SIG_IGN);
        for (size_t put = 0; started && put < in_n;) {
            const ssize_t w = write(in_p[1], input + put, in_n - put);
            if (w <= 0) break;
            put += (size_t)w;
        }
        close(in_p[1]);
    }
    int fds[2] = {out_p[0], err_p[0]};
    while (started && (fds[0] >= 0 || fds[1] >= 0)) {
        struct pollfd pf[2];
        int np = 0, which[2];
        for (int i = 0; i < 2; i++)
            if (fds[i] >= 0) pf[np] = (struct pollfd){fds[i], POLLIN, 0}, which[np++] = i;
        if (poll(pf, (nfds_t)np, -1) < 0 && errno != EINTR) break;
        for (int j = 0; j < np; j++) {
            if (!pf[j].revents) continue;
            const int i = which[j];
            if (lens[i] + 65536 + 1 > caps[i]) {
                caps[i] = (lens[i] + 65536 + 1) * 2;
                char *g = (char *)realloc(outs[i], caps[i]);
                if (!g) {
                    close(fds[i]), fds[i] = -1;
                    continue;
                }
                outs[i] = g;
            }
            const ssize_t got = read(fds[i], outs[i] + lens[i], 65536);
            if (got > 0) lens[i] += (size_t)got;
            else if (got == 0 || errno != EINTR) close(fds[i]), fds[i] = -1;
        }
    }
    for (int i = 0; i < 2; i++)
        if (fds[i] >= 0) close(fds[i]);
    if (!started) {
        if (out_p[0] >= 0) close(out_p[0]);
        if (err_p[0] >= 0) close(err_p[0]);
    }
    if (started) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    }
#endif
    if (tofree) JS_FreeCString(cx, tofree);
    JSValue o = JS_NewObject(cx);
    if (!started) {
        JS_SetPropertyStr(cx, o, "error", JS_NewString(cx, code_of(err ? err : ENOENT)));
        JS_SetPropertyStr(cx, o, "status", JS_NULL);
    } else {
        JS_SetPropertyStr(cx, o, "status", JS_NewInt32(cx, status));
    }
    JS_SetPropertyStr(cx, o, "stdout", JS_NewArrayBufferCopy(cx, (const uint8_t *)(outs[0] ? outs[0] : ""), lens[0]));
    JS_SetPropertyStr(cx, o, "stderr", JS_NewArrayBufferCopy(cx, (const uint8_t *)(outs[1] ? outs[1] : ""), lens[1]));
    free(outs[0]), free(outs[1]);
    cmd_free(&c);
    return o;
}

/* spawnDetached(file, args, cwd, env, log): the process started on its own (its own session or process group, no window
   of ours), its output into the file log names (or nowhere); its pid, or an Error */
static JSValue f_spawn_detached(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    Cmd c;
    if (!cmd_of(cx, argc, argv, &c)) return cmd_free(&c), JS_EXCEPTION;
    char *log = argc > 4 && JS_IsString(argv[4]) ? dup_js(cx, argv[4]) : NULL;
    long pid = -1;
    int err = 0;
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    wchar_t *wlog = log ? wide(log) : NULL;
    HANDLE out = wlog ? CreateFileW(wlog, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, 0, NULL)
                      : INVALID_HANDLE_VALUE;
    free(wlog);
    STARTUPINFOW si = {sizeof si};
    if (out != INVALID_HANDLE_VALUE) si.dwFlags = STARTF_USESTDHANDLES, si.hStdOutput = si.hStdError = out, si.hStdInput = NULL;
    PROCESS_INFORMATION pi;
    wchar_t *line = command_line(&c), *wcwd = c.cwd ? wide(c.cwd) : NULL, *block = env_block(&c);
    const BOOL ok = line && CreateProcessW(NULL, line, NULL, NULL, out != INVALID_HANDLE_VALUE,
                                           CREATE_UNICODE_ENVIRONMENT | DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, block, wcwd, &si, &pi);
    if (!ok) err = win_errno(GetLastError());
    else pid = (long)pi.dwProcessId, CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    free(line), free(wcwd), free(block);
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
#else
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, log ? log : "/dev/null", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 29))
    if (c.cwd) posix_spawn_file_actions_addchdir_np(&fa, c.cwd);
#endif
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
#ifdef POSIX_SPAWN_SETSID
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
#else
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
#endif
    pid_t p = -1;
    err = posix_spawnp(&p, c.file, &fa, &attr, c.args, c.env ? c.env : environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    if (!err) pid = (long)p;
#endif
    JSValue r = err ? throw_sys(cx, err, "spawn", c.file) : JS_NewInt64(cx, pid);
    free(log);
    cmd_free(&c);
    return r;
}

/* ---- a local socket (Linux) or named pipe (Windows), a line at a time: the control bridge's client ---- */

#define SOCKS 8
static struct {
#ifdef _WIN32
    HANDLE h;
#else
    int fd;
#endif
    int used;
    char *in;
    size_t n, cap;
} socks[SOCKS];

static JSValue f_connect(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    const char *path = str_arg(cx, argv[0], "connect", NULL);
    if (!path) return JS_EXCEPTION;
    int k = 0;
    while (k < SOCKS && socks[k].used) k++;
    if (k == SOCKS) {
        JS_FreeCString(cx, path);
        return JS_ThrowRangeError(cx, "connect: %d connections at most", SOCKS);
    }
#ifdef _WIN32
    char name[1100];
    snprintf(name, sizeof name, "%s%s", strncmp(path, "\\\\.\\pipe\\", 9) ? "\\\\.\\pipe\\" : "", path);
    wchar_t *w = wide(name);
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int i = 0; w && i < 50; i++) {   /* (the bridge keeps one instance waiting: a busy one is waited for) */
        h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY) break;
        WaitNamedPipeW(w, 100);
    }
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        JSValue r = throw_sys(cx, win_errno(GetLastError()) == ENOENT ? ENOENT : ECONNREFUSED, "connect", path);
        JS_FreeCString(cx, path);
        return r;
    }
    socks[k].h = h;
#else
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof a.sun_path) {
        JS_FreeCString(cx, path);
        return JS_ThrowRangeError(cx, "connect: a socket's path is at most %zu bytes", sizeof a.sun_path - 1);
    }
    strcpy(a.sun_path, path);
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a)) {
        const int e = errno;
        if (fd >= 0) close(fd);
        JSValue r = throw_sys(cx, e, "connect", path);
        JS_FreeCString(cx, path);
        return r;
    }
    socks[k].fd = fd;
#endif
    JS_FreeCString(cx, path);
    socks[k].used = 1, socks[k].n = 0;
    return JS_NewInt32(cx, k);
}

static int sock_of(JSContext *cx, JSValueConst v) {
    int32_t k = -1;
    JS_ToInt32(cx, &k, v);
    return k >= 0 && k < SOCKS && socks[k].used ? k : -1;
}

static JSValue f_send(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    const int k = sock_of(cx, argv[0]);
    size_t n = 0;
    const char *s = k >= 0 ? JS_ToCStringLen(cx, &n, argv[1]) : NULL;
    if (!s) return k < 0 ? JS_ThrowRangeError(cx, "send: not a connection") : JS_EXCEPTION;
    int ok = 1;
#ifdef _WIN32
    DWORD put = 0;
    ok = WriteFile(socks[k].h, s, (DWORD)n, &put, NULL) && put == n;
#else
    for (size_t at = 0; ok && at < n;) {
        const ssize_t w = send(socks[k].fd, s + at, n - at, MSG_NOSIGNAL);
        if (w > 0) at += (size_t)w;
        else if (w < 0 && errno == EINTR) continue;
        else ok = 0;
    }
#endif
    JS_FreeCString(cx, s);
    return JS_NewBool(cx, ok);
}

/* recvLine(k, ms): the next line (without its newline); null when none came in ms (ms < 0: wait for it); false at the
   end of the connection */
static JSValue f_recv_line(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    const int k = sock_of(cx, argv[0]);
    if (k < 0) return JS_ThrowRangeError(cx, "recvLine: not a connection");
    int32_t ms = -1;
    JS_ToInt32(cx, &ms, argv[1]);
    struct timespec t0;
    timespec_get(&t0, TIME_UTC);
    for (;;) {
        char *nl = socks[k].n ? (char *)memchr(socks[k].in, '\n', socks[k].n) : NULL;
        if (nl) {
            const size_t len = (size_t)(nl - socks[k].in);
            JSValue line = JS_NewStringLen(cx, socks[k].in, len && nl[-1] == '\r' ? len - 1 : len);
            memmove(socks[k].in, nl + 1, socks[k].n - len - 1);
            socks[k].n -= len + 1;
            return line;
        }
        if (socks[k].n + 65536 > socks[k].cap) {
            const size_t cap = (socks[k].n + 65536) * 2;
            char *g = (char *)realloc(socks[k].in, cap);
            if (!g) return JS_ThrowOutOfMemory(cx);
            socks[k].in = g, socks[k].cap = cap;
        }
        struct timespec t;
        timespec_get(&t, TIME_UTC);
        const long spent = (long)(t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000;
        const long left = ms < 0 ? -1 : ms - spent;
        if (ms >= 0 && left <= 0) return JS_NULL;
#ifdef _WIN32
        DWORD avail = 0;
        if (!PeekNamedPipe(socks[k].h, NULL, 0, NULL, &avail, NULL)) return JS_FALSE;
        if (!avail) {
            Sleep(left < 0 || left > 10 ? 10 : (DWORD)left);
            continue;
        }
        DWORD got = 0;
        if (!ReadFile(socks[k].h, socks[k].in + socks[k].n, avail > 65536 ? 65536 : avail, &got, NULL) || !got) return JS_FALSE;
        socks[k].n += got;
#else
        struct pollfd pf = {socks[k].fd, POLLIN, 0};
        const int r = poll(&pf, 1, left < 0 ? -1 : (int)left);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) continue;
        const ssize_t got = recv(socks[k].fd, socks[k].in + socks[k].n, 65536, 0);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return JS_FALSE;
        socks[k].n += (size_t)got;
#endif
    }
}

static JSValue f_close(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    const int k = sock_of(cx, argv[0]);
    if (k < 0) return JS_UNDEFINED;
#ifdef _WIN32
    CloseHandle(socks[k].h);
#else
    close(socks[k].fd);
#endif
    free(socks[k].in);
    memset(&socks[k], 0, sizeof socks[k]);
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry native_fns[] = {
    JS_CFUNC_DEF("readFile", 1, f_read_file),
    JS_CFUNC_DEF("writeFile", 3, f_write_file),
    JS_CFUNC_DEF("stat", 2, f_stat),
    JS_CFUNC_DEF("readdir", 1, f_readdir),
    JS_CFUNC_MAGIC_DEF("mkdir", 1, f_path_op, 0),
    JS_CFUNC_MAGIC_DEF("rmdir", 1, f_path_op, 1),
    JS_CFUNC_MAGIC_DEF("unlink", 1, f_path_op, 2),
    JS_CFUNC_MAGIC_DEF("chdir", 1, f_path_op, 3),
    JS_CFUNC_MAGIC_DEF("rename", 2, f_two_op, 0),
    JS_CFUNC_MAGIC_DEF("copyFile", 2, f_two_op, 1),
    JS_CFUNC_DEF("realpath", 1, f_realpath),
    JS_CFUNC_DEF("cwd", 0, f_cwd),
    JS_CFUNC_DEF("utf8Encode", 1, f_utf8_encode),
    JS_CFUNC_DEF("utf8Decode", 1, f_utf8_decode),
    JS_CFUNC_MAGIC_DEF("deflate", 3, f_deflate, 0),
    JS_CFUNC_MAGIC_DEF("inflate", 2, f_deflate, 1),
    JS_CFUNC_DEF("crc32", 2, f_crc32),
    JS_CFUNC_DEF("zstdDecompress", 2, f_zstd),
    JS_CFUNC_DEF("sha256", 1, f_sha256),
    JS_CFUNC_DEF("randomBytes", 1, f_random_bytes),
    JS_CFUNC_DEF("write", 2, f_write),
    JS_CFUNC_DEF("isatty", 1, f_isatty),
    JS_CFUNC_DEF("readLine", 1, f_read_line),
    JS_CFUNC_DEF("exit", 1, f_exit),
    JS_CFUNC_DEF("env", 0, f_env),
    JS_CFUNC_DEF("system", 0, f_system),
    JS_CFUNC_DEF("sleep", 1, f_sleep),
    JS_CFUNC_DEF("pidAlive", 1, f_pid_alive),
    JS_CFUNC_DEF("spawnSync", 6, f_spawn_sync),
    JS_CFUNC_DEF("spawnDetached", 5, f_spawn_detached),
    JS_CFUNC_DEF("connect", 1, f_connect),
    JS_CFUNC_DEF("send", 2, f_send),
    JS_CFUNC_DEF("recvLine", 2, f_recv_line),
    JS_CFUNC_DEF("close", 1, f_close),
};

static int native_argc;
static char **native_argv;

static int native_init(JSContext *cx, JSModuleDef *m) {
    JSValue args = JS_NewArray(cx);
    for (int i = 0; i < native_argc; i++) JS_SetPropertyUint32(cx, args, (uint32_t)i, JS_NewString(cx, native_argv[i]));
    JS_SetModuleExport(cx, m, "argv", args);
    return JS_SetModuleExportList(cx, m, native_fns, countof(native_fns));
}

JSModuleDef *modtool_native_module(JSContext *cx, int argc, char **argv) {
    native_argc = argc, native_argv = argv;
    JSModuleDef *m = JS_NewCModule(cx, "longshot:native", native_init);
    if (!m || JS_AddModuleExport(cx, m, "argv") < 0 || JS_AddModuleExportList(cx, m, native_fns, countof(native_fns)) < 0)
        return NULL;
    return m;
}

/* ---- longshot:host: the game's own parts ---- */

static char game_dir[4096];
const char *modtool_game_dir(void) {
    if (game_dir[0]) return game_dir;
#ifdef _WIN32
    wchar_t w[4096];
    const DWORD n = GetModuleFileNameW(NULL, w, countof(w));
    if (!n || n >= countof(w)) return "";
    char *s = narrow(w);
#else
    char *s = realpath("/proc/self/exe", NULL);
#endif
    if (!s) return "";
    /* (the folder of the exe, and its parent when the exe is in bin/ beside image.bin: host/hos_paths.h's rule) */
    char *slash = strrchr(s, '/');
#ifdef _WIN32
    char *bs = strrchr(s, '\\');
    if (!slash || (bs && bs > slash)) slash = bs;
#endif
    if (slash) *slash = 0;
    snprintf(game_dir, sizeof game_dir, "%s", s);
    const size_t n2 = strlen(game_dir);
    if (n2 > 4 && (game_dir[n2 - 4] == '/' || game_dir[n2 - 4] == '\\') &&
        (!strcmp(game_dir + n2 - 3, "bin") || !strcmp(game_dir + n2 - 3, "BIN"))) {
        char probe[4200];
        snprintf(probe, sizeof probe, "%.*simage.bin", (int)(n2 - 3), game_dir);
        FILE *f = fopen(probe, "rb");
        if (f) fclose(f), game_dir[n2 - 4] = 0;
    }
    free(s);
    return game_dir;
}

static JSValue h_version(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    return JS_NewString(cx, hos_version());
}
static JSValue h_game_dir(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    return JS_NewString(cx, modtool_game_dir());
}
static JSValue h_exe_path(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
#ifdef _WIN32
    wchar_t w[4096];
    const DWORD n = GetModuleFileNameW(NULL, w, countof(w));
    char *s = n && n < countof(w) ? narrow(w) : NULL;
#else
    char *s = realpath("/proc/self/exe", NULL);
#endif
    JSValue r = JS_NewString(cx, s ? s : "");
    free(s);
    return r;
}

/* transform(source, filename): {code, map} as the game compiles a mod's TypeScript (host/modapi/ts.c's options: the same
   library); a SyntaxError "<file>:<line>:<col>: <message>"; an Error named NoCompilerError in a build without it */
static JSValue h_transform(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
#ifdef LONGSHOT_TS
    size_t len = 0;
    const char *src = str_arg(cx, argv[0], "transform", &len);
    if (!src) return JS_EXCEPTION;
    const char *name = str_arg(cx, argv[1], "transform", NULL);
    if (!name) {
        JS_FreeCString(cx, src);
        return JS_EXCEPTION;
    }
    char *out = NULL, *map = NULL, *err = NULL;
    size_t out_len = 0, map_len = 0;
    const int ok = lsts_transform(src, len, name, 0, &out, &out_len, &map, &map_len, &err);
    JS_FreeCString(cx, src), JS_FreeCString(cx, name);
    JSValue r;
    if (ok) {
        r = JS_NewObject(cx);
        JS_SetPropertyStr(cx, r, "code", JS_NewStringLen(cx, out, out_len));
        JS_SetPropertyStr(cx, r, "map", map ? JS_NewStringLen(cx, map, map_len) : JS_NULL);
    } else {
        r = JS_ThrowSyntaxError(cx, "%s", err ? err : "it does not compile");
    }
    lsts_free(out), lsts_free(map), lsts_free(err);
    return r;
#else
    (void)argv;
    JSValue e = JS_NewError(cx);
    JS_SetPropertyStr(cx, e, "name", JS_NewString(cx, "NoCompilerError"));
    JS_SetPropertyStr(cx, e, "message", JS_NewString(cx, "this game was built without its TypeScript compiler (host/ts)"));
    return JS_Throw(cx, e);
#endif
}
static JSValue h_ts_version(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
#ifdef LONGSHOT_TS
    return JS_NewString(cx, lsts_version());
#else
    return JS_NULL;
#endif
}

/* manifest(text): {ok: true, id, version, api, entry} or {ok: false, why, field}, as the game reads a mod.json */
static JSValue h_manifest(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    size_t len = 0;
    const char *text = str_arg(cx, argv[0], "manifest", &len);
    if (!text) return JS_EXCEPTION;
    ModManifest m;
    char why[300] = "";
    const char *field = "";
    const int ok = mod_manifest_parse(&m, text, len, 0, why, sizeof why, &field);
    JS_FreeCString(cx, text);
    JSValue o = JS_NewObject(cx);
    JS_SetPropertyStr(cx, o, "ok", JS_NewBool(cx, ok));
    if (ok) {
        JS_SetPropertyStr(cx, o, "id", JS_NewString(cx, m.id ? m.id : ""));
        JS_SetPropertyStr(cx, o, "permissions", JS_NewInt32(cx, m.npermissions));
    } else {
        JS_SetPropertyStr(cx, o, "why", JS_NewString(cx, why));
        JS_SetPropertyStr(cx, o, "field", JS_NewString(cx, field ? field : ""));
    }
    mod_manifest_free(&m);
    return o;
}

/* ---- the link check: a mod's modules linked as the game links them, never run ---- */

/* (oxc's runtime helpers the game serves a compiled module, as host/modapi/ts.c embeds them) */
static const char helper_using_ctx[] = {
#embed "../../third_party/oxc-runtime/src/helpers/esm/usingCtx.js"
    , 0
};
/* helper(name): the source of a runtime helper the game provides ("@oxc-project/runtime/helpers/usingCtx"), or null */
static JSValue h_helper(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    const char *name = str_arg(cx, argv[0], "helper", NULL);
    if (!name) return JS_EXCEPTION;
    const int known = !strcmp(name, "@oxc-project/runtime/helpers/usingCtx");
    JS_FreeCString(cx, name);
    return known ? JS_NewStringLen(cx, helper_using_ctx, sizeof helper_using_ctx - 1) : JS_NULL;
}

/* The modules of one check, in a context of their own (a realm) of this runtime: its module loader is the check's while
   it runs (the tools' own is put back after: modtool_set_loader). resolve is the tools' function (lib/link.js), called in
   their context: (specifier, the importer's id, its attributes) -> {id, code}. Each module's code gets one more import at
   its end, of STOP, whose body throws: a module runs only after everything it imports has, so the evaluation that linking
   is part of stops before any module of the mod runs a line. */
#define LINK_STOP "longshot-link:stop"
static struct {
    JSContext *tools;   /* (the tools' context) */
    JSValue resolve;
    JSValue records;    /* id -> {id, code}, in the tools' context */
} link_run;

static char *link_normalize(JSContext *cx, const char *base, const char *name, JSValueConst attributes, void *opaque) {
    (void)opaque;
    if (!strcmp(name, LINK_STOP)) return js_strdup(cx, name);
    JSContext *t = link_run.tools;
    JSValue args[3] = {JS_NewString(t, name), JS_NewString(t, base),
                       JS_IsObject(attributes) ? JS_DupValue(t, attributes) : JS_NewObject(t)};
    JSValue r = JS_Call(t, link_run.resolve, JS_UNDEFINED, 3, args);
    for (int i = 0; i < 3; i++) JS_FreeValue(t, args[i]);
    if (JS_IsException(r)) {   /* (the same error, raised in the check's context: lib/link.js gets it back as it threw it) */
        JS_Throw(cx, JS_GetException(t));
        return NULL;
    }
    JSValue id = JS_GetPropertyStr(t, r, "id");
    const char *s = JS_IsString(id) ? JS_ToCString(t, id) : NULL;
    char *out = s ? js_strdup(cx, s) : NULL;
    if (s) JS_SetPropertyStr(t, link_run.records, s, r), JS_FreeCString(t, s);
    else JS_FreeValue(t, r), JS_ThrowTypeError(cx, "link: a module's record has no id");
    JS_FreeValue(t, id);
    return out;
}

static JSModuleDef *link_compile(JSContext *cx, const char *name, const char *code, size_t len) {
    JSValue v = JS_Eval(cx, code, len, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(v)) return NULL;
    JSModuleDef *m = (JSModuleDef *)JS_VALUE_GET_PTR(v);
    JS_FreeValue(cx, v);
    return m;
}

/* a record's code with the stop at its end (malloc'd, NUL-terminated) */
static char *with_stop(JSContext *t, JSValueConst rec, size_t *len) {
    JSValue code = JS_GetPropertyStr(t, rec, "code");
    size_t n = 0;
    const char *s = JS_IsString(code) ? JS_ToCStringLen(t, &n, code) : NULL;
    JS_FreeValue(t, code);
    if (!s) return NULL;
    static const char stop[] = "\n;import \"" LINK_STOP "\";\n";
    char *out = (char *)malloc(n + sizeof stop);
    if (out) memcpy(out, s, n), memcpy(out + n, stop, sizeof stop), *len = n + sizeof stop - 1;
    JS_FreeCString(t, s);
    return out;
}

static JSModuleDef *link_load(JSContext *cx, const char *name, void *opaque, JSValueConst attributes) {
    (void)opaque, (void)attributes;
    if (!strcmp(name, LINK_STOP)) {
        static const char stop[] = "throw \"" LINK_STOP "\";\n";
        return link_compile(cx, name, stop, sizeof stop - 1);
    }
    JSContext *t = link_run.tools;
    JSValue rec = JS_GetPropertyStr(t, link_run.records, name);
    size_t len = 0;
    char *code = JS_IsObject(rec) ? with_stop(t, rec, &len) : NULL;
    JS_FreeValue(t, rec);
    if (!code) {
        JS_ThrowReferenceError(cx, "link: no module %s", name);
        return NULL;
    }
    JSModuleDef *m = link_compile(cx, name, code, len);
    free(code);
    return m;
}

static int link_attrs(JSContext *cx, void *opaque, JSValueConst attributes) {
    (void)cx, (void)opaque, (void)attributes;
    return 0;   /* (every attribute taken here: lib/link.js says which the game takes) */
}

/* link(entry, resolve): the module {id, code} and what it imports, linked; undefined, or the error that stopped it */
static JSValue h_link(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    if (!JS_IsObject(argv[0]) || !JS_IsFunction(cx, argv[1])) return JS_ThrowTypeError(cx, "link: (entry, resolve)");
    JSRuntime *rt = JS_GetRuntime(cx);
    JSContext *m = JS_NewContext(rt);
    if (!m) return JS_ThrowOutOfMemory(cx);
    JSValue id = JS_GetPropertyStr(cx, argv[0], "id");
    const char *name = JS_IsString(id) ? JS_ToCString(cx, id) : NULL;
    JS_FreeValue(cx, id);
    size_t len = 0;
    char *code = name ? with_stop(cx, argv[0], &len) : NULL;
    if (!code) {
        if (name) JS_FreeCString(cx, name);
        JS_FreeContext(m);
        return JS_ThrowTypeError(cx, "link: the entry is {id, code}");
    }
    link_run.tools = cx, link_run.resolve = argv[1], link_run.records = JS_NewObject(cx);
    JS_SetModuleLoaderFunc2(rt, NULL, link_load, link_attrs, NULL);
    JS_SetModuleNormalizeFunc2(rt, link_normalize);
    JSValue result = JS_UNDEFINED;
    JSValue v = JS_Eval(m, code, len, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    free(code);
    JS_FreeCString(cx, name);
    int failed = JS_IsException(v);
    if (!failed) {
        failed = JS_ResolveModule(m, v) < 0;
        if (!failed) {
            JSValue r = JS_EvalFunction(m, v);   /* (links, then evaluates: the first module evaluated is the stop) */
            failed = JS_IsException(r);
            JS_FreeValue(m, r);
        } else {
            JS_FreeValue(m, v);
        }
    }
    if (failed) {
        JSValue e = JS_GetException(m);
        if (!(JS_IsString(e))) result = JS_Throw(cx, e);   /* (the stop's throw is a string: the link held) */
        else {
            const char *s = JS_ToCString(m, e);
            const int stop = s && !strcmp(s, LINK_STOP);
            if (s) JS_FreeCString(m, s);
            result = stop ? (JS_FreeValue(m, e), JS_UNDEFINED) : JS_Throw(cx, e);
        }
    }
    JS_FreeValue(cx, link_run.records);
    link_run.tools = NULL, link_run.records = JS_UNDEFINED;
    modtool_set_loader(rt);
    JS_FreeContext(m);
    return result;
}

/* evalScript(text, filename): a script's completion value, run in a context (a realm) of its own */
static JSValue h_eval_script(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc;
    size_t len = 0;
    const char *text = str_arg(cx, argv[0], "evalScript", &len);
    if (!text) return JS_EXCEPTION;
    const char *name = str_arg(cx, argv[1], "evalScript", NULL);
    if (!name) return JS_FreeCString(cx, text), JS_EXCEPTION;
    JSContext *m = JS_NewContext(JS_GetRuntime(cx));
    JSValue r = m ? JS_Eval(m, text, len, name, JS_EVAL_TYPE_GLOBAL) : JS_ThrowOutOfMemory(cx);
    JS_FreeCString(cx, text), JS_FreeCString(cx, name);
    if (m && JS_IsException(r)) r = JS_Throw(cx, JS_GetException(m));
    if (m) JS_FreeContext(m);
    return r;
}

static const JSCFunctionListEntry host_fns[] = {
    JS_CFUNC_DEF("version", 0, h_version),
    JS_CFUNC_DEF("gameDir", 0, h_game_dir),
    JS_CFUNC_DEF("exePath", 0, h_exe_path),
    JS_CFUNC_DEF("transform", 2, h_transform),
    JS_CFUNC_DEF("tsVersion", 0, h_ts_version),
    JS_CFUNC_DEF("manifest", 1, h_manifest),
    JS_CFUNC_DEF("helper", 1, h_helper),
    JS_CFUNC_DEF("link", 2, h_link),
    JS_CFUNC_DEF("evalScript", 2, h_eval_script),
};

static int host_init(JSContext *cx, JSModuleDef *m) { return JS_SetModuleExportList(cx, m, host_fns, countof(host_fns)); }

JSModuleDef *modtool_host_module(JSContext *cx) {
    JSModuleDef *m = JS_NewCModule(cx, "longshot:host", host_init);
    if (!m || JS_AddModuleExportList(cx, m, host_fns, countof(host_fns)) < 0) return NULL;
    return m;
}
