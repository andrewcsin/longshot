/* (longshot, Windows) The broker's file service (BROKER_FILE; its rules are host/broker_files.h's, plain C and tested
   alone): the confined game's open, stat, list, make, remove or rename of a path under one of the sandbox's roots, done here
   as the player and handed back as a handle duplicated into the game's process, with no ACL changed on the player's folders.

   How a path is reached, so that nothing the confined game does between the check and the open can move it out of its root:
   - the path is checked as text first (bfile_decide: its root, the op and the access that root allows);
   - its parent folder is opened (links followed: a root may itself be a junction, as a game folder moved to another drive)
     and that parent's final path (GetFinalPathNameByHandleW) must be under its root's real one (or be a file root's own
     folder); a link on the way that leaves the root is refused there;
   - the leaf is opened relative to that parent's handle (NtCreateFile with RootDirectory, FILE_OPEN_REPARSE_POINT): a
     junction or a symbolic link swapped in after the check is opened as itself, never followed, and is refused (only a
     delete or a rename takes the link itself, which is in the root); a rename's target is reached the same way, the rename
     done by handle (FileRenameInfo, its RootDirectory the target's parent);
   - what was opened is checked again (its final path under its root's real one) before its handle is given;
   - the handle given carries no more than the request's access (and a folder's only what listing it takes); never
     WRITE_DAC, WRITE_OWNER or FILE_EXECUTE.
   A request this service cannot parse is answered BROKER_E_FRAME and the channel is dropped (host/broker_windows.c). */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winternl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "broker_files.h"
#include "broker_files_windows.h"

static BfileRoots roots;

typedef NTSTATUS(NTAPI *NtCreateFileFn)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG,
                                        ULONG, ULONG, PVOID, ULONG);
typedef ULONG(NTAPI *StatusToErrorFn)(NTSTATUS);
static NtCreateFileFn nt_create;
static StatusToErrorFn nt_error;
static int nt_ready(void) {
    if (nt_create && nt_error) return 1;
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    nt_create = nt ? (NtCreateFileFn)(void *)GetProcAddress(nt, "NtCreateFile") : NULL;
    nt_error = nt ? (StatusToErrorFn)(void *)GetProcAddress(nt, "RtlNtStatusToDosError") : NULL;
    return nt_create && nt_error;
}

static wchar_t *wide(const char *s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? (wchar_t *)malloc((size_t)n * sizeof *w) : NULL;
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) != n) free(w), w = NULL;
    return w;
}
/* a path in the broker's form as Windows' long form: \\?\C:\... or \\?\UNC\server\share\... (no MAX_PATH, no name rewritten) */
static wchar_t *long_form(const char *norm) {
    char buf[SBXW_PATH_MAX + 16];
    if (norm[0] == '\\') snprintf(buf, sizeof buf, "\\\\?\\UNC\\%s", norm + 2);
    else snprintf(buf, sizeof buf, "\\\\?\\%s", norm);
    return wide(buf);
}
/* what h is (GetFinalPathNameByHandleW, VOLUME_NAME_DOS) in the broker's form: 1 */
static int final_of(HANDLE h, char *out, size_t cap) {
    wchar_t w[SBXW_PATH_MAX + 16];
    const DWORD n = GetFinalPathNameByHandleW(h, w, SBXW_PATH_MAX + 16, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!n || n >= SBXW_PATH_MAX + 16) return 0;
    char u[SBXW_PATH_MAX * 3];
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, u, sizeof u, NULL, NULL)) return 0;
    return bfile_final_form(u, out, cap);
}
static int is_reparse(HANDLE h) {
    FILE_ATTRIBUTE_TAG_INFO t;
    return !GetFileInformationByHandleEx(h, FileAttributeTagInfo, &t, sizeof t) || (t.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

/* ---- the roots ---- */
void bfw_roots_clear(void) { memset(&roots, 0, sizeof roots); }
int bfw_root(const char *path, int access) {
    char norm[SBXW_PATH_MAX], real[SBXW_PATH_MAX];
    if (!bfile_norm(path, norm, sizeof norm)) return 0;
    /* (its real path: the root's own, links followed; a file root not there yet, its folder's and its name) */
    wchar_t *w = long_form(norm);
    HANDLE h = w ? CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS, NULL)
                 : INVALID_HANDLE_VALUE;
    free(w);
    int got = 0;
    if (h != INVALID_HANDLE_VALUE) {
        got = final_of(h, real, sizeof real);
        CloseHandle(h);
    } else if (sbxw_access_is_file(access)) {
        const size_t k = bfile_parent_len(norm);
        char parent[SBXW_PATH_MAX], preal[SBXW_PATH_MAX];
        snprintf(parent, sizeof parent, "%.*s", (int)k, norm);
        w = k ? long_form(parent) : NULL;
        h = w ? CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                            FILE_FLAG_BACKUP_SEMANTICS, NULL)
              : INVALID_HANDLE_VALUE;
        free(w);
        if (h != INVALID_HANDLE_VALUE) {
            got = final_of(h, preal, sizeof preal) &&
                  snprintf(real, sizeof real, "%s%s%s", preal, preal[strlen(preal) - 1] == '\\' ? "" : "\\", norm + k + 1) < (int)sizeof real;
            CloseHandle(h);
        }
    }
    return got && bfile_root_add(&roots, norm, real, access);
}
int bfw_root_count(void) { return roots.n; }

