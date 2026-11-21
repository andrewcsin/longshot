/* A mod's package or plain .zip, checked and unpacked: what is refused, and why, is in host/mod_archive.h. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "mod_archive.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#endif

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

typedef struct {
    char *name;           /* the checked name, '/' between parts, no trailing '/' */
    char *key;            /* the name with case folded: what two entries must not share */
    mz_uint index;        /* miniz's */
    int folder;
    uint64_t size, packed;
    uint64_t local, end;  /* the local header's offset; the end of its data */
} Entry;

struct ModArchive {
    mz_zip_archive zip;
    ModArchiveLimits limits;
    /* the bytes: a file or memory */
    const unsigned char *mem;
    uint64_t length;
#ifdef _WIN32
    HANDLE file;
#else
    int fd;
#endif
    Entry *entries;
    int count;
    int manifest;         /* mod.json's index, or -1 */
    uint64_t cd_ofs, cd_size, cd_count;   /* the central directory, as the end record this file checked says */
};

static int say(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, cap, fmt, ap);
        va_end(ap);
    }
    return 0;
}

/* ---- the bytes ---- */

static size_t read_at(void *opaque, mz_uint64 at, void *buf, size_t n) {
    ModArchive *a = (ModArchive *)opaque;
    if (at >= a->length) return 0;
    if (n > a->length - at) n = (size_t)(a->length - at);
    if (a->mem) {
        memcpy(buf, a->mem + at, n);
        return n;
    }
    size_t done = 0;
    while (done < n) {
        const size_t want = n - done > (1u << 30) ? (1u << 30) : n - done;
#ifdef _WIN32
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        const uint64_t off = at + done;
        ov.Offset = (DWORD)off;
        ov.OffsetHigh = (DWORD)(off >> 32);
        DWORD got = 0;
        if (!ReadFile(a->file, (char *)buf + done, (DWORD)want, &got, &ov) || !got) break;
#else
        const ssize_t got = pread(a->fd, (char *)buf + done, want, (off_t)(at + done));
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
#endif
        done += (size_t)got;
    }
    return done;
}

static int read_exact(ModArchive *a, uint64_t at, void *buf, size_t n) {
    return at <= a->length && n <= a->length - at && read_at(a, at, buf, n) == n;
}

