/* LongshotBuilder.exe in LongshotBuilder-<version>-windows-x64.zip (docs/dev/reference/releases.md): installs the Longshot Builder the zip
   carries and starts it. It looks for no release itself: the Longshot Launcher (MagicBeanDev/LongshotLauncher) installs and
   updates the builder from Longshot's releases, and RecompLauncher runs this.
   The builder has no window: only --cli installs and starts it, --play starts a built game, and this file as a game folder's
   longshot.exe starts that game. Started any other way (by hand), it says to get the Longshot Launcher and does nothing else.
   The zip holds this setup, LongshotBuilder\ (the builder, its Python and Longshot's sources) and VERSION: the builder is
   copied into %LOCALAPPDATA%\LongshotBuilder\versions\<version>, published once whole, and older versions removed. The build
   tools are the builder's to find or install (nx2/make_game.py's tools stage, scripts/tools_store.py): this downloads nothing.
   Build: clang -O2 -mwindows -municode setup.c setup_rc.o -lcomctl32 -lshell32 -lole32 -o LongshotBuilder-Setup.exe */
#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#define _UNICODE
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "portable_home.h"
#include "long_path.h"

#define WM_STATUS (WM_APP + 1)
#define WM_DONE (WM_APP + 2)

static HWND g_win, g_text, g_bar;
static wchar_t g_status[512];
static volatile LONG g_percent = -1;
static wchar_t g_cmdline[2048];
static wchar_t g_app[MAX_PATH];   /* (LongshotBuilder\ beside this setup, the builder its zip carries) */
static HbHome g_home;
static int g_home_ok;
/* (RecompLauncher) --cli <make_game.py's options>: no window, the builder's lines on this process's stdout and stderr, its exit code
   as ours; --play <game folder>: the game itself, waited for. */
static int g_headless;
static DWORD g_exit;

static void say_error(const wchar_t *msg) {
    char u[2048];
    const int n = WideCharToMultiByte(CP_UTF8, 0, msg, -1, u, (int)sizeof u - 8, NULL, NULL);
    const HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD wrote;
    if (n > 0 && h && h != INVALID_HANDLE_VALUE) WriteFile(h, "error ", 6, &wrote, NULL), WriteFile(h, u, n - 1, &wrote, NULL), WriteFile(h, "\n", 1, &wrote, NULL);
}

/* a name from the setup list (a tag, or with path set a relative path with / or \ between its parts): letters, digits
   and . _ + - only, no ".." part, no drive, no root */
static int list_name_ok(const char *s, int path) {
    if (!*s || *s == '/' || *s == '\\') return 0;
    for (const char *q = s; *q; q++)
        if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || strchr("._+-", *q) ||
              (path && (*q == '/' || *q == '\\'))))
            return 0;
    for (const char *q = s; *q;) {   /* (each part: not "." or "..") */
        const size_t n = path ? strcspn(q, "/\\") : strlen(q);
        if ((n == 1 && q[0] == '.') || (n == 2 && q[0] == '.' && q[1] == '.') || !n) return 0;
        q += n;
        if (*q) q++;
    }
    return 1;
}

static void status(const wchar_t *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vswprintf(g_status, 512, fmt, ap);
    va_end(ap);
    PostMessageW(g_win, WM_STATUS, 0, 0);
}

static void fail(const wchar_t *fmt, ...) {
    wchar_t msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vswprintf(msg, 1024, fmt, ap);
    va_end(ap);
    if (g_headless) say_error(msg), ExitProcess(1);
    MessageBoxW(g_win, msg, L"Longshot Builder setup", MB_OK | MB_ICONERROR);
    PostMessageW(g_win, WM_DONE, 1, 0);
    ExitThread(1);
}

/* A portable root can be longer than AppData. Stop before a truncated derived path reaches a file operation. */
static int home_path(wchar_t *out, const wchar_t *format, ...) {
    va_list args;
    va_start(args, format);
    const int n = vswprintf(out, MAX_PATH, format, args);
    va_end(args);
    if (g_home.portable && (n < 0 || n >= MAX_PATH))
        fail(L"A path in this portable installation is too long for the Windows setup. Use a shorter Builder home.");
    return n;
}