/* ---- opening ---- */
static HANDLE nt_open_rel(HANDLE parent, const wchar_t *w, size_t len, DWORD access, DWORD share, ULONG disp, ULONG options, ULONG attrs,
                          DWORD *err, ULONG_PTR *info);
/* the folder that holds norm (in root r), reached from the root by one folder at a time: the root's own folder (a file
   root's: the folder it is in) opened by its path and checked against the root's real path, then each folder below it
   opened relative to the one before with FILE_OPEN_REPARSE_POINT, a link or a junction among them refused. The parent's
   final path is checked too. INVALID_HANDLE_VALUE with *err */
static HANDLE open_parent(const BfileRoot *r, const char *norm, DWORD *err) {
    const DWORD walk = FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE;
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const int file = sbxw_access_is_file(r->access);
    const size_t k = bfile_parent_len(norm), sk = file ? bfile_parent_len(r->path) : strlen(r->path);
    char start[SBXW_PATH_MAX], fin[SBXW_PATH_MAX], start_real[SBXW_PATH_MAX];
    if (!k || !sk || k < sk) return *err = ERROR_ACCESS_DENIED, INVALID_HANDLE_VALUE;
    snprintf(start, sizeof start, "%.*s", (int)sk, r->path);
    snprintf(start_real, sizeof start_real, "%.*s", (int)(file ? bfile_parent_len(r->real) : strlen(r->real)), r->real);
    wchar_t *w = long_form(start);
    HANDLE h = w ? CreateFileW(w, walk, share, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL) : INVALID_HANDLE_VALUE;
    *err = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    free(w);
    if (h == INVALID_HANDLE_VALUE) return h;
    if (!final_of(h, fin, sizeof fin) || !bfile_under(fin, start_real) || !bfile_under(start_real, fin))
        return CloseHandle(h), *err = ERROR_ACCESS_DENIED, INVALID_HANDLE_VALUE;
    /* (the folders between: norm's text from past the root's to its parent's end) */
    const char *at = norm + sk, *end = norm + k;
    while (at < end) {
        if (*at == '\\') {
            at++;
            continue;
        }
        const char *stop = at;
        while (stop < end && *stop != '\\') stop++;
        char part[SBXW_PATH_MAX];
        snprintf(part, sizeof part, "%.*s", (int)(stop - at), at);
        wchar_t *wp = wide(part);
        ULONG_PTR info = 0;
        HANDLE next = wp ? nt_open_rel(h, wp, wcslen(wp), walk, share, 1 /* FILE_OPEN */,
                                       0x1u | 0x20u | 0x4000u /* DIRECTORY, SYNCHRONOUS, BACKUP_INTENT */, 0, err, &info)
                         : INVALID_HANDLE_VALUE;
        free(wp);
        CloseHandle(h);
        if (next == INVALID_HANDLE_VALUE) return next;
        if (is_reparse(next)) return CloseHandle(next), *err = ERROR_ACCESS_DENIED, INVALID_HANDLE_VALUE;
        h = next, at = stop;
    }
    if (!final_of(h, fin, sizeof fin) || !(file ? bfile_under(fin, start_real) && bfile_under(start_real, fin) : bfile_under(fin, r->real)))
        return CloseHandle(h), *err = ERROR_ACCESS_DENIED, INVALID_HANDLE_VALUE;
    return h;
}
/* a name (len characters) opened relative to parent, never following a link: NtCreateFile's status made a Win32 error */
static HANDLE nt_open_rel(HANDLE parent, const wchar_t *w, size_t len, DWORD access, DWORD share, ULONG disp, ULONG options, ULONG attrs,
                          DWORD *err, ULONG_PTR *info) {
    *info = 0;
    if (!len || !nt_ready()) return *err = ERROR_INVALID_NAME, INVALID_HANDLE_VALUE;
    UNICODE_STRING name;
    name.Buffer = (PWSTR)w, name.Length = (USHORT)(len * sizeof(wchar_t)), name.MaximumLength = name.Length;
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, parent, NULL);
    IO_STATUS_BLOCK io;
    memset(&io, 0, sizeof io);
    HANDLE h = NULL;
    const NTSTATUS st = nt_create(&h, access, &oa, &io, NULL, attrs, share, disp, options | 0x00200000u /* FILE_OPEN_REPARSE_POINT */,
                                  NULL, 0);
    if (st < 0) return *err = nt_error(st), INVALID_HANDLE_VALUE;
    *err = 0, *info = io.Information;
    return h;
}
/* the leaf of norm opened relative to parent */
static HANDLE open_leaf(HANDLE parent, const char *norm, DWORD access, DWORD share, ULONG disp, ULONG options, ULONG attrs,
                        DWORD *err, ULONG_PTR *info) {
    const char *leaf = norm + bfile_parent_len(norm);
    if (*leaf == '\\') leaf++;
    wchar_t *w = wide(leaf);
    HANDLE h = w ? nt_open_rel(parent, w, wcslen(w), access, share, disp, options, attrs, err, info) : INVALID_HANDLE_VALUE;
    if (!w) *err = ERROR_INVALID_NAME, *info = 0;
    free(w);
    return h;
}
/* what was opened in root r checked again: its final path, and no link (but where the op takes the link itself) */
static int opened_ok(const BfileRoot *r, HANDLE h, int link_ok) {
    char fin[SBXW_PATH_MAX];
    return (link_ok || !is_reparse(h)) && final_of(h, fin, sizeof fin) && bfile_final_ok(r, fin);
}
/* norm (in root r) opened: the root itself by its path (it holds no link to swap: it is the root), anything below it by
   its parent and its leaf */