static unsigned le16(const unsigned char *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static uint32_t le32(const unsigned char *p) { return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16; }
static uint64_t le64(const unsigned char *p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

/* ---- names ---- */

/* The code point at p (n bytes left): its length, or 0 when it is not UTF-8 (overlong, a surrogate, past U+10FFFF) */
static int utf8_at(const unsigned char *p, size_t n, uint32_t *cp) {
    if (!n) return 0;
    const unsigned c = p[0];
    if (c < 0x80) return *cp = c, 1;
    int len;
    uint32_t v, min;
    if ((c & 0xE0) == 0xC0) len = 2, v = c & 0x1F, min = 0x80;
    else if ((c & 0xF0) == 0xE0) len = 3, v = c & 0x0F, min = 0x800;
    else if ((c & 0xF8) == 0xF0) len = 4, v = c & 0x07, min = 0x10000;
    else return 0;
    if ((size_t)len > n) return 0;
    for (int i = 1; i < len; i++) {
        if ((p[i] & 0xC0) != 0x80) return 0;
        v = v << 6 | (p[i] & 0x3F);
    }
    if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return 0;
    *cp = v;
    return len;
}

static int put_utf8(char *out, uint32_t v) {
    if (v < 0x80) return out[0] = (char)v, 1;
    if (v < 0x800) return out[0] = (char)(0xC0 | v >> 6), out[1] = (char)(0x80 | (v & 0x3F)), 2;
    if (v < 0x10000)
        return out[0] = (char)(0xE0 | v >> 12), out[1] = (char)(0x80 | (v >> 6 & 0x3F)), out[2] = (char)(0x80 | (v & 0x3F)), 3;
    out[0] = (char)(0xF0 | v >> 18), out[1] = (char)(0x80 | (v >> 12 & 0x3F));
    out[2] = (char)(0x80 | (v >> 6 & 0x3F)), out[3] = (char)(0x80 | (v & 0x3F));
    return 4;
}

/* A combining mark or a conjoining jamo: a name that holds one could be the same name in another normal form (NFC and NFD
   of "é", of a Hangul syllable), which a file system may or may not take as one. Refused rather than normalised: there is
   no normalisation table here */
static int combining(uint32_t v) {
    return (v >= 0x0300 && v <= 0x036F) || (v >= 0x0483 && v <= 0x0489) || (v >= 0x0591 && v <= 0x05BD) ||
           (v >= 0x0610 && v <= 0x061A) || (v >= 0x064B && v <= 0x065F) || (v >= 0x0E31 && v <= 0x0E3A && v != 0x0E32 && v != 0x0E33) ||
           (v >= 0x1100 && v <= 0x11FF) || (v >= 0x1AB0 && v <= 0x1AFF) || (v >= 0x1DC0 && v <= 0x1DFF) ||
           (v >= 0x200B && v <= 0x200F) || (v >= 0x202A && v <= 0x202E) || (v >= 0x2060 && v <= 0x2064) ||
           (v >= 0x20D0 && v <= 0x20FF) || (v >= 0x3099 && v <= 0x309A) || (v >= 0xA960 && v <= 0xA97F) ||
           (v >= 0xD7B0 && v <= 0xD7FF) || (v >= 0xFE00 && v <= 0xFE0F) || (v >= 0xFE20 && v <= 0xFE2F) || v == 0xFEFF ||
           (v >= 0xE0100 && v <= 0xE01EF);
}

/* Simple case folding for the scripts mod names are written in: ASCII, Latin-1, Latin Extended-A, Greek, Cyrillic and
   full-width Latin. Other letters are compared as they are */
static uint32_t fold(uint32_t v) {
    if (v >= 'A' && v <= 'Z') return v + 32;
    if (v < 0x80) return v;
    if (v >= 0xC0 && v <= 0xDE && v != 0xD7) return v + 32;
    if (v >= 0x100 && v <= 0x17F) {
        if (v == 0x130) return 'i';
        if (v == 0x131 || v == 0x138 || v == 0x149) return v;
        if (v == 0x178) return 0xFF;
        if (v == 0x17F) return 's';
        if ((v >= 0x139 && v <= 0x148) || (v >= 0x179 && v <= 0x17E)) return (v & 1) ? v + 1 : v;
        return (v & 1) ? v : v + 1;
    }
    if (v >= 0x391 && v <= 0x3A9 && v != 0x3A2) return v + 32;
    if (v == 0x3C2) return 0x3C3;   /* (final sigma) */
    if (v >= 0x386 && v <= 0x38F) {
        static const uint16_t tonos[10] = {0x3AC, 0, 0x3AD, 0x3AE, 0x3AF, 0, 0x3CC, 0, 0x3CD, 0x3CE};
        return tonos[v - 0x386] ? tonos[v - 0x386] : v;
    }
    if (v >= 0x410 && v <= 0x42F) return v + 32;
    if (v >= 0x400 && v <= 0x40F) return v + 80;
    if (v >= 0x460 && v <= 0x4FF && !(v >= 0x482 && v <= 0x489)) {
        if (v == 0x4C0) return 0x4CF;
        if (v >= 0x4C1 && v <= 0x4CE) return (v & 1) ? v + 1 : v;
        return (v & 1) ? v : v + 1;
    }
    if (v >= 0xFF21 && v <= 0xFF3A) return v + 32;
    return v;
}

static int ascii_upper_eq(const char *p, size_t n, const char *word) {
    if (strlen(word) != n) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (c != word[i]) return 0;
    }
    return 1;
}

/* A part that Windows takes as a device: CON, PRN, AUX, NUL, COM0-9, LPT0-9 (and with ¹ ² ³), CONIN$ and CONOUT$, with
   any extension and with spaces before it */
static int device_name(const char *part, size_t n) {
    size_t stem = 0;
    while (stem < n && part[stem] != '.') stem++;
    while (stem && part[stem - 1] == ' ') stem--;
    static const char *const words[] = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"};
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
        if (ascii_upper_eq(part, stem, words[i])) return 1;
    if (stem >= 4 && (ascii_upper_eq(part, 3, "COM") || ascii_upper_eq(part, 3, "LPT"))) {
        const unsigned char *d = (const unsigned char *)part + 3;
        if (stem == 4 && d[0] >= '0' && d[0] <= '9') return 1;
        if (stem == 5 && d[0] == 0xC2 && (d[1] == 0xB9 || d[1] == 0xB2 || d[1] == 0xB3)) return 1;
    }
    return 0;
}

/* A part whose stem (before its last dot) ends with '~' and digits: what Windows makes a long name's 8.3 short name
   (PROGRA~1). On a volume with short names, such an entry can be another entry's file under its second name */
static int short_name(const char *part, size_t n) {
    size_t stem = n;
    for (size_t i = n; i > 0; i--)
        if (part[i - 1] == '.') {
            stem = i - 1;
            break;
        }
    size_t d = stem;
    while (d > 0 && part[d - 1] >= '0' && part[d - 1] <= '9') d--;
    return d < stem && d > 0 && part[d - 1] == '~';
}

static int ends_with_nocase(const char *s, size_t n, const char *tail) {
    const size_t t = strlen(tail);
    if (n < t) return 0;
    for (size_t i = 0; i < t; i++) {
        char c = s[n - t + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != tail[i]) return 0;
    }
    return 1;
}

/* An archive's name, by its extension (the last part of the name) */
static int archive_name(const char *part, size_t n) {
    static const char *const tails[] = {".zip", ".lsmod", ".7z", ".rar", ".tar", ".tgz", ".tbz", ".tbz2", ".txz", ".tzst",
                                        ".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.lz", ".jar", ".cab"};
    for (size_t i = 0; i < sizeof tails / sizeof tails[0]; i++)
        if (ends_with_nocase(part, n, tails[i])) return 1;
    return 0;
}

/* name (len bytes, UTF-8 already checked) as an entry's path: 1, or 0 with why. *folder: it ends with '/'. key: the name
   with case folded (at most 4/3 of len, plus 1: a fold never makes a code point's encoding longer than 4 bytes from 3) */
static int check_path(const char *name, size_t len, const ModArchiveLimits *lim, int *folder, char *key, char *why, size_t cap) {
    if (!len) return say(why, cap, "an entry with no name");
    if (len > lim->max_name) return say(why, cap, "a name longer than %u bytes", (unsigned)lim->max_name);
    *folder = name[len - 1] == '/';
    const size_t n = *folder ? len - 1 : len;
    if (!n) return say(why, cap, "an entry named \"/\"");
    if (name[0] == '/') return say(why, cap, "an absolute name: %.*s", (int)n, name);
    char *k = key;
    size_t start = 0;
    while (start <= n) {
        size_t end = start;
        while (end < n && name[end] != '/') end++;
        const char *part = name + start;
        const size_t plen = end - start;
        if (!plen) return say(why, cap, "an empty part in %.*s", (int)n, name);
        if ((plen == 1 && part[0] == '.') || (plen == 2 && part[0] == '.' && part[1] == '.'))
            return say(why, cap, "a \".\" or \"..\" part in %.*s", (int)n, name);
        if (plen > MOD_ARCHIVE_MAX_PART) return say(why, cap, "a part longer than %d bytes in %.*s", MOD_ARCHIVE_MAX_PART, (int)n, name);
        if (part[plen - 1] == '.' || part[plen - 1] == ' ')
            return say(why, cap, "a part that ends with a dot or a space in %.*s", (int)n, name);
        if (device_name(part, plen)) return say(why, cap, "a Windows device name in %.*s", (int)n, name);
        if (short_name(part, plen)) return say(why, cap, "a part like a Windows short name (~1) in %.*s", (int)n, name);
        for (size_t i = 0; i < plen;) {
            uint32_t v;
            const int l = utf8_at((const unsigned char *)part + i, plen - i, &v);
            if (!l) return say(why, cap, "a name that is not UTF-8");
            if (v < 0x20 || v == 0x7F || (v >= 0x80 && v < 0xA0)) return say(why, cap, "a control character in a name");
            if (v == '\\') return say(why, cap, "a backslash in %.*s", (int)n, name);
            if (v == ':') return say(why, cap, "a ':' (a drive or a stream) in %.*s", (int)n, name);
            if (v == '<' || v == '>' || v == '"' || v == '|' || v == '?' || v == '*')
                return say(why, cap, "a character Windows refuses in %.*s", (int)n, name);
            if (combining(v)) return say(why, cap, "a combining mark or an invisible character in %.*s", (int)n, name);
            k += put_utf8(k, fold(v));
            i += (size_t)l;
        }
        if (end == n) {
            if (!*folder && archive_name(part, plen)) return say(why, cap, "an archive inside the archive: %.*s", (int)n, name);
            break;
        }
        *k++ = '/';
        start = end + 1;
    }
    *k = 0;
    return 1;
}

/* ---- the archive's own records ---- */

static int end_record(ModArchive *a, const unsigned char *tail, uint64_t span, char *why, size_t cap);
/* The end of central directory record's disk numbers (and Zip64's): 1 when the archive is one disk, else 0 with why */
static int one_disk(ModArchive *a, char *why, size_t cap) {
    enum { TAIL = 22 + 0xFFFF + 20 };   /* (the record, the longest comment, and Zip64's locator before it) */
    const uint64_t span = a->length < TAIL ? a->length : TAIL;
    unsigned char *tail = (unsigned char *)malloc(TAIL);
    if (!tail) return say(why, cap, "out of memory");
    const int found = read_exact(a, a->length - span, tail, (size_t)span) ? end_record(a, tail, span, why, cap) : say(why, cap, "the archive could not be read");
    free(tail);
    return found;
}
static int end_record(ModArchive *a, const unsigned char *tail, uint64_t span, char *why, size_t cap) {
    for (int64_t at = (int64_t)span - 22; at >= 0; at--) {
        const unsigned char *e = tail + at;
        if (le32(e) != 0x06054b50) continue;
        if ((uint64_t)at + 22 + le16(e + 20) != span) continue;   /* (its comment must end the file) */
        /* (another record before it whose comment ends the file too, inside this one's comment or before it: two readers
           could take two different archives from one file) */
        for (int64_t other = at - 1; other >= 0; other--)
            if (le32(tail + other) == 0x06054b50 && (uint64_t)other + 22 + le16(tail + other + 20) == span)
                return say(why, cap, "two end of central directory records");
        a->cd_count = le16(e + 10), a->cd_size = le32(e + 12), a->cd_ofs = le32(e + 16);
        /* where the central directory must end: right before this record (or before Zip64's record and locator). miniz
           takes any bytes between as an archive put after other data and moves every offset it reads by them, which
           would unpack other bytes than the ones checked here */
        uint64_t cd_end = a->length - span + (uint64_t)at;
        const unsigned disk = le16(e + 4), cdisk = le16(e + 6), here = le16(e + 8), total = le16(e + 10);
        /* Zip64: its own record has the real numbers. Taken whenever its locator is there, as miniz takes it */
        const int locator = at >= 20 && le32(e - 20) == 0x07064b50;
        if (locator || disk == 0xFFFF || cdisk == 0xFFFF || here == 0xFFFF || total == 0xFFFF || le32(e + 12) == 0xFFFFFFFFu ||
            le32(e + 16) == 0xFFFFFFFFu) {
            if (!locator) return say(why, cap, "a Zip64 archive without its locator");
            if (le32(e - 16) != 0 || le32(e - 4) != 1) return say(why, cap, "an archive on several disks");
            unsigned char z[56];
            if (!read_exact(a, le64(e - 12), z, sizeof z) || le32(z) != 0x06064b50)
                return say(why, cap, "a Zip64 archive without its end record");
            if (le64(e - 12) + 56 != cd_end - 20) return say(why, cap, "something between the central directory and its end record");
            cd_end = le64(e - 12);
            if (le32(z + 16) != 0 || le32(z + 20) != 0 || le64(z + 24) != le64(z + 32))
                return say(why, cap, "an archive on several disks");
            a->cd_count = le64(z + 32), a->cd_size = le64(z + 40), a->cd_ofs = le64(z + 48);
            if (a->cd_ofs > cd_end || a->cd_size != cd_end - a->cd_ofs)
                return say(why, cap, "something between the central directory and its end record");
            return 1;
        }
        if (disk != 0 || cdisk != 0 || here != total) return say(why, cap, "an archive on several disks");
        if (a->cd_ofs > cd_end || a->cd_size != cd_end - a->cd_ofs)
            return say(why, cap, "something between the central directory and its end record");
        return 1;
    }
    return say(why, cap, "not a zip archive (no end of central directory)");
}

/* The name an entry's central header gives, checked as UTF-8 (bit 11 or the 0x7075 extra field) or ASCII. out: malloc'd */
static int entry_name(const unsigned char *raw, size_t nlen, unsigned flags, const unsigned char *extra, size_t elen,
                      char **out, size_t *out_len, char *why, size_t cap) {
    const unsigned char *name = raw;
    size_t len = nlen;
    int utf8 = (flags & 0x800) != 0;
    if (!utf8) {
        for (size_t at = 0; at + 4 <= elen;) {
            const unsigned id = le16(extra + at), size = le16(extra + at + 2);
            if (at + 4 + size > elen) return say(why, cap, "an entry's extra fields run past their end");
            if (id == 0x7075 && size >= 5 && extra[at + 4] == 1 &&
                le32(extra + at + 5) == (uint32_t)mz_crc32(MZ_CRC32_INIT, raw, nlen)) {
                name = extra + at + 9, len = size - 5u, utf8 = 1;
                break;
            }
            at += 4 + size;
        }
    }
    for (size_t i = 0; i < len;) {
        uint32_t v;
        const int l = utf8_at(name + i, len - i, &v);
        if (!l) return say(why, cap, "a name that is not UTF-8");
        if (v >= 0x80 && !utf8) return say(why, cap, "a name that is not ASCII and not marked as UTF-8");
        if (v == 0) return say(why, cap, "a NUL in a name");
        i += (size_t)l;
    }
    if (!(*out = (char *)malloc(len + 1))) return say(why, cap, "out of memory");
    memcpy(*out, name, len);
    (*out)[len] = 0;
    *out_len = len;
    return 1;
}

static int by_local(const void *x, const void *y) {
    const Entry *a = *(const Entry *const *)x, *b = *(const Entry *const *)y;
    return a->local < b->local ? -1 : a->local > b->local;
}
static int by_key(const void *x, const void *y) {
    return strcmp((*(const Entry *const *)x)->key, (*(const Entry *const *)y)->key);
}

/* One entry, from miniz's view of it and from its own headers */
static int check_entry(ModArchive *a, mz_uint i, Entry *e, uint64_t cdir, char *why, size_t cap) {
    mz_zip_archive_file_stat st;
    if (!mz_zip_reader_file_stat(&a->zip, i, &st)) return say(why, cap, "entry %u could not be read", (unsigned)i);
    unsigned char c[46];
    const uint64_t at = cdir + st.m_central_dir_ofs;
    if (!read_exact(a, at, c, sizeof c) || le32(c) != 0x02014b50) return say(why, cap, "entry %u's central header is damaged", (unsigned)i);
    const unsigned flags = le16(c + 8), method = le16(c + 10);
    const size_t nlen = le16(c + 28), elen = le16(c + 30);
    const unsigned disk = le16(c + 34);
    const uint32_t attr = le32(c + 38);
    unsigned char *raw = (unsigned char *)malloc(nlen + elen + 1);
    if (!raw) return say(why, cap, "out of memory");
    if (!read_exact(a, at + 46, raw, nlen + elen)) {
        free(raw);
        return say(why, cap, "entry %u's name could not be read", (unsigned)i);
    }
    size_t len = 0;
    char *name = NULL;
    int ok = entry_name(raw, nlen, flags, raw + nlen, elen, &name, &len, why, cap);
    /* the local header: the same name bytes and method; its data's end */
    unsigned char l[30];
    if (ok && (!read_exact(a, st.m_local_header_ofs, l, sizeof l) || le32(l) != 0x04034b50))
        ok = say(why, cap, "%s: its local header is damaged", name);
    if (ok) {
        const size_t lnlen = le16(l + 26), lelen = le16(l + 28);
        unsigned char *lname = (unsigned char *)malloc(lnlen + 1);
        if (!lname) ok = say(why, cap, "out of memory");
        else if (lnlen != nlen || !read_exact(a, st.m_local_header_ofs + 30, lname, lnlen) || memcmp(lname, raw, nlen))
            ok = say(why, cap, "%s: its local header names another file", name);
        else if (le16(l + 8) != method) ok = say(why, cap, "%s: its local header has another method", name);
        free(lname);
        /* (no sum can wrap: a Zip64 size or offset can be anything up to 2^64-1, and miniz does not hold it to the file) */
        e->local = st.m_local_header_ofs;
        if (ok && (st.m_comp_size > a->length || st.m_uncomp_size > (uint64_t)1 << 62))
            ok = say(why, cap, "%s: claims more data than the archive holds", name);
        else if (ok) {
            const uint64_t data = st.m_local_header_ofs + 30 + lnlen + lelen;   /* (the offset is below cdir: no wrap) */
            if (st.m_local_header_ofs >= cdir || data > cdir || st.m_comp_size > cdir - data)
                ok = say(why, cap, "%s: its data runs into the central directory", name);
            else e->end = data + st.m_comp_size;
        }
    }
    free(raw);
    if (!ok) {
        free(name);
        return 0;
    }
    e->name = name, e->index = i, e->size = st.m_uncomp_size, e->packed = st.m_comp_size;
    const ModArchiveLimits *lim = &a->limits;
    char *key = (char *)malloc(len * 2 + 2);
    if (!key) ok = say(why, cap, "out of memory");
    else if (!check_path(name, len, lim, &e->folder, key, why, cap)) ok = 0;
    else if (disk != 0) ok = say(why, cap, "%s: on another disk", name);
    else if (flags & 0x2061) ok = say(why, cap, "%s: encrypted or a patch", name);
    else if (method != 0 && method != 8) ok = say(why, cap, "%s: compressed with method %u (only stored and deflate)", name, method);
    else if (method == 0 && st.m_comp_size != st.m_uncomp_size) ok = say(why, cap, "%s: stored, with two sizes", name);
    else if ((attr >> 16) && ((attr >> 16) & 0170000) != 0 && ((attr >> 16) & 0170000) != 0100000 &&
             !(((attr >> 16) & 0170000) == 0040000 && e->folder))
        ok = say(why, cap, "%s: a link or a special file", name);
    else if (attr & 0x400) ok = say(why, cap, "%s: a reparse point (a link)", name);
    else if ((attr & 0x10) && !e->folder) ok = say(why, cap, "%s: a folder's attribute on a file", name);
    else if (e->folder && st.m_uncomp_size) ok = say(why, cap, "%s: a folder with data", name);
    else if (st.m_uncomp_size > lim->max_entry) ok = say(why, cap, "%s: unpacks to more than the limit for one file", name);
    else if (st.m_uncomp_size && !st.m_comp_size) ok = say(why, cap, "%s: data from nothing", name);
    else if (st.m_uncomp_size > lim->ratio_floor && st.m_uncomp_size / lim->max_ratio > st.m_comp_size)
        ok = say(why, cap, "%s: compressed more than %u to 1", name, (unsigned)lim->max_ratio);
    if (!ok) {
        free(key);
        free(name);
        e->name = NULL;
        return 0;
    }
    /* the name without a folder's '/' */
    if (e->folder) name[len - 1] = 0;
    e->key = key;
    return 1;
}

static void free_entries(ModArchive *a) {
    for (int i = 0; i < a->count; i++) free(a->entries[i].name), free(a->entries[i].key);
    free(a->entries);
    a->entries = NULL, a->count = 0;
}

static int check_all(ModArchive *a, char *why, size_t cap) {
    if (!one_disk(a, why, cap)) return 0;
    a->zip.m_pRead = read_at;
    a->zip.m_pIO_opaque = a;
    if (!mz_zip_reader_init(&a->zip, a->length, MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY))
        return say(why, cap, "not a zip archive miniz can read (%s)", mz_zip_get_error_string(mz_zip_get_last_error(&a->zip)));
    const mz_uint n = mz_zip_reader_get_num_files(&a->zip);
    /* miniz finds the end record by its signature alone, nearest the end: a fake one in a comment can show it another
       central directory than the record one_disk checked. Both must be the same one */
    if (a->zip.m_central_directory_file_ofs != a->cd_ofs || mz_zip_get_central_dir_size(&a->zip) != a->cd_size || n != a->cd_count ||
        mz_zip_get_archive_file_start_offset(&a->zip) != 0)
        return say(why, cap, "the central directory is not where the end record says");
    if (n > a->limits.max_entries) return say(why, cap, "more than %u entries", (unsigned)a->limits.max_entries);
    const uint64_t cdir = a->zip.m_central_directory_file_ofs;
    a->entries = (Entry *)calloc(n ? n : 1, sizeof *a->entries);
    Entry **order = (Entry **)malloc((n ? n : 1) * sizeof *order);
    if (!a->entries || !order) {
        free(order);
        return say(why, cap, "out of memory");
    }
    uint64_t total = 0;
    int ok = 1;
    for (mz_uint i = 0; ok && i < n; i++) {
        if (!check_entry(a, i, &a->entries[i], cdir, why, cap)) ok = 0;
        else {
            a->count = (int)i + 1;
            total += a->entries[i].size;
            if (total > a->limits.max_total) ok = say(why, cap, "unpacks to more than the limit for a mod");
        }
    }
    /* no two entries' data in one place, none past the central directory (checked per entry) */
    for (mz_uint i = 0; ok && i < n; i++) order[i] = &a->entries[i];
    if (ok) qsort(order, n, sizeof *order, by_local);
    for (mz_uint i = 1; ok && i < n; i++)
        if (order[i - 1]->end > order[i]->local) ok = say(why, cap, "%s and %s overlap", order[i - 1]->name, order[i]->name);
    /* no name twice once case is folded, no file where another entry has a folder */
    if (ok) qsort(order, n, sizeof *order, by_key);
    for (mz_uint i = 1; ok && i < n; i++)
        if (!strcmp(order[i - 1]->key, order[i]->key)) ok = say(why, cap, "two entries named %s", order[i]->name);
    for (mz_uint i = 0; ok && i < n; i++) {
        if (order[i]->folder) continue;
        /* every key after it that starts with it is together after it in this order: one of them that goes on with '/' is inside it */
        const size_t kl = strlen(order[i]->key);
        for (mz_uint j = i + 1; j < n && !strncmp(order[j]->key, order[i]->key, kl); j++)
            if (order[j]->key[kl] == '/') {
                ok = say(why, cap, "%s is a file and a folder", order[i]->name);
                break;
            }
    }
    free(order);
    a->manifest = -1;
    for (int i = 0; ok && i < a->count; i++)
        if (!a->entries[i].folder && !strcmp(a->entries[i].name, "mod.json")) a->manifest = i;
    return ok;
}

void mod_archive_limits_default(ModArchiveLimits *l) {
    l->max_entries = MOD_ARCHIVE_MAX_ENTRIES;
    l->max_total = MOD_ARCHIVE_MAX_TOTAL;
    l->max_entry = MOD_ARCHIVE_MAX_ENTRY;
    l->max_ratio = MOD_ARCHIVE_MAX_RATIO;
    l->ratio_floor = MOD_ARCHIVE_RATIO_FLOOR;
    l->max_name = MOD_ARCHIVE_MAX_NAME;
}

static ModArchive *made(const ModArchiveLimits *limits) {
    ModArchive *a = (ModArchive *)calloc(1, sizeof *a);
    if (!a) return NULL;
    if (limits) a->limits = *limits;
    else mod_archive_limits_default(&a->limits);
    if (!a->limits.max_ratio) a->limits.max_ratio = 1;
    if (a->limits.max_name > MOD_ARCHIVE_MAX_NAME) a->limits.max_name = MOD_ARCHIVE_MAX_NAME;
#ifdef _WIN32
    a->file = INVALID_HANDLE_VALUE;
#else
    a->fd = -1;
#endif
    a->manifest = -1;
    return a;
}

ModArchive *mod_archive_open_memory(const void *data, size_t size, const ModArchiveLimits *limits, char *why, size_t cap) {
    ModArchive *a = made(limits);
    if (!a) return say(why, cap, "out of memory"), NULL;
    a->mem = (const unsigned char *)data;
    a->length = size;
    if (!check_all(a, why, cap)) {
        mod_archive_close(a);
        return NULL;
    }
    return a;
}

#ifdef _WIN32
/* a UTF-8 path as a wide one, malloc'd ('/' turned to '\'; "\\?\" before a whole path, for paths past MAX_PATH) */
static wchar_t *wide_path(const char *path) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof *w);
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, n);
    for (wchar_t *p = w; *p; p++)
        if (*p == L'/') *p = L'\\';
    if (w[0] == L'\\' && w[1] == L'\\') return w;   /* (already \\?\ or a share) */
    const DWORD full = GetFullPathNameW(w, 0, NULL, NULL);
    if (!full) return w;
    wchar_t *f = (wchar_t *)malloc(((size_t)full + 4) * sizeof *f);
    if (!f) return w;
    wcscpy(f, L"\\\\?\\");
    if (!GetFullPathNameW(w, full, f + 4, NULL)) {
        free(f);
        return w;
    }
    free(w);
    return f;
}
#endif