static void mkdirs(const wchar_t *path) {
    wchar_t p[MAX_PATH];
    wcsncpy(p, path, MAX_PATH - 1);
    p[MAX_PATH - 1] = 0;
    for (wchar_t *q = p + 3; *q; q++)
        if (*q == L'\\') *q = 0, CreateDirectoryW(p, NULL), *q = L'\\';
    CreateDirectoryW(p, NULL);
}

/* --portable is an initial setup option, before the app/CLI arguments. Keep the remainder byte-for-byte. */
static int portable_prefix(wchar_t *command) {
    const wchar_t *p = command, *end = NULL;
    while (*p == L' ' || *p == L'\t') p++;
    if (!wcsncmp(p, L"--portable", 10) && (!p[10] || p[10] == L' ' || p[10] == L'\t')) end = p + 10;
    else if (!wcsncmp(p, L"\"--portable\"", 12) && (!p[12] || p[12] == L' ' || p[12] == L'\t')) end = p + 12;
    if (!end) return 0;
    while (*end == L' ' || *end == L'\t') end++;
    wmemmove(command, end, wcslen(end) + 1);
    return 1;
}

static int init_home(int portable) {
    wchar_t self[MAX_PATH], requested[MAX_PATH] = L"", standard[MAX_PATH] = L"", profile[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, self, MAX_PATH);
    if (!n || n >= MAX_PATH || GetEnvironmentVariableW(L"LONGSHOT_SETUP_BASE", requested, MAX_PATH) >= MAX_PATH) return 0;
    if (SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, profile) == S_OK)
        hb_home_join(standard, MAX_PATH, profile, L"LongshotBuilder");   /* an explicit/portable home needs no AppData */
    if (portable) {
        if (*requested) {
            if (!hb_home_full(g_home.root, requested)) return 0;
        } else {
            wchar_t parent[MAX_PATH];
            if (!hb_home_full(parent, self) || !hb_home_parent(parent)) return 0;
            HbHome existing;
            if (!hb_home_discover(&existing, NULL, self, parent)) return 0;
            if (existing.portable) wcscpy(g_home.root, existing.root);
            else if (!hb_home_join(g_home.root, MAX_PATH, parent, HB_HOME_FOLDER)) return 0;
        }
        if (hb_home_volume(g_home.root)) return 0;
        mkdirs(g_home.root);
        if (!hb_home_mark(g_home.root)) return 0;
        g_home.portable = 1;
    } else if (!hb_home_discover(&g_home, requested, self, standard)) return 0;
    wchar_t inherited[3] = L"";
    if (GetEnvironmentVariableW(L"LONGSHOT_BUILDER_PORTABLE", inherited, 3) == 1 &&
        inherited[0] == L'1' && !g_home.portable) return 0;
    /* Only this setup and the children it starts: no user/system environment or registry change. */
    return SetEnvironmentVariableW(L"LONGSHOT_SETUP_BASE", g_home.root) &&
           SetEnvironmentVariableW(L"LONGSHOT_BUILDER_PORTABLE", g_home.portable ? L"1" : NULL);
}

/* a folder and everything in it (a version folder, a half-unpacked one): p, n characters, long_path's form; a link is removed,
   never what it points to */
static void rmtree_at(wchar_t *p, size_t n, int depth) {
    WIN32_FIND_DATAW fd;
    const size_t all = depth < TREE_DEPTH ? long_join(p, n, L"*") : 0;
    const HANDLE h = all ? FindFirstFileW(p, &fd) : INVALID_HANDLE_VALUE;
    p[n] = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            const size_t k = long_join(p, n, fd.cFileName);
            if (!k) continue;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) rmtree_at(p, k, depth + 1);
            else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(p);
            else SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL), DeleteFileW(p);
            p[n] = 0;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(p);
}
/* (paths past MAX_PATH, as copy_part_tree can make them: long_path.h) */
static void rmtree(const wchar_t *dir) {
    wchar_t *p = malloc(LONG_PATH * sizeof *p);
    const size_t n = p ? long_path(p, dir) : 0;
    if (n) rmtree_at(p, n, 0);
    free(p);
}

