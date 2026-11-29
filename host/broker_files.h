/* (longshot) The Windows file service's rules (BROKER_FILE), as plain C with no system call: the request's framing, the
   roots the confined game may reach and what it may do in each, and the checks on a path before and after the builder opens
   it (the builder serves them: build_core::files_rules, a port of these, and build_core::files_windows, which opens;
   host/hos_file_windows.c is the confined game's side and frames its requests with this header;
   docs/dev/reference/sandbox.md#windows says what they mean for a player). tests/test_broker_files.py builds this header
   alone on the host and gives it hostile paths and malformed requests.

   Why: the confined game (an AppContainer) is given no ACL on the player's folders at all. It opens a file natively first
   (a cache under %LOCALAPPDATA% that keeps its grant, a drive with no permissions); when Windows refuses it
   (ERROR_ACCESS_DENIED), it asks the builder, which opens the file as the player, checks what it opened, and duplicates the
   handle into the game with no more access than the request's and the root's allow. Reads and writes on that handle are
   the game's own, at full speed: only the open goes through the broker.

   A request (the payload of a BROKER_FILE frame, little-endian), exactly 24 bytes and the paths:
     u8  op      (BFILE_OPEN ... BFILE_LIST)
     u8  0, u16 0
     u32 access  (CreateFileW's dwDesiredAccess; RENAME: 1 to replace an existing file)
     u32 share   (dwShareMode)
     u32 disp    (dwCreationDisposition: 1..5)
     u32 flags   (dwFlagsAndAttributes)
     u16 path's bytes, u16 path2's bytes (RENAME's target; 0 otherwise), then the paths: UTF-8, absolute, no NUL
   Its reply's data after the frame's result: u32 the Win32 error the game's call sets (0 for none: ERROR_ALREADY_EXISTS
   after an open that found the file), then OPEN and LIST: u64 the handle's value in the game's process; STAT: u32 the
   attributes, u64 created, accessed, written (FILETIMEs), u64 the size. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "broker_frame.h"
#include "sandbox_win_plan.h"

enum {
    BFILE_OPEN = 1,     /* CreateFileW: a handle */
    BFILE_STAT = 2,     /* GetFileAttributesExW: what it is */
    BFILE_MKDIR = 3,    /* CreateDirectoryW */
    BFILE_DELETE = 4,   /* DeleteFileW: a file, never a folder */
    BFILE_RMDIR = 5,    /* RemoveDirectoryW: an empty folder */
    BFILE_RENAME = 6,   /* MoveFileExW within the roots (access 1: MOVEFILE_REPLACE_EXISTING) */
    BFILE_LIST = 7,     /* a folder's handle, opened to list it only (FindFirstFileExW's, on the game's side) */
    BFILE_OP_LAST = BFILE_LIST,
};
#define BFILE_HEAD 24u
#define BFILE_PATH_BYTES 4096u   /* (a path's UTF-8: HOS_PATH_CAP) */

typedef struct {
    uint8_t op;
    uint32_t access, share, disp, flags;
    char path[BFILE_PATH_BYTES + 1], path2[BFILE_PATH_BYTES + 1];
} BfileReq;

static inline void bfile_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static inline uint16_t bfile_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* a request into out (cap): its bytes, 0 when it does not fit or a path is too long */
static inline size_t bfile_req_put(uint8_t *out, size_t cap, const BfileReq *r) {
    const size_t a = strlen(r->path), b = strlen(r->path2);
    if (a > BFILE_PATH_BYTES || b > BFILE_PATH_BYTES || BFILE_HEAD + a + b > cap || BFILE_HEAD + a + b > BROKER_PAYLOAD_MAX) return 0;
    memset(out, 0, BFILE_HEAD);
    out[0] = r->op;
    broker_put32(out + 4, r->access), broker_put32(out + 8, r->share), broker_put32(out + 12, r->disp), broker_put32(out + 16, r->flags);
    bfile_put16(out + 20, (uint16_t)a), bfile_put16(out + 22, (uint16_t)b);
    memcpy(out + BFILE_HEAD, r->path, a), memcpy(out + BFILE_HEAD + a, r->path2, b);
    return BFILE_HEAD + a + b;
}
/* a payload (n bytes) into r: 1, or 0 when it breaks the form above (the broker answers BROKER_E_FRAME and drops the
   channel): an unknown op, a reserved byte set, lengths that are not what came, an empty path, a NUL in one, a second path
   where the op takes none or none where RENAME needs one */