ModArchive *mod_archive_open(const char *path, const ModArchiveLimits *limits, char *why, size_t cap) {
    ModArchive *a = made(limits);
    if (!a) return say(why, cap, "out of memory"), NULL;
#ifdef _WIN32
    wchar_t *w = wide_path(path);
    if (w) a->file = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    LARGE_INTEGER size;
    if (a->file == INVALID_HANDLE_VALUE || GetFileType(a->file) != FILE_TYPE_DISK || !GetFileSizeEx(a->file, &size)) {
        say(why, cap, "the archive could not be opened");
        mod_archive_close(a);
        return NULL;
    }
    a->length = (uint64_t)size.QuadPart;
#else
    struct stat st;
    a->fd = open(path, O_RDONLY | O_CLOEXEC);
    if (a->fd < 0 || fstat(a->fd, &st) || !S_ISREG(st.st_mode)) {
        say(why, cap, "the archive could not be opened (%s)", a->fd < 0 ? strerror(errno) : "not a file");
        mod_archive_close(a);
        return NULL;
    }
    a->length = (uint64_t)st.st_size;
#endif
    if (!check_all(a, why, cap)) {
        mod_archive_close(a);
        return NULL;
    }
    return a;
}

void mod_archive_close(ModArchive *a) {
    if (!a) return;
    if (a->zip.m_pState) mz_zip_reader_end(&a->zip);
    free_entries(a);
#ifdef _WIN32
    if (a->file != INVALID_HANDLE_VALUE) CloseHandle(a->file);
#else
    if (a->fd >= 0) close(a->fd);
#endif
    free(a);
}