static void read_small(const wchar_t *path, char *out, int n) {
    out[0] = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD got = 0;
    ReadFile(f, out, (DWORD)n - 1, &got, NULL);
    CloseHandle(f);
    out[got] = 0;
    for (char *q = out; *q; q++)
        if (*q == '\r' || *q == '\n') { *q = 0; break; }
}

static void write_small(const wchar_t *path, const char *text) {
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD n;
    WriteFile(f, text, (DWORD)strlen(text), &n, NULL);
    CloseHandle(f);
}

/* src (a file or a folder, ns characters) copied as dst (nd characters), both in long_path's form; a link is refused */
static int copy_tree_at(wchar_t *src, size_t ns, wchar_t *dst, size_t nd, int depth) {
    const DWORD attributes = GetFileAttributesW(src);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) return CopyFileW(src, dst, TRUE) != 0;
    if (depth >= TREE_DEPTH || !CreateDirectoryW(dst, NULL)) return 0;
    WIN32_FIND_DATAW entry;
    const size_t all = long_join(src, ns, L"*");
    const HANDLE find = all ? FindFirstFileW(src, &entry) : INVALID_HANDLE_VALUE;
    src[ns] = 0;
    if (find == INVALID_HANDLE_VALUE) return all && GetLastError() == ERROR_FILE_NOT_FOUND;
    int ok = 1;
    do {
        if (!wcscmp(entry.cFileName, L".") || !wcscmp(entry.cFileName, L"..")) continue;
        const size_t a = long_join(src, ns, entry.cFileName), b = a ? long_join(dst, nd, entry.cFileName) : 0;
        ok = b && copy_tree_at(src, a, dst, b, depth + 1);
        src[ns] = 0, dst[nd] = 0;
    } while (ok && FindNextFileW(find, &entry));
    if (ok && GetLastError() != ERROR_NO_MORE_FILES) ok = 0;
    FindClose(find);
    return ok;
}
/* (the builder the zip carries, copied into the staged version. Portable updates keep the old installation usable until
   publication) */
/* (paths past MAX_PATH: the builder zip's deepest file is 163 characters below its folder, so a zip unpacked a little deep
   failed here with "Could not copy the Longshot Builder": long_path.h. A folder copied into itself, or under itself, is
   refused before anything is written: it would copy its own copy again, level after level, until the disk is full) */
static int copy_part_tree(const wchar_t *from, const wchar_t *to) {
    wchar_t *buf = malloc(2 * LONG_PATH * sizeof *buf);
    if (!buf) return 0;
    wchar_t *src = buf, *dst = buf + LONG_PATH;
    const size_t ns = long_path(src, from), nd = long_path(dst, to);
    const int ok = ns && nd && !long_within(dst, nd, src, ns) && copy_tree_at(src, ns, dst, nd, 0);
    free(buf);
    return ok;
}

/* A folder tar.exe has just written can stay open a few seconds in an antivirus scan or the search indexer: MoveFileW then fails
   with access denied or a sharing violation. Those are tried again for up to 20 s, any other error is returned at once.
   On failure GetLastError is the last try's. */
static BOOL move_retry(const wchar_t *from, const wchar_t *to) {
    for (int tries = 1;; tries++) {
        if (MoveFileW(from, to)) return TRUE;
        const DWORD error = GetLastError();
        if ((error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION) || tries == 80) return FALSE;
        Sleep(250);
    }
}