static inline int bfile_req_parse(const uint8_t *p, size_t n, BfileReq *r) {
    memset(r, 0, sizeof *r);
    if (!p || n < BFILE_HEAD || p[1] || p[2] || p[3]) return 0;
    r->op = p[0];
    if (r->op < BFILE_OPEN || r->op > BFILE_OP_LAST) return 0;
    r->access = broker_le32(p + 4), r->share = broker_le32(p + 8), r->disp = broker_le32(p + 12), r->flags = broker_le32(p + 16);
    const size_t a = bfile_le16(p + 20), b = bfile_le16(p + 22);
    if (!a || a > BFILE_PATH_BYTES || b > BFILE_PATH_BYTES || BFILE_HEAD + a + b != n) return 0;
    if ((r->op == BFILE_RENAME) != (b != 0)) return 0;
    if (memchr(p + BFILE_HEAD, 0, a + b)) return 0;
    memcpy(r->path, p + BFILE_HEAD, a), memcpy(r->path2, p + BFILE_HEAD + a, b);
    return 1;
}

/* ---- paths ----
   The broker's form is the plan's (sbxw_path_norm: a drive's whole path, '\' only, no "." or "..", no ':' past the drive's,
   no name ending in '.' or ' '), and also a share's, "\\server\share\..." (a mapped drive is a drive already): the broker
   reaches a share as the player, so a profile's saves there work confined. Refused besides: a part that is a DOS device's
   name (CON, NUL, COM1, LPT1..., with any extension: Windows opens the device for "C:\saves\nul.txt"), a "\\?\" device
   path other than a drive's or UNC's, and a "\\.\" one */