int mod_archive_count(const ModArchive *a) { return a->count; }
const char *mod_archive_name(const ModArchive *a, int i) { return i >= 0 && i < a->count ? a->entries[i].name : NULL; }
int mod_archive_is_folder(const ModArchive *a, int i) { return i >= 0 && i < a->count && a->entries[i].folder; }
uint64_t mod_archive_size(const ModArchive *a, int i) { return i >= 0 && i < a->count ? a->entries[i].size : 0; }
int mod_archive_find(const ModArchive *a, const char *name) {
    for (int i = 0; i < a->count; i++)
        if (!strcmp(a->entries[i].name, name)) return i;
    return -1;
}
int mod_archive_has_manifest(const ModArchive *a) { return a->manifest >= 0; }

int mod_archive_is_emulator_mod(const ModArchive *a) {
    if (a->manifest >= 0) return 0;
    for (int i = 0; i < a->count; i++) {
        const char *p = a->entries[i].key;   /* (folded: "romfs" in any case) */
        for (int depth = 0; depth < 4 && *p; depth++) {
            const char *slash = strchr(p, '/');
            const size_t n = slash ? (size_t)(slash - p) : strlen(p);
            /* a folder: a part with more after it, or a folder entry */
            if ((slash || a->entries[i].folder) && n == 5 && (!memcmp(p, "romfs", 5) || !memcmp(p, "exefs", 5))) return 1;
            if (!slash) break;
            p = slash + 1;
        }
    }
    return 0;
}