static HANDLE open_in(const BfileRoot *r, const char *norm, DWORD access, DWORD share, ULONG disp, ULONG options, ULONG attrs,
                      int link_ok, DWORD *err, ULONG_PTR *info) {
    HANDLE h;
    *info = 0;
    if (bfile_under(r->path, norm) && !sbxw_access_is_file(r->access)) {
        if (disp != 1 && disp != 3) return *err = ERROR_ACCESS_DENIED, INVALID_HANDLE_VALUE;   /* (FILE_OPEN, FILE_OPEN_IF only) */
        wchar_t *w = long_form(norm);
        h = w ? CreateFileW(w, access, share, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS |
                            ((options & 0x20u) ? 0 : FILE_FLAG_OVERLAPPED), NULL)
              : INVALID_HANDLE_VALUE;
        *err = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
        free(w);
        *info = 1;   /* (FILE_OPENED) */
    } else {
        HANDLE parent = open_parent(r, norm, err);
        if (parent == INVALID_HANDLE_VALUE) return parent;
        h = open_leaf(parent, norm, access, share, disp, options, attrs, err, info);
        CloseHandle(parent);
    }
    if (h != INVALID_HANDLE_VALUE && !opened_ok(r, h, link_ok)) {
        CloseHandle(h);
        return *err = ERROR_ACCESS_DENIED, INVALID_HANDLE_VALUE;
    }
    return h;
}