static int publish_install(const wchar_t *staged, const wchar_t *final, int portable) {
    if (!portable || GetFileAttributesW(final) == INVALID_FILE_ATTRIBUTES) return move_retry(staged, final) != 0;
    wchar_t backup[MAX_PATH];
    const int n = home_path(backup, L"%ls.rollback-%lu-%llu", final, GetCurrentProcessId(), GetTickCount64());
    if (n < 0 || n >= MAX_PATH || !MoveFileW(final, backup)) return 0;
    if (!move_retry(staged, final)) {
        const DWORD error = GetLastError();
        /* If restoration is prevented externally, the complete old installation remains in .rollback-* for recovery. */
        MoveFileW(backup, final);
        SetLastError(error);
        return 0;
    }
    rmtree(backup);
    return 1;
}

/* (as NX2navi's launcher keeps them: the version just installed and the one before it stay, older versions go, and so do downloads
   the list no longer names; a part unchanged since the last release keeps its checksum and stays cached) */
static void prune(const wchar_t *versions, const char *tag) {
    wchar_t cur[MAX_PATH], prev[MAX_PATH], pat[MAX_PATH], p[MAX_PATH];
    char was[128], before[128];
    home_path(cur, L"%ls\\current.txt", versions);
    home_path(prev, L"%ls\\previous.txt", versions);
    read_small(cur, was, sizeof was);
    if (strcmp(was, tag)) {
        if (was[0]) write_small(prev, was);
        write_small(cur, tag);
    }
    read_small(prev, before, sizeof before);
    WIN32_FIND_DATAW fd;
    home_path(pat, L"%ls\\*", versions);
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            char name[260];
            WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL);
            /* (issue 611: only the version installed stays; the one before was 1.3 GB nobody rolled back to. A folder still in use
               (the builder that started this, closing; a build it left) cannot be renamed: it stays, and goes at a later run) */
            (void)before;
            if (!strcmp(name, tag)) continue;
            home_path(p, L"%ls\\%ls", versions, fd.cFileName);
            wchar_t gone[MAX_PATH];
            home_path(gone, L"%ls.gone", p);
            if (wcslen(fd.cFileName) > 5 && !wcscmp(fd.cFileName + wcslen(fd.cFileName) - 5, L".gone")) rmtree(p);
            else if (MoveFileW(p, gone)) rmtree(gone);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}

static void w(const char *s8, wchar_t *out, int n) { MultiByteToWideChar(CP_UTF8, 0, s8, -1, out, n); }

/* The shipping Builder is a directory-based, self-contained WPF app: an EXE alone cannot start it.
   Keep this startup contract in step with the publish format; this is not an integrity check of every assembly. */
static int builder_ready(const wchar_t *exe) {
    static const wchar_t *const required[] = {
        L"LongshotBuilder.dll", L"LongshotBuilder.deps.json", L"LongshotBuilder.runtimeconfig.json",
        L"hostfxr.dll", L"hostpolicy.dll", L"coreclr.dll", L"System.Private.CoreLib.dll"
    };
    wchar_t path[MAX_PATH];
    const size_t n = wcslen(exe);
    if (n >= MAX_PATH) return 0;
    wcscpy(path, exe);
    wchar_t *name = wcsrchr(path, L'\\');
    if (!name) return 0;
    const size_t prefix = (size_t)(++name - path);
    for (size_t i = 0; i <= sizeof required / sizeof *required; i++) {
        if (i) {
            if (prefix + wcslen(required[i - 1]) >= MAX_PATH) return 0;
            wcscpy(name, required[i - 1]);
        }
        WIN32_FILE_ATTRIBUTE_DATA info;
        if (!GetFileAttributesExW(path, GetFileExInfoStandard, &info) ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (!info.nFileSizeHigh && !info.nFileSizeLow)) return 0;
    }
    return 1;
}

/* (whether the installed version has every tool this zip carries, by its stamp in tools\.tools\: an offline zip unpacked
   where the online zip of the same version was installed first is copied again, or its tools would be downloaded) */