/* ---- an entry's bytes ---- */

/* An archive's first bytes, by their magic: zip (local header, empty archive, spanned marker), 7z, RAR, tar (ustar) */
static int archive_magic(const unsigned char *b, size_t n) {
    if (n >= 4 && b[0] == 'P' && b[1] == 'K' && ((b[2] == 3 && b[3] == 4) || (b[2] == 5 && b[3] == 6) || (b[2] == 7 && b[3] == 8)))
        return 1;
    if (n >= 6 && !memcmp(b, "7z\xBC\xAF\x27\x1C", 6)) return 1;
    if (n >= 6 && !memcmp(b, "Rar!\x1A\x07", 6)) return 1;
    if (n >= 262 && !memcmp(b + 257, "ustar", 5)) return 1;
    return 0;
}

typedef struct {
    uint64_t want, got;
    unsigned char head[262];
    size_t head_n;
    /* where the bytes go: memory, or a file */
    unsigned char *mem;
#ifdef _WIN32
    HANDLE file;
#else
    int fd;
#endif
    int nested;
} Sink;

static size_t sink_write(void *opaque, mz_uint64 at, const void *buf, size_t n) {
    Sink *s = (Sink *)opaque;
    if (at != s->got || n > s->want - s->got) return 0;   /* (in order, and never past the size the entry claims) */
    if (s->head_n < sizeof s->head) {
        size_t take = sizeof s->head - s->head_n;
        if (take > n) take = n;
        memcpy(s->head + s->head_n, buf, take);
        s->head_n += take;
        if ((s->head_n == sizeof s->head || s->got + n == s->want) && archive_magic(s->head, s->head_n)) {
            s->nested = 1;
            return 0;
        }
    }
    if (s->mem) memcpy(s->mem + at, buf, n);
    else {
        size_t done = 0;
        while (done < n) {
#ifdef _WIN32
            DWORD put = 0;
            const DWORD part = n - done > (1u << 30) ? (1u << 30) : (DWORD)(n - done);
            if (!WriteFile(s->file, (const char *)buf + done, part, &put, NULL) || !put) return 0;
#else
            const ssize_t put = write(s->fd, (const char *)buf + done, n - done);
            if (put < 0 && errno == EINTR) continue;
            if (put <= 0) return 0;
#endif
            done += (size_t)put;
        }
    }
    s->got += n;
    return n;
}