/* CreateFileW's disposition and flags as NtCreateFile's */
static ULONG nt_disp(uint32_t d) {
    static const ULONG of[] = {0, 2 /* FILE_CREATE */, 5 /* FILE_OVERWRITE_IF */, 1 /* FILE_OPEN */, 3 /* FILE_OPEN_IF */, 4 /* FILE_OVERWRITE */};
    return d >= 1 && d <= 5 ? of[d] : 1;
}
static ULONG nt_options(uint32_t flags) {
    ULONG o = 0;
    if (!(flags & FILE_FLAG_OVERLAPPED)) o |= 0x20u;              /* FILE_SYNCHRONOUS_IO_NONALERT */
    if (flags & FILE_FLAG_BACKUP_SEMANTICS) o |= 0x4000u;         /* FILE_OPEN_FOR_BACKUP_INTENT (a folder may be opened) */
    else o |= 0x40u;                                              /* FILE_NON_DIRECTORY_FILE */
    if (flags & FILE_FLAG_WRITE_THROUGH) o |= 0x2u;
    if (flags & FILE_FLAG_SEQUENTIAL_SCAN) o |= 0x4u;
    if (flags & FILE_FLAG_NO_BUFFERING) o |= 0x8u;
    if (flags & FILE_FLAG_RANDOM_ACCESS) o |= 0x800u;
    if (flags & FILE_FLAG_DELETE_ON_CLOSE) o |= 0x1000u;
    return o;
}
/* h given to the client's process with access alone (h closed either way): its value there, NULL when it could not be */
static HANDLE give(HANDLE client, HANDLE h, DWORD access) {
    HANDLE there = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), h, client, &there, access, FALSE, DUPLICATE_CLOSE_SOURCE)) return NULL;
    return there;
}
static int is_dir_handle(HANDLE h) {
    FILE_ATTRIBUTE_TAG_INFO t;
    return GetFileInformationByHandleEx(h, FileAttributeTagInfo, &t, sizeof t) && (t.FileAttributes & FILE_ATTRIBUTE_DIRECTORY);
}

static void put64(uint8_t *p, uint64_t v) { broker_put32(p, (uint32_t)v), broker_put32(p + 4, (uint32_t)(v >> 32)); }

