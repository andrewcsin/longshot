/* A mod's package (`<owner>.<name>_<version>.lsmod`) or an emulator mod's plain `.zip`, read and unpacked with every check
   of the Modding API spec's section 5.5 (host/mod_archive.c). miniz (third_party/miniz) finds the entries and inflates
   them; everything that decides what an archive may hold is here.

   An archive is checked whole when it is opened, before anything is unpacked, and refused with the reason when:

     - it is not a zip, it spans several disks, it has two end of central directory records whose comments both end the
       file, miniz's central directory is not the one the end record this file checked names, or it holds more entries
       than the limit;
     - an entry is encrypted, a patch, or compressed with a method other than stored (0) or deflate (8); a stored entry's
       two sizes differ;
     - a name is not UTF-8: bit 11 of its flags says UTF-8, or Info-ZIP's Unicode Path extra field (0x7075, with the CRC
       of the name it stands for) gives it; otherwise only ASCII is taken;
     - a name is absolute (/...), has a drive letter or any ':', a backslash, a part that is empty, "." or "..", a NUL or
       control character (below 0x20, 0x7F), a character Windows refuses in a name (< > " | ? *), a part that ends with a dot
       or a space, a part that is a Windows device name (CON, PRN, AUX, NUL, COM0-9, LPT0-9, CONIN$, CONOUT$, with any
       extension), a part like a Windows 8.3 short name (a stem ending in '~' and digits, PROGRA~1), a combining mark or a conjoining Hangul jamo (so a name cannot be one written in another normal form),
       or is longer than the limit (255 bytes a part);
     - an entry is a link or any other special file (a Unix mode that is not a file or a folder, a Windows reparse point),
       or claims to be a folder without ending in '/', or is a folder with data;
     - two names are the same when case is folded (ASCII, Latin-1, Latin Extended-A, Greek, Cyrillic and full-width
       Latin letters), or a file's name is another entry's folder. This folding is narrower than NTFS's upcase table
       and APFS's: two names in another script that differ only by case pass here and are one file there. That fails
       safe: the second file's exclusive creation finds the first one and the whole unpack is refused, so nothing is
       overwritten; it only refuses later than a check here would;
     - an entry's local header does not match its central one (name bytes, method), it claims more compressed bytes than
       the archive has (a Zip64 size can say anything up to 2^64-1, and miniz does not hold it to the file), its data
       overlaps the next entry's (sorted by local header offset) or runs into the central directory;
     - an entry, or all of them together, unpacks to more than the limits, or an entry larger than ratio_floor unpacks to
       more than max_ratio times its compressed size;
     - an entry is an archive itself, by its name (.zip, .lsmod, .7z, .rar, .tar and its compressed forms, .jar) or, when
       it is unpacked, by its first bytes (zip, 7z, RAR, tar).

   Unpacked once into a cache keyed by the package's SHA-256: into a fresh folder beside the cache's entries
   (`<cache>/.unpack-...`, made with exclusive creation), each file created new, never through a link (O_EXCL | O_NOFOLLOW
   under an openat walk on POSIX; CREATE_NEW with FILE_FLAG_OPEN_REPARSE_POINT on Windows), flushed, then the folder is
   renamed to `<cache>/<sha256>`. A package unpacked before is found there and not unpacked again; anything that fails
   removes the fresh folder. The package itself is never changed.

   Plain C, no game state and no globals: the launcher can call the same code (a small C ABI: an opaque handle, UTF-8
   strings, sizes as uint64_t). Paths are UTF-8 on both systems; / and \ separate folders in the paths given here.
   Tests: tests/test_mod_archive.py (crafted zips, made with Python's zipfile and patched by hand). */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t max_entries;   /* entries in the central directory, folders included */
    uint64_t max_total;     /* bytes all entries unpack to together */
    uint64_t max_entry;     /* bytes one entry unpacks to */
    uint32_t max_ratio;     /* an entry's unpacked size over its compressed size, */
    uint64_t ratio_floor;   /* checked for entries larger than this */
    uint32_t max_name;      /* bytes of an entry's name */
} ModArchiveLimits;