static int extract(ModArchive *a, const Entry *e, Sink *s, char *why, size_t cap) {
    s->want = e->size;
    if (!e->size) return 1;
    if (!mz_zip_reader_extract_to_callback(&a->zip, e->index, sink_write, s, 0) || s->got != e->size) {
        if (s->nested) return say(why, cap, "an archive inside the archive: %s", e->name);
        return say(why, cap, "%s could not be unpacked (%s)", e->name, mz_zip_get_error_string(mz_zip_get_last_error(&a->zip)));
    }
    return 1;
}

int mod_archive_read(ModArchive *a, int i, size_t max, void **data, size_t *size, char *why, size_t cap) {
    *data = NULL, *size = 0;
    if (i < 0 || i >= a->count || a->entries[i].folder) return say(why, cap, "no such file in the archive");
    const Entry *e = &a->entries[i];
    if (e->size > max) return say(why, cap, "%s is larger than %zu bytes", e->name, max);
    Sink s;
    memset(&s, 0, sizeof s);
    if (!(s.mem = (unsigned char *)malloc((size_t)e->size + 1))) return say(why, cap, "out of memory");
    if (!extract(a, e, &s, why, cap)) {
        free(s.mem);
        return 0;
    }
    s.mem[e->size] = 0;   /* (a NUL after the bytes, for text) */
    *data = s.mem, *size = (size_t)e->size;
    return 1;
}

/* ---- SHA-256 (FIPS 180-4), for the cache's key ---- */

typedef ModSha256 Sha256;

static const uint32_t SHA_K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROR(x, n) ((x) >> (n) | (x) << (32 - (n)))
static void sha_block(Sha256 *s, const unsigned char *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        const uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        const uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + SHA_K[i] + w[i];
        const uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
    }
    s->h[0] += a, s->h[1] += b, s->h[2] += c, s->h[3] += d, s->h[4] += e, s->h[5] += f, s->h[6] += g, s->h[7] += h;
}
#undef ROR

static void sha_init(Sha256 *s) {
    static const uint32_t h0[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, h0, sizeof h0);
    s->len = 0, s->n = 0;
}
static void sha_add(Sha256 *s, const unsigned char *p, size_t n) {
    s->len += n;
    while (n) {
        size_t take = 64 - s->n;
        if (take > n) take = n;
        memcpy(s->buf + s->n, p, take);
        s->n += take, p += take, n -= take;
        if (s->n == 64) sha_block(s, s->buf), s->n = 0;
    }
}
static void sha_hex(Sha256 *s, char hex[65]) {
    const uint64_t bits = s->len * 8;
    unsigned char pad = 0x80;
    sha_add(s, &pad, 1);
    pad = 0;
    while (s->n != 56) sha_add(s, &pad, 1);
    unsigned char be[8];
    for (int i = 0; i < 8; i++) be[i] = (unsigned char)(bits >> (56 - 8 * i));
    sha_add(s, be, 8);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", (unsigned)(s->h[i / 4] >> (24 - 8 * (i % 4))) & 0xFF);
}

void mod_sha256_init(ModSha256 *s) { sha_init(s); }
void mod_sha256_add(ModSha256 *s, const void *data, size_t n) { sha_add(s, (const unsigned char *)data, n); }
void mod_sha256_hex(ModSha256 *s, char hex[65]) { sha_hex(s, hex); }

void mod_sha256(const void *data, size_t n, char hex[65]) {
    Sha256 s;
    sha_init(&s);
    sha_add(&s, (const unsigned char *)data, n);
    sha_hex(&s, hex);
}

int mod_archive_sha256(ModArchive *a, char hex[65]) {
    Sha256 s;
    sha_init(&s);
    unsigned char *buf = (unsigned char *)malloc(1 << 16);
    if (!buf) return 0;
    uint64_t at = 0;
    while (at < a->length) {
        const size_t n = a->length - at < (1u << 16) ? (size_t)(a->length - at) : (1u << 16);
        if (read_at(a, at, buf, n) != n) {
            free(buf);
            return 0;
        }
        sha_add(&s, buf, n);
        at += n;
    }
    free(buf);
    sha_hex(&s, hex);
    return 1;
}

/* ---- unpacking ---- */