static inline int bfile_device_name(const char *part, size_t m) {
    static const char *const names[] = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"};
    size_t stem = 0;
    while (stem < m && part[stem] != '.') stem++;
    while (stem && part[stem - 1] == ' ') stem--;   /* ("nul .txt" is NUL too) */
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        const size_t k = strlen(names[i]);
        size_t j = 0;
        if (stem != k) continue;
        while (j < k && sbxw_fold(part[j]) == names[i][j]) j++;
        if (j == k) return 1;
    }
    if (stem < 4 || stem > 5) return 0;
    const char a = sbxw_fold(part[0]), b = sbxw_fold(part[1]), c = sbxw_fold(part[2]);
    if (!((a == 'C' && b == 'O' && c == 'M') || (a == 'L' && b == 'P' && c == 'T'))) return 0;
    /* (COM0..9, and the superscript digits Windows takes too: UTF-8 C2 B9, C2 B2, C2 B3) */
    if (stem == 4) return part[3] >= '0' && part[3] <= '9';
    return (unsigned char)part[3] == 0xc2 && ((unsigned char)part[4] == 0xb9 || (unsigned char)part[4] == 0xb2 || (unsigned char)part[4] == 0xb3);
}
/* p in the broker's form into out: 1, or 0 when refused (above) */
static inline int bfile_norm(const char *p, char *out, size_t cap) {
    if (!p || !cap) return 0;
    if (!strncmp(p, "\\\\?\\UNC\\", 8) || !strncmp(p, "//?/UNC/", 8)) {   /* (\\?\UNC\server\share: \\server\share) */
        char tmp[SBXW_PATH_MAX + 2];
        if (strlen(p + 8) + 2 >= sizeof tmp) return 0;
        tmp[0] = tmp[1] = '\\';
        strcpy(tmp + 2, p + 8);
        return bfile_norm(tmp, out, cap);
    }
    if (!strncmp(p, "\\\\.\\", 4) || !strncmp(p, "//./", 4)) return 0;
    size_t k = 0, i = 0;
    int unc = 0;
    if ((p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/') && p[2] != '?') {
        /* (a share: \\server\share and then the path; its server's and share's names plain) */
        unc = 1;
        const size_t n = strlen(p);
        if (n >= cap || n >= SBXW_PATH_MAX) return 0;
        out[k++] = '\\', out[k++] = '\\';
        int parts = 0;
        for (i = 2; i < n; i++) {
            char c = p[i] == '/' ? '\\' : p[i];
            const unsigned char u = (unsigned char)c;
            if (u < 0x20 || c == '"' || c == '<' || c == '>' || c == '|' || c == '*' || c == '?' || c == ':') return 0;
            if (c == '\\') {
                if (out[k - 1] == '\\') continue;
                if (++parts == 2) break;   /* (the rest is the path below the share) */
            }
            out[k++] = c;
        }
        if (k < 5 || parts < 1) return 0;
        while (k > 2 && out[k - 1] == '\\') k--;
        out[k] = 0;
        if (!strchr(out + 2, '\\')) return 0;   /* (a server alone: no share) */
        /* (the rest, as a drive's path: "X:" put before it to reuse sbxw_path_norm's checks, then dropped) */
        char rest[SBXW_PATH_MAX + 4], nrest[SBXW_PATH_MAX + 4];
        if (snprintf(rest, sizeof rest, "X:\\%s", i < n ? p + i + 1 : "") >= (int)sizeof rest) return 0;
        if (!sbxw_path_norm(rest, nrest, sizeof nrest)) return 0;
        if (k + strlen(nrest + 2) + 1 > cap) return 0;
        if (nrest[3]) strcpy(out + k, nrest + 2);
    } else if (!sbxw_path_norm(p, out, cap)) {
        return 0;
    }
    /* (no device's name, nor a server's or share's part that is one) */
    for (const char *s = out + (unc ? 2 : 3); *s;) {
        const size_t m = strcspn(s, "\\");
        if (m && bfile_device_name(s, m)) return 0;
        s += m;
        if (*s) s++;
    }
    return 1;
}
/* a path GetFinalPathNameByHandleW gave (VOLUME_NAME_DOS: "\\?\C:\..." or "\\?\UNC\server\share\...") in the broker's form */
static inline int bfile_final_form(const char *final_path, char *out, size_t cap) {
    if (!final_path || strncmp(final_path, "\\\\?\\", 4)) return 0;
    return bfile_norm(final_path, out, cap);
}
/* whether a (in the broker's form) is b or under it; a share's root holds what is below it */
static inline int bfile_under(const char *a, const char *b) {
    size_t i = 0;
    for (; b[i]; i++)
        if (sbxw_fold(a[i]) != sbxw_fold(b[i])) return 0;
    return a[i] == 0 || a[i] == '\\' || (i == 3 && b[1] == ':' && b[2] == '\\');
}

/* ---- the roots ----
   What the confined game may reach through the broker, each a folder (a tree) or one file, from the sandbox's plan
   (host/sandbox_win_plan.h sbxw_plan, its grants marked brokered): SBXW_READ a tree read and listed; SBXW_WRITE a tree
   read, written, made, removed and renamed in; SBXW_FILE_RW one file read and written in place (made when missing, never
   deleted or renamed); SBXW_FILE_READ one file, or a folder itself, read or listed (not what it holds). Each root's path is
   also kept as the broker found it (`real`: GetFinalPathNameByHandleW's, links followed) for the check after an open. */
#define BFILE_ROOTS_MAX 48
typedef struct {
    char path[SBXW_PATH_MAX], real[SBXW_PATH_MAX];
    int access;
} BfileRoot;
typedef struct {
    BfileRoot r[BFILE_ROOTS_MAX];
    int n;
} BfileRoots;
static inline int bfile_root_add(BfileRoots *rs, const char *path, const char *real, int access) {
    if (rs->n >= BFILE_ROOTS_MAX || !sbxw_access_name(access)) return 0;
    BfileRoot *r = &rs->r[rs->n];
    if (!bfile_norm(path, r->path, sizeof r->path) || !bfile_norm(real ? real : path, r->real, sizeof r->real)) return 0;
    if (strlen(r->path) <= 3) return 0;   /* (never a drive's root) */
    r->access = access;
    rs->n++;
    return 1;
}
/* the root a (normalised) path is in: the longest that holds it, so a game folder's cache\ (written) wins over the game
   folder (read). -1 none */
static inline int bfile_root_of(const BfileRoots *rs, const char *norm) {
    int best = -1;
    size_t best_n = 0;
    for (int i = 0; i < rs->n; i++) {
        const BfileRoot *r = &rs->r[i];
        const size_t k = strlen(r->path);
        const int file = sbxw_access_is_file(r->access);
        if (file ? !(bfile_under(norm, r->path) && bfile_under(r->path, norm)) : !bfile_under(norm, r->path)) continue;
        if (k > best_n) best = i, best_n = k;
    }
    return best;
}

/* ---- what a request may do ----
   The access bits (winnt.h's, spelled here): what an open of a read root may ask, and what one of a write root may. Never
   WRITE_DAC, WRITE_OWNER, ACCESS_SYSTEM_SECURITY, MAXIMUM_ALLOWED or GENERIC_ALL; never FILE_EXECUTE (nothing the game runs
   is opened this way: its program folder keeps its ACL) */
#define BFILE_READ_SET 0x00120089u   /* FILE_READ_DATA (LIST_DIRECTORY), FILE_READ_EA, FILE_READ_ATTRIBUTES, READ_CONTROL, SYNCHRONIZE */
#define BFILE_WRITE_SET 0x0013019fu  /* that, FILE_WRITE_DATA (ADD_FILE), FILE_APPEND_DATA (ADD_SUBDIRECTORY), FILE_WRITE_EA,
                                        FILE_WRITE_ATTRIBUTES, DELETE */
#define BFILE_DIR_SET 0x00100081u    /* a folder's handle given: FILE_LIST_DIRECTORY, FILE_READ_ATTRIBUTES, SYNCHRONIZE */
#define BFILE_ACCESS_DELETE 0x00010000u
/* GENERIC_* made the file's own bits; 0 with *ok 0 when the request asks for what is never given */
static inline uint32_t bfile_access_map(uint32_t a, int *ok) {
    *ok = 1;
    if (a & (0x10000000u | 0x02000000u | 0x01000000u | 0x00040000u | 0x00080000u)) return *ok = 0, 0;   /* (ALL, MAXIMUM, SACL, DAC, OWNER) */
    uint32_t m = a & 0x0000ffffu & ~0x20u;   /* (the specific bits, FILE_EXECUTE dropped: CRT's open asks for none) */
    m |= a & 0x001f0000u & ~0x000c0000u;     /* (DELETE, READ_CONTROL, SYNCHRONIZE) */
    if (a & 0x80000000u) m |= 0x00120089u;   /* GENERIC_READ */
    if (a & 0x40000000u) m |= 0x00120116u;   /* GENERIC_WRITE */
    if (a & 0x20000000u) m |= 0x00120080u;   /* GENERIC_EXECUTE, without FILE_EXECUTE */
    if (m & ~BFILE_WRITE_SET) return *ok = 0, 0;
    return m | 0x00100000u;   /* (SYNCHRONIZE: CreateFileW adds it) */
}
/* the flags (dwFlagsAndAttributes) the broker passes on: the plain attributes and these flags; another is refused, and
   FILE_FLAG_OPEN_REPARSE_POINT is the broker's own (it always opens a link itself, never what it points to) */
#define BFILE_ATTRS_OK 0x000001a7u   /* READONLY, HIDDEN, SYSTEM, ARCHIVE, NORMAL, TEMPORARY */
#define BFILE_FLAGS_OK 0xfe200000u   /* WRITE_THROUGH, OVERLAPPED, NO_BUFFERING, RANDOM_ACCESS, SEQUENTIAL_SCAN, DELETE_ON_CLOSE,
                                        BACKUP_SEMANTICS (a folder's open: the broker holds no backup privilege), OPEN_REPARSE_POINT */
#define BFILE_DELETE_ON_CLOSE 0x04000000u
#define BFILE_OPEN_REPARSE_POINT 0x00200000u
enum { BFILE_CREATE_NEW = 1, BFILE_CREATE_ALWAYS = 2, BFILE_OPEN_EXISTING = 3, BFILE_OPEN_ALWAYS = 4, BFILE_TRUNCATE_EXISTING = 5 };

/* The decision on a parsed request: BROKER_OK with *root (and *root2, RENAME's target's) and *access (what an OPEN's handle
   carries, the request's mapped), else BROKER_E_POLICY (Windows' ERROR_ACCESS_DENIED for the game) or BROKER_E_FRAME (a
   request no Windows call makes: ERROR_INVALID_PARAMETER). norm/norm2: the paths in the broker's form */
static inline int bfile_decide(const BfileRoots *rs, const BfileReq *q, char *norm, char *norm2, size_t cap, int *root, int *root2,
                               uint32_t *access) {
    *root = *root2 = -1, *access = 0;
    if (!bfile_norm(q->path, norm, cap)) return BROKER_E_POLICY;
    if ((*root = bfile_root_of(rs, norm)) < 0) return BROKER_E_POLICY;
    const int ra = rs->r[*root].access;
    const int writes = ra == SBXW_WRITE, file_rw = ra == SBXW_FILE_RW;
    const int is_root = bfile_under(rs->r[*root].path, norm);   /* (the root itself: never made, removed or renamed) */
    switch (q->op) {
    case BFILE_OPEN: {
        int ok = 0;
        const uint32_t m = bfile_access_map(q->access, &ok);
        if (!ok || q->disp < BFILE_CREATE_NEW || q->disp > BFILE_TRUNCATE_EXISTING || (q->share & ~7u)) return BROKER_E_FRAME;
        if ((q->flags & 0xffffu & ~BFILE_ATTRS_OK) || (q->flags & 0xffff0000u & ~BFILE_FLAGS_OK)) return BROKER_E_FRAME;
        const int changes = (m & ~BFILE_READ_SET) || q->disp != BFILE_OPEN_EXISTING || (q->flags & BFILE_DELETE_ON_CLOSE);
        if (changes && !writes && !file_rw) return BROKER_E_POLICY;
        if (file_rw && ((m & BFILE_ACCESS_DELETE) || (q->flags & BFILE_DELETE_ON_CLOSE))) return BROKER_E_POLICY;
        if (writes && is_root && ((m & BFILE_ACCESS_DELETE) || (q->flags & BFILE_DELETE_ON_CLOSE) || q->disp == BFILE_CREATE_NEW)) return BROKER_E_POLICY;
        *access = m;
        return BROKER_OK;
    }
    case BFILE_STAT:
    case BFILE_LIST:
        return BROKER_OK;   /* (any root: a read is all it is) */
    case BFILE_MKDIR:
    case BFILE_DELETE:
    case BFILE_RMDIR:
        return writes && !is_root ? BROKER_OK : BROKER_E_POLICY;
    case BFILE_RENAME:
        if (q->access > 1 || !writes || is_root) return BROKER_E_POLICY;
        if (!bfile_norm(q->path2, norm2, cap) || (*root2 = bfile_root_of(rs, norm2)) < 0) return BROKER_E_POLICY;
        if (rs->r[*root2].access != SBXW_WRITE || bfile_under(rs->r[*root2].path, norm2)) return BROKER_E_POLICY;
        return BROKER_OK;
    }
    return BROKER_E_FRAME;
}
/* the check after the open: what was opened (GetFinalPathNameByHandleW's path, in the broker's form) is under its root's
   real path (a link or a junction on the way that left the root is refused), and a file root's is that file */
static inline int bfile_final_ok(const BfileRoot *r, const char *final_norm) {
    if (!final_norm || !*final_norm) return 0;
    if (sbxw_access_is_file(r->access)) return bfile_under(final_norm, r->real) && bfile_under(r->real, final_norm);
    return bfile_under(final_norm, r->real);
}
/* the leaf of a path in the broker's form (after its last '\'), and its parent's length: 0 for a root with no parent */
static inline size_t bfile_parent_len(const char *norm) {
    const char *last = strrchr(norm, '\\');
    if (!last) return 0;
    const size_t k = (size_t)(last - norm);
    return k == 2 && norm[1] == ':' ? 3 : k;   /* ("C:\x"'s parent is "C:\") */
}

/* ---- the rate ----
   A token bucket per channel: BFILE_BURST requests at once, BFILE_PER_S more each second. Past it the broker answers
   BROKER_E_BUSY at once (the game's side waits a little and asks again): a confined game that asks in a loop takes only
   that much of the broker. The game's own opens are far fewer: its caches under %LOCALAPPDATA% keep their grants */
#define BFILE_BURST 4096.0
#define BFILE_PER_S 2000.0
typedef struct {
    double tokens;
    uint64_t at_ms;
    int started;
} BfileRate;
static inline int bfile_rate_take(BfileRate *r, uint64_t now_ms) {
    if (!r->started) r->started = 1, r->tokens = BFILE_BURST, r->at_ms = now_ms;
    if (now_ms > r->at_ms) {
        r->tokens += (double)(now_ms - r->at_ms) * (BFILE_PER_S / 1000.0);
        if (r->tokens > BFILE_BURST) r->tokens = BFILE_BURST;
        r->at_ms = now_ms;
    }
    if (r->tokens < 1.0) return 0;
    r->tokens -= 1.0;
    return 1;
}

/* ---- the game's side: a FindFirstFileExW pattern ----
   '*' any run, '?' one character, by NTFS's ASCII case folding (what the game's own patterns use: "*", "*.json") */
static inline int bfile_match(const char *pat, const char *name) {
    if (!*pat) return !*name;
    if (*pat == '*') {
        while (*pat == '*') pat++;
        if (!*pat) return 1;
        for (; *name; name++)
            if (bfile_match(pat, name)) return 1;
        return 0;
    }
    if (!*name) return 0;
    if (*pat == '?' || sbxw_fold(*pat) == sbxw_fold(*name)) return bfile_match(pat + 1, name + 1);
    return 0;
}