enum {
    MOD_ARCHIVE_MAX_ENTRIES = 50000,
    MOD_ARCHIVE_MAX_RATIO = 200,                 /* (deflate's own limit is about 1032) */
    MOD_ARCHIVE_MAX_NAME = 1024,
    MOD_ARCHIVE_MAX_PART = 255,                  /* bytes of one part of a name: what NTFS and ext4 take */
    MOD_ARCHIVE_WHY = 256                        /* a reason's buffer that holds every reason given here */
};
#define MOD_ARCHIVE_MAX_TOTAL (16ull << 30)      /* 16 GiB unpacked */
#define MOD_ARCHIVE_MAX_ENTRY (4ull << 30)       /* 4 GiB one entry */
#define MOD_ARCHIVE_RATIO_FLOOR (1ull << 20)     /* entries up to 1 MiB unpacked are not held to the ratio */

typedef struct ModArchive ModArchive;

void mod_archive_limits_default(ModArchiveLimits *limits);

/* The archive at path (UTF-8), checked whole: an archive, or NULL with why (limits NULL: the defaults) */
ModArchive *mod_archive_open(const char *path, const ModArchiveLimits *limits, char *why, size_t why_cap);
/* The same over bytes in memory, which must outlive the archive (the fuzzer's and the tests' way in) */
ModArchive *mod_archive_open_memory(const void *data, size_t size, const ModArchiveLimits *limits, char *why, size_t why_cap);
void mod_archive_close(ModArchive *a);

/* The entries, in the central directory's order. A name is the checked UTF-8 name with '/' between parts and without a
   folder's trailing '/' */
int mod_archive_count(const ModArchive *a);
const char *mod_archive_name(const ModArchive *a, int i);
int mod_archive_is_folder(const ModArchive *a, int i);
uint64_t mod_archive_size(const ModArchive *a, int i);
/* An entry by its name, exactly (bytes): its index, or -1 */
int mod_archive_find(const ModArchive *a, const char *name);
/* 1 when mod.json is at the archive's root: a package; else 0 */
int mod_archive_has_manifest(const ModArchive *a);
/* 1 when there is no mod.json and a folder named romfs or exefs is one to four levels below the root (an emulator mod's
   layout, docs/dev/reference/mods.md); else 0 */
int mod_archive_is_emulator_mod(const ModArchive *a);

/* An entry's bytes, malloc'd, when it unpacks to at most max bytes (mod.json): 1, or 0 with why */
int mod_archive_read(ModArchive *a, int i, size_t max, void **data, size_t *size, char *why, size_t why_cap);
/* The SHA-256 of the archive's bytes, as 64 lowercase hex digits and a NUL: 1, or 0 when it could not be read */
int mod_archive_sha256(ModArchive *a, char hex[65]);
/* (longshot) The SHA-256 of n bytes, the same way: a system mod's files (host/modapi/system.c) */
void mod_sha256(const void *data, size_t n, char hex[65]);
/* (longshot) The same over bytes given in parts: init, add each, then hex (once; the state is used up). A mod's code hash
   (host/mods.c code_hash) */
typedef struct {
    uint32_t h[8];
    uint64_t len;
    unsigned char buf[64];
    size_t n;
} ModSha256;
void mod_sha256_init(ModSha256 *s);
void mod_sha256_add(ModSha256 *s, const void *data, size_t n);
void mod_sha256_hex(ModSha256 *s, char hex[65]);
/* Every entry unpacked into <cache>/<sha256> (cache: an existing folder, UTF-8). out: that folder's path. 1 when it holds
   the package (unpacked now, or before), or 0 with why and nothing left behind */
int mod_archive_unpack(ModArchive *a, const char *cache, char *out, size_t out_cap, char *why, size_t why_cap);
/* The fresh folders an unpack left in cache (`.unpack-*`: a run stopped in the middle of one) removed, when they were last
   written at least min_age seconds ago (younger ones may be another run's unpack, going on now). Links are removed as links,
   never followed. Returns how many were removed */
int mod_archive_sweep(const char *cache, unsigned min_age);

#ifdef __cplusplus
}
#endif