#ifdef _WIN32
static int is_real_folder(const wchar_t *w) {
    const DWORD at = GetFileAttributesW(w);
    return at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY) && !(at & FILE_ATTRIBUTE_REPARSE_POINT);
}
/* A folder and what it holds, links removed as links (never followed) */
static void remove_tree(const wchar_t *dir) {
    const size_t n = wcslen(dir);
    wchar_t *pat = (wchar_t *)malloc((n + 3) * sizeof *pat);
    if (!pat) return;
    wcscpy(pat, dir);
    wcscpy(pat + n, L"\\*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            wchar_t *p = (wchar_t *)malloc((n + wcslen(fd.cFileName) + 2) * sizeof *p);
            if (!p) continue;
            swprintf(p, n + wcslen(fd.cFileName) + 2, L"%ls\\%ls", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(p);
                else DeleteFileW(p);
            } else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(p);
            else {
                SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(p);
            }
            free(p);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    free(pat);
    RemoveDirectoryW(dir);
}
#else
/* A folder (at, under parent) and what it holds, links removed as links (never followed) */
static void remove_tree_at(int parent, const char *name) {
    const int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        DIR *d = fdopendir(fd);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
                struct stat st;
                if (fstatat(fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW)) continue;
                if (S_ISDIR(st.st_mode)) remove_tree_at(fd, de->d_name);
                else unlinkat(fd, de->d_name, 0);
            }
            closedir(d);   /* (closes fd) */
        } else close(fd);
    }
    unlinkat(parent, name, AT_REMOVEDIR);
}
#endif

/* One entry into the fresh folder. POSIX: root is the fresh folder's descriptor, each part opened under the last with
   O_NOFOLLOW. Windows: root is the fresh folder's wide path */