int bfw_serve(void *client, BfileRate *rate, const uint8_t *payload, size_t n, uint8_t *out, size_t cap, size_t *out_n) {
    BfileReq *qp = (BfileReq *)malloc(sizeof *qp);
    char *n1 = (char *)malloc(SBXW_PATH_MAX), *n2 = (char *)malloc(SBXW_PATH_MAX);
    *out_n = 0;
    int result = BROKER_E_FAILED;
    DWORD err = ERROR_NOT_ENOUGH_MEMORY;
    if (cap < 48 || !qp || !n1 || !n2) goto done;
    if (!bfile_req_parse(payload, n, qp)) {
        result = BROKER_E_FRAME, err = ERROR_INVALID_PARAMETER;
        goto done;
    }
    static SRWLOCK rate_lock = SRWLOCK_INIT;   /* (rate is the whole game's, shared by its connections' threads) */
    AcquireSRWLockExclusive(&rate_lock);
    const int took = !rate || bfile_rate_take(rate, GetTickCount64());
    ReleaseSRWLockExclusive(&rate_lock);
    if (!took) {
        result = BROKER_E_BUSY, err = ERROR_BUSY;
        goto done;
    }
    int r1 = -1, r2 = -1;
    uint32_t access = 0;
    result = bfile_decide(&roots, qp, n1, n2, SBXW_PATH_MAX, &r1, &r2, &access);
    if (result != BROKER_OK) {
        err = result == BROKER_E_FRAME ? ERROR_INVALID_PARAMETER : ERROR_ACCESS_DENIED;
        if (result == BROKER_E_FRAME) result = BROKER_E_POLICY;   /* (a request a Windows call could make: not the channel's end) */
        goto done;
    }
    const BfileRoot *root = &roots.r[r1];
    ULONG_PTR info = 0;
    HANDLE h = INVALID_HANDLE_VALUE;
    const DWORD share_all = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    size_t data = 4;
    result = BROKER_E_FAILED;
    switch (qp->op) {
    case BFILE_OPEN: {
        h = open_in(root, n1, access, qp->share, nt_disp(qp->disp), nt_options(qp->flags), qp->flags & BFILE_ATTRS_OK, 0, &err, &info);
        if (h == INVALID_HANDLE_VALUE) break;
        DWORD give_access = access;
        if (is_dir_handle(h)) give_access &= BFILE_DIR_SET | (root->access == SBXW_WRITE ? BFILE_ACCESS_DELETE : 0u);
        HANDLE there = give(client, h, give_access);
        if (!there) {
            err = GetLastError();
            break;
        }
        /* (CreateFileW's own last error: ERROR_ALREADY_EXISTS when OPEN_ALWAYS or CREATE_ALWAYS found the file) */
        err = (qp->disp == OPEN_ALWAYS || qp->disp == CREATE_ALWAYS) && info != 2 /* FILE_CREATED */ ? ERROR_ALREADY_EXISTS : 0;
        put64(out + 4, (uint64_t)(uintptr_t)there);
        data = 12, result = BROKER_OK;
        break;
    }
    case BFILE_LIST:
        h = open_in(root, n1, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE, share_all, 1, 0x20u | 0x1u /* DIRECTORY_FILE */,
                    0, 0, &err, &info);
        if (h == INVALID_HANDLE_VALUE) break;
        {
            HANDLE there = give(client, h, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE);
            if (!there) {
                err = GetLastError();
                break;
            }
            put64(out + 4, (uint64_t)(uintptr_t)there);
        }
        err = 0, data = 12, result = BROKER_OK;
        break;
    case BFILE_STAT: {
        h = open_in(root, n1, FILE_READ_ATTRIBUTES | SYNCHRONIZE, share_all, 1, 0x20u | 0x4000u, 0, 0, &err, &info);
        if (h == INVALID_HANDLE_VALUE) break;
        FILE_BASIC_INFO b;
        FILE_STANDARD_INFO s;
        if (GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b) && GetFileInformationByHandleEx(h, FileStandardInfo, &s, sizeof s)) {
            broker_put32(out + 4, b.FileAttributes);
            put64(out + 8, (uint64_t)b.CreationTime.QuadPart), put64(out + 16, (uint64_t)b.LastAccessTime.QuadPart);
            put64(out + 24, (uint64_t)b.LastWriteTime.QuadPart), put64(out + 32, s.Directory ? 0 : (uint64_t)s.EndOfFile.QuadPart);
            err = 0, data = 40, result = BROKER_OK;
        } else {
            err = GetLastError();
        }
        CloseHandle(h);
        break;
    }
    case BFILE_MKDIR:
        h = open_in(root, n1, FILE_LIST_DIRECTORY | SYNCHRONIZE, share_all, 2 /* FILE_CREATE */, 0x20u | 0x1u, FILE_ATTRIBUTE_NORMAL, 0, &err, &info);
        if (h == INVALID_HANDLE_VALUE) break;
        CloseHandle(h);
        err = 0, result = BROKER_OK;
        break;
    case BFILE_DELETE:
    case BFILE_RMDIR: {
        const ULONG kind = qp->op == BFILE_DELETE ? 0x40u /* NON_DIRECTORY */ : 0x1u /* DIRECTORY */;
        h = open_in(root, n1, DELETE | FILE_READ_ATTRIBUTES | SYNCHRONIZE, share_all, 1, 0x20u | 0x4000u | kind, 0, 1, &err, &info);
        if (h == INVALID_HANDLE_VALUE) break;
        FILE_DISPOSITION_INFO d = {TRUE};
        if (SetFileInformationByHandle(h, FileDispositionInfo, &d, sizeof d)) err = 0, result = BROKER_OK;
        else err = GetLastError();
        CloseHandle(h);
        break;
    }
    case BFILE_RENAME: {
        const BfileRoot *to = &roots.r[r2];
        h = open_in(root, n1, DELETE | FILE_READ_ATTRIBUTES | SYNCHRONIZE, share_all, 1, 0x20u | 0x4000u, 0, 1, &err, &info);
        if (h == INVALID_HANDLE_VALUE) break;
        HANDLE dir = open_parent(to, n2, &err);
        const char *leaf = n2 + bfile_parent_len(n2);
        if (*leaf == '\\') leaf++;
        wchar_t *wl = dir != INVALID_HANDLE_VALUE ? wide(leaf) : NULL;
        const size_t ln = wl ? wcslen(wl) : 0;
        FILE_RENAME_INFO *ri = wl ? (FILE_RENAME_INFO *)calloc(1, sizeof *ri + (ln + 1) * sizeof(wchar_t)) : NULL;
        if (ri) {
            ri->ReplaceIfExists = qp->access == 1;
            ri->RootDirectory = dir;
            ri->FileNameLength = (DWORD)(ln * sizeof(wchar_t));
            memcpy(ri->FileName, wl, (ln + 1) * sizeof(wchar_t));
            if (SetFileInformationByHandle(h, FileRenameInfo, ri, (DWORD)(sizeof *ri + ln * sizeof(wchar_t)))) err = 0, result = BROKER_OK;
            else err = GetLastError();
            if (err == ERROR_INVALID_PARAMETER) {   /* (a system that takes no RootDirectory here, Wine: the checked folder's own path) */
                char fin[SBXW_PATH_MAX], full[SBXW_PATH_MAX * 2];
                wchar_t *wf = NULL;
                if (final_of(dir, fin, sizeof fin) && snprintf(full, sizeof full, fin[0] == '\\' ? "\\??\\UNC\\%s\\%s" : "\\??\\%s\\%s",
                                                               fin[0] == '\\' ? fin + 2 : fin, leaf) < (int)sizeof full)
                    wf = wide(full);
                FILE_RENAME_INFO *rf = wf ? (FILE_RENAME_INFO *)calloc(1, sizeof *rf + (wcslen(wf) + 1) * sizeof(wchar_t)) : NULL;
                if (rf) {
                    rf->ReplaceIfExists = qp->access == 1;
                    rf->FileNameLength = (DWORD)(wcslen(wf) * sizeof(wchar_t));
                    memcpy(rf->FileName, wf, (wcslen(wf) + 1) * sizeof(wchar_t));
                    if (SetFileInformationByHandle(h, FileRenameInfo, rf, (DWORD)(sizeof *rf + wcslen(wf) * sizeof(wchar_t)))) err = 0, result = BROKER_OK;
                    else err = GetLastError();
                }
                free(rf), free(wf);
            }
        } else if (dir != INVALID_HANDLE_VALUE) {
            err = ERROR_NOT_ENOUGH_MEMORY;
        }
        free(ri), free(wl);
        if (dir != INVALID_HANDLE_VALUE) CloseHandle(dir);
        CloseHandle(h);
        break;
    }
    }
    if (result == BROKER_OK) *out_n = data;
done:
    broker_put32(out, (uint32_t)err);
    if (!*out_n) *out_n = 4;
    free(qp), free(n1), free(n2);
    return result;
}
#else
typedef int broker_files_windows_unused;   /* (Linux: Landlock decides, host/sandbox_linux.c) */
#endif