static int carries_all(const wchar_t *from_app, const wchar_t *installed) {
    wchar_t pat[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
    if (_snwprintf(pat, MAX_PATH, L"%ls\\tools\\.tools\\*", from_app) < 0) return 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 1;   /* (none carried) */
    int ok = 1;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        char want[256], have[256];
        if (_snwprintf(a, MAX_PATH, L"%ls\\tools\\.tools\\%ls", from_app, fd.cFileName) < 0 ||
            _snwprintf(b, MAX_PATH, L"%ls\\LongshotBuilder\\tools\\.tools\\%ls", installed, fd.cFileName) < 0) { ok = 0; break; }
        read_small(a, want, sizeof want), read_small(b, have, sizeof have);
        if (!want[0] || strcmp(want, have)) { ok = 0; break; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}

#define LAUNCHER_DOWNLOAD L"https://longshot.magicbean.dev/download"

static DWORD WINAPI work(LPVOID unused) {
    (void)unused;
    wchar_t base[MAX_PATH], downloads[MAX_PATH];
    if (!g_home_ok || (g_home.portable && hb_home_marked(g_home.root) != 1)) fail(L"The Builder home is unavailable or its portable marker is invalid.");
    wcscpy(base, g_home.root);
    /* (an older setup downloaded the build tools into downloads\: the builder installs them itself now, nx2/make_game.py's
       tools stage, scripts/tools_store.py) */
    home_path(downloads, L"%ls\\downloads", base);
    rmtree(downloads);

    status(L"Reading the version...");
    char tag[128] = "";
    const char run[] = "LongshotBuilder/LongshotBuilder.exe";
    {   /* (VERSION beside this setup, one line; the builder: LongshotBuilder\ beside it, as the zip carries them) */
        wchar_t list[MAX_PATH];
        GetModuleFileNameW(NULL, list, MAX_PATH);
        wchar_t *slash = wcsrchr(list, L'\\');
        if (!slash || (size_t)(slash + 1 - list) + 20 >= MAX_PATH)
            fail(L"This setup's folder could not be read: unpack the whole LongshotBuilder zip, or get the Longshot Launcher from " LAUNCHER_DOWNLOAD);
        wcscpy(slash + 1, L"VERSION");
        read_small(list, tag, sizeof tag);
        tag[strcspn(tag, "\r\n ")] = 0;
        if (!tag[0]) fail(L"No VERSION beside this setup: unpack the whole LongshotBuilder zip again.");
        wcscpy(slash + 1, L"LongshotBuilder");
        wcscpy(g_app, list);
    }
    /* (the version becomes a folder under the install folder, a folder this removes and remakes: it stays inside it) */
    if (!list_name_ok(tag, 0)) fail(L"The version beside this setup has a name this setup does not accept: unpack the whole zip again.");
    wchar_t install[MAX_PATH], marker[MAX_PATH], wtag[128], wrun[260], exe[MAX_PATH], versions[MAX_PATH], final_dir[MAX_PATH];
    w(tag, wtag, 128), w(run, wrun, 260);
    home_path(versions, L"%ls\\versions", base);
    home_path(final_dir, L"%ls\\%ls", versions, wtag);
    home_path(install, L"%ls\\%ls", versions, wtag);
    home_path(marker, L"%ls\\installed.txt", install);
    home_path(exe, L"%ls\\%ls", install, wrun);
    for (wchar_t *q = exe; *q; q++) if (*q == L'/') *q = L'\\';

    if (GetFileAttributesW(marker) == INVALID_FILE_ATTRIBUTES || !builder_ready(exe) || !carries_all(g_app, install)) {
        /* (unpacked into <tag>.part and renamed once complete: a setup stopped half way never leaves a version that looks installed) */
        home_path(install, L"%ls\\%ls.part", versions, wtag);
        rmtree(install);
        if (!g_home.portable) rmtree(final_dir);
        mkdirs(install);
        {   /* (the builder the zip carries, beside this setup) */
            wchar_t app[MAX_PATH];
            status(L"Copying the Longshot Builder...");
            home_path(app, L"%ls\\LongshotBuilder", install);
            /* (a LongshotBuilder\ that is a portable home: an earlier setup's --portable made its home there, where the zip's
               builder is. It is never copied: its versions\ would go into each version, and its marker would make the installed
               builder its own home) */
            if (hb_home_marked(g_app))
                fail(L"%ls is a portable Builder home as well as the builder this zip carries. Unpack the whole zip into a new "
                     L"folder and start the setup with --portable there.", g_app);
            if (!copy_part_tree(g_app, app)) fail(L"Could not copy the Longshot Builder from %ls (unpack the whole zip again).", g_app);
        }
        wchar_t staged_exe[MAX_PATH];
        home_path(staged_exe, L"%ls\\%ls", install, wrun);
        for (wchar_t *q = staged_exe; *q; q++) if (*q == L'/') *q = L'\\';
        if (!builder_ready(staged_exe))
            fail(L"The Builder or its self-contained .NET runtime is incomplete after unpacking (%ls). Your antivirus may have quarantined files from %ls. Check its quarantine/history, then run the setup again. No complete installation was published.", staged_exe, install);
        if (!publish_install(install, final_dir, g_home.portable))
            fail(L"Could not finish installing into %ls (Windows error %lu). A preserved repair backup, if restoration was blocked, is beside it as .rollback-*.", final_dir, GetLastError());
        wcscpy(install, final_dir);
        write_small(marker, tag);
    }
    prune(versions, tag);

    status(L"Starting the Longshot Builder...");
    wchar_t cmd[4096], dir[MAX_PATH];
    wcscpy(dir, exe);
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) *slash = 0;
    swprintf(cmd, 4096, L"\"%ls\" %ls", exe, g_cmdline);
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    BOOL inherit = FALSE;
    if (g_headless) {   /* (the builder writes to the same pipes we were given) */
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE), si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE), si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        if (si.hStdOutput && si.hStdOutput != INVALID_HANDLE_VALUE && si.hStdError && si.hStdError != INVALID_HANDLE_VALUE) {
            if (!si.hStdInput || si.hStdInput == INVALID_HANDLE_VALUE) si.hStdInput = NULL;
            SetHandleInformation(si.hStdOutput, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
            SetHandleInformation(si.hStdError, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
            si.dwFlags = STARTF_USESTDHANDLES, inherit = TRUE;
        }
    }
    if (!CreateProcessW(NULL, cmd, NULL, NULL, inherit, 0, NULL, dir, &si, &pi)) fail(L"Could not start %ls.", exe);
    if (g_headless) WaitForSingleObject(pi.hProcess, INFINITE), GetExitCodeProcess(pi.hProcess, &g_exit);
    CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    PostMessageW(g_win, WM_DONE, 0, 0);
    return 0;
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_STATUS: {
        SetWindowTextW(g_text, g_status);
        const LONG p = g_percent;
        if (p < 0) SendMessageW(g_bar, PBM_SETMARQUEE, TRUE, 30);
        else SendMessageW(g_bar, PBM_SETMARQUEE, FALSE, 0), SendMessageW(g_bar, PBM_SETPOS, (WPARAM)p, 0);
        return 0;
    }
    case WM_DONE: DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* (RecompLauncher's Play) --play <game folder>: bin\longshot.exe there, started like the game folder's launcher starts it but without
   its update question, and waited for, so the launcher knows when the session ends. */
static int play_folder(const wchar_t *args) {
    wchar_t folder[MAX_PATH], cmd[MAX_PATH + 32];
    while (*args == L' ') args++;
    const int quoted = *args == L'"';
    size_t k = 0;
    for (args += quoted; *args && !(quoted ? *args == L'"' : *args == L' ') && k + 1 < MAX_PATH; ) folder[k++] = *args++;
    folder[k] = 0;
    swprintf(cmd, MAX_PATH + 32, L"\"%ls\\bin\\longshot.exe\"", folder);
    _wputenv_s(L"LONGSHOT_NO_UPDATE_CHECK", L"1");
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    if (!k || !CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, folder, &si, &pi)) {
        g_headless = 1;
        say_error(L"No built game to start. Build it first (the game folder needs bin\\longshot.exe).");
        return 1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE), GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    return (int)code;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmdline, int show) {
    (void)prev;
    /* (libraries loaded from here on come from System32 only, never from the folder the setup was downloaded to) */
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    wcsncpy(g_cmdline, cmdline ? cmdline : L"", 2047);
    g_cmdline[2047] = 0;
    const int portable = portable_prefix(g_cmdline);
    {
        const wchar_t *c = g_cmdline;
        while (*c == L' ') c++;
        if (!wcsncmp(c, L"--play", 6) && (c[6] == L' ' || !c[6])) return play_folder(c + 6);
        if (!wcsncmp(c, L"--cli", 5) && (c[5] == L' ' || !c[5])) g_headless = 1, show = SW_HIDE;
    }
    {   /* (the game folder's launcher, longshot.exe there (nx2/make_game.py copies this file): the game, bin\longshot.exe, at once) */
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(NULL, self, MAX_PATH);
        const wchar_t *name = wcsrchr(self, L'\\');
        name = name ? name + 1 : self;
        if (!_wcsicmp(name, L"longshot.exe") && !wcsstr(g_cmdline, L"--")) {
            wchar_t *slash = wcsrchr(self, L'\\');
            if (slash) *slash = 0;
            wchar_t game[MAX_PATH], cmd[MAX_PATH + 4];
            home_path(game, L"%ls\\bin\\longshot.exe", self);
            swprintf(cmd, MAX_PATH + 4, L"\"%ls\"", game);
            STARTUPINFOW si = {sizeof si};
            PROCESS_INFORMATION pi;
            if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, self, &si, &pi)) {
                CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
                return 0;
            }
            MessageBoxW(NULL, L"The game (bin\\longshot.exe) is missing from this folder. Build it again with the Longshot Launcher.", L"Longshot",
                        MB_ICONERROR);
            return 1;
        }
    }
    if (!g_headless) {   /* (started by hand: the builder has no window to install and open) */
        MessageBoxW(NULL, L"The Longshot Builder has no window of its own: the Longshot Launcher builds the game and starts it. "
                          L"Get the launcher from " LAUNCHER_DOWNLOAD, L"Longshot Builder", MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    g_home_ok = init_home(portable);
    if (!g_home_ok) {
        const wchar_t *why = L"The Builder home is unavailable or its portable marker is invalid. For a new portable install, put this setup in a writable folder and start it with --portable.";
        say_error(why);
        return 1;
    }
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_PROGRESS_CLASS};
    InitCommonControlsEx(&icc);
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = wndproc, wc.hInstance = inst, wc.lpszClassName = L"LongshotSetup";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassW(&wc);
    const int ww = 460, wh = 140;
    g_win = CreateWindowW(L"LongshotSetup", L"Longshot Builder setup", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                          (GetSystemMetrics(SM_CXSCREEN) - ww) / 2, (GetSystemMetrics(SM_CYSCREEN) - wh) / 2, ww, wh, NULL, NULL, inst, NULL);
    g_text = CreateWindowW(L"STATIC", L"Starting...", WS_CHILD | WS_VISIBLE, 16, 16, ww - 48, 22, g_win, NULL, inst, NULL);
    g_bar = CreateWindowW(PROGRESS_CLASSW, NULL, WS_CHILD | WS_VISIBLE | PBS_MARQUEE, 16, 48, ww - 48, 20, g_win, NULL, inst, NULL);
    HFONT f = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SendMessageW(g_text, WM_SETFONT, (WPARAM)f, TRUE);
    SendMessageW(g_bar, PBM_SETMARQUEE, TRUE, 30);
    ShowWindow(g_win, show);
    CloseHandle(CreateThread(NULL, 0, work, NULL, 0, NULL));
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) TranslateMessage(&m), DispatchMessageW(&m);
    return (int)g_exit;
}