#ifdef _WIN32
static int unpack_entry(ModArchive *a, const Entry *e, const wchar_t *root, char *why, size_t cap) {
    wchar_t *rel = NULL;
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, e->name, -1, NULL, 0);
    if (n <= 0 || !(rel = (wchar_t *)malloc((wcslen(root) + (size_t)n + 2) * sizeof *rel))) return say(why, cap, "out of memory");
    wcscpy(rel, root);
    wchar_t *tail = rel + wcslen(rel);
    *tail++ = L'\\';
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, e->name, -1, tail, n);
    int ok = 1;
    /* the folders on the way, made here or already made by an earlier entry (and then a folder, not a link) */
    for (wchar_t *p = tail; ok && *p; p++) {
        if (*p != L'/') continue;
        *p = 0;
        if (!CreateDirectoryW(rel, NULL) && !(GetLastError() == ERROR_ALREADY_EXISTS && is_real_folder(rel)))
            ok = say(why, cap, "the folder for %s could not be made", e->name);
        *p = L'\\';
    }
    if (ok && e->folder) {
        if (!CreateDirectoryW(rel, NULL) && !(GetLastError() == ERROR_ALREADY_EXISTS && is_real_folder(rel)))
            ok = say(why, cap, "the folder %s could not be made", e->name);
    } else if (ok) {
        Sink s;
        memset(&s, 0, sizeof s);
        s.file = CreateFileW(rel, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (s.file == INVALID_HANDLE_VALUE) ok = say(why, cap, "%s could not be made (error %lu)", e->name, GetLastError());
        else {
            ok = extract(a, e, &s, why, cap);
            if (ok && !FlushFileBuffers(s.file)) ok = say(why, cap, "%s could not be written", e->name);
            CloseHandle(s.file);
        }
    }
    free(rel);
    return ok;
}
#else
static int unpack_entry(ModArchive *a, const Entry *e, int root, char *why, size_t cap) {
    char *path = strdup(e->name);
    if (!path) return say(why, cap, "out of memory");
    int dir = root, ok = 1;
    char *part = path;
    for (;;) {
        char *slash = strchr(part, '/');
        const int last = !slash;
        if (slash) *slash = 0;
        if (!last || e->folder) {
            if (mkdirat(dir, part, 0755) && errno != EEXIST) ok = say(why, cap, "the folder for %s could not be made (%s)", e->name, strerror(errno));
            const int next = ok ? openat(dir, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
            if (ok && next < 0) ok = say(why, cap, "the folder for %s is not a folder", e->name);
            if (dir != root) close(dir);
            dir = next;
            if (!ok || last) break;
            part = slash + 1;
            continue;
        }
        Sink s;
        memset(&s, 0, sizeof s);
        s.fd = openat(dir, part, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (s.fd < 0) ok = say(why, cap, "%s could not be made (%s)", e->name, strerror(errno));
        else {
            ok = extract(a, e, &s, why, cap);
            if (ok && fsync(s.fd)) ok = say(why, cap, "%s could not be written (%s)", e->name, strerror(errno));
            if (close(s.fd) && ok) ok = say(why, cap, "%s could not be written", e->name);
        }
        break;
    }
    if (dir >= 0 && dir != root) close(dir);
    free(path);
    return ok;
}
#endif

int mod_archive_unpack(ModArchive *a, const char *cache, char *out, size_t out_cap, char *why, size_t cap) {
    char hex[65];
    if (!mod_archive_sha256(a, hex)) return say(why, cap, "the archive could not be read");
    if (!cache || !*cache) return say(why, cap, "no cache folder given");
    /* the cache's path without the separators it ends with, but a root keeps its own ("/", "C:\\") */
    size_t cl = strlen(cache);
    while (cl > 1 && (cache[cl - 1] == '/' || cache[cl - 1] == '\\')) cl--;
    if (cl == 2 && cache[1] == ':' && strlen(cache) > 2) cl = 3;
    const int root = cache[cl - 1] == '/' || cache[cl - 1] == '\\';
    if ((size_t)snprintf(out, out_cap, "%.*s%s%s", (int)cl, cache, root ? "" : "/", hex) >= out_cap)
        return say(why, cap, "the cache's path is too long");
    char tmp_name[96];
#ifdef _WIN32
    static volatile LONG counter;   /* (with the process: a name no other unpack is using; CreateDirectory decides) */
    wchar_t *wcache = NULL, *wfinal = wide_path(out);
    {
        char *c = (char *)malloc(cl + 1);
        if (c) memcpy(c, cache, cl), c[cl] = 0, wcache = wide_path(c);
        free(c);
    }
    if (!wcache || !wfinal || !is_real_folder(wcache)) {
        free(wcache), free(wfinal);
        return say(why, cap, "the cache folder is not there");
    }
    if (is_real_folder(wfinal)) {   /* (unpacked before: the same bytes) */
        free(wcache), free(wfinal);
        return 1;
    }
    wchar_t *wtmp = (wchar_t *)malloc((wcslen(wcache) + 100) * sizeof *wtmp);
    int made_tmp = 0;
    for (int tries = 0; wtmp && tries < 100 && !made_tmp; tries++) {
        snprintf(tmp_name, sizeof tmp_name, ".unpack-%.16s-%lu-%u", hex, (unsigned long)GetCurrentProcessId(),
                 (unsigned)InterlockedIncrement(&counter));
        wcscpy(wtmp, wcache);
        wchar_t *t = wtmp + wcslen(wtmp);
        if (t[-1] != L'\\') *t++ = L'\\';   /* (a drive's root ends with one already; a long path takes no doubled one) */
        for (const char *c = tmp_name; *c; c++) *t++ = (wchar_t)(unsigned char)*c;   /* (ASCII) */
        *t = 0;
        if (CreateDirectoryW(wtmp, NULL)) made_tmp = 1;
        else if (GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    if (!made_tmp) {
        free(wcache), free(wfinal), free(wtmp);
        return say(why, cap, "no fresh folder could be made in the cache");
    }
    int ok = 1;
    for (int i = 0; ok && i < a->count; i++) ok = unpack_entry(a, &a->entries[i], wtmp, why, cap);
    int moved = 0;
    DWORD err = 0;
    /* (a scanner or an indexer can hold a file of the fresh folder for a moment: denied or shared, tried again) */
    for (int tries = 0; ok && !moved && tries < 6; tries++) {
        if (tries) Sleep(50u << tries);
        moved = MoveFileExW(wtmp, wfinal, MOVEFILE_WRITE_THROUGH);
        err = moved ? 0 : GetLastError();
        if (!moved && ((err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION) || is_real_folder(wfinal))) break;
    }
    if (ok && !moved) {
        if (!is_real_folder(wfinal)) ok = say(why, cap, "the unpacked folder could not be put in place (error %lu)", err);
        remove_tree(wtmp);   /* (another unpack of the same package put its folder there first) */
    } else if (!ok) remove_tree(wtmp);
    free(wcache), free(wfinal), free(wtmp);
    return ok;
#else
    static unsigned counter;   /* (with the process and the time: a name no other unpack is using; mkdir decides) */
    char *dir = (char *)malloc(cl + 1);
    if (!dir) return say(why, cap, "out of memory");
    memcpy(dir, cl ? cache : ".", cl ? cl : 1);
    dir[cl ? cl : 1] = 0;
    const int cfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    free(dir);
    if (cfd < 0) return say(why, cap, "the cache folder is not there (%s)", strerror(errno));
    struct stat st;
    if (!fstatat(cfd, hex, &st, AT_SYMLINK_NOFOLLOW)) {
        close(cfd);
        if (S_ISDIR(st.st_mode)) return 1;   /* (unpacked before: the same bytes) */
        return say(why, cap, "%s is in the cache and is not a folder", hex);
    }
    int made_tmp = 0;
    for (int tries = 0; tries < 100 && !made_tmp; tries++) {
        snprintf(tmp_name, sizeof tmp_name, ".unpack-%.16s-%ld-%lx-%u", hex, (long)getpid(), (unsigned long)time(NULL),
                 __atomic_add_fetch(&counter, 1, __ATOMIC_RELAXED));
        if (!mkdirat(cfd, tmp_name, 0755)) made_tmp = 1;
        else if (errno != EEXIST) break;
    }
    if (!made_tmp) {
        close(cfd);
        return say(why, cap, "no fresh folder could be made in the cache (%s)", strerror(errno));
    }
    const int tfd = openat(cfd, tmp_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int ok = tfd >= 0 ? 1 : say(why, cap, "the fresh folder could not be opened");
    for (int i = 0; ok && i < a->count; i++) ok = unpack_entry(a, &a->entries[i], tfd, why, cap);
    if (ok && fsync(tfd)) ok = say(why, cap, "the unpacked folder could not be written (%s)", strerror(errno));
    if (tfd >= 0) close(tfd);
    if (ok && renameat(cfd, tmp_name, cfd, hex)) {
        /* (another unpack of the same package put its folder there first: ENOTEMPTY or EEXIST) */
        if (fstatat(cfd, hex, &st, AT_SYMLINK_NOFOLLOW) || !S_ISDIR(st.st_mode))
            ok = say(why, cap, "the unpacked folder could not be put in place (%s)", strerror(errno));
        remove_tree_at(cfd, tmp_name);
    } else if (!ok) remove_tree_at(cfd, tmp_name);
    if (ok) fsync(cfd);
    close(cfd);
    return ok;
#endif
}

int mod_archive_sweep(const char *cache, unsigned min_age) {
    int removed = 0;
#ifdef _WIN32
    wchar_t *wcache = wide_path(cache);
    if (!wcache) return 0;
    const size_t n = wcslen(wcache);
    wchar_t *pat = (wchar_t *)malloc((n + 16) * sizeof *pat);
    if (!pat) {
        free(wcache);
        return 0;
    }
    swprintf(pat, n + 16, L"%ls\\.unpack-*", wcache);
    FILETIME now_ft;
    GetSystemTimeAsFileTime(&now_ft);
    const uint64_t now = (uint64_t)now_ft.dwHighDateTime << 32 | now_ft.dwLowDateTime;   /* (100 ns since 1601) */
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            const uint64_t at = (uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime;
            if (at > now || now - at < (uint64_t)min_age * 10000000ull) continue;
            const size_t pn = n + wcslen(fd.cFileName) + 2;
            wchar_t *p = (wchar_t *)malloc(pn * sizeof *p);
            if (!p) continue;
            swprintf(p, pn, L"%ls\\%ls", wcache, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryW(p);
            else remove_tree(p);
            removed++;
            free(p);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    free(pat), free(wcache);
#else
    const int cfd = open(cache, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (cfd < 0) return 0;
    const int dfd = dup(cfd);
    DIR *d = dfd >= 0 ? fdopendir(dfd) : NULL;
    if (!d && dfd >= 0) close(dfd);
    const time_t now = time(NULL);
    struct dirent *de;
    while (d && (de = readdir(d))) {
        if (strncmp(de->d_name, ".unpack-", 8)) continue;
        struct stat st;
        if (fstatat(cfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW)) continue;
        if (st.st_mtime > now || (uint64_t)(now - st.st_mtime) < min_age) continue;
        if (S_ISDIR(st.st_mode)) remove_tree_at(cfd, de->d_name);
        else unlinkat(cfd, de->d_name, 0);
        removed++;
    }
    if (d) closedir(d);
    close(cfd);
#endif
    return removed;
}
