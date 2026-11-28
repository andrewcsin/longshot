/* (longshot, Windows) The process sandbox on Windows (docs/dev/reference/sandbox.md#windows, spec 12.2): every run (the same
   rule as Linux's, and HOS_SANDBOX the same: unset or 1 confine, 0 off, strict refuses to start unconfined), the game starts
   itself again inside an AppContainer and the first process stays outside as its broker (host/broker_windows.c).

   - A plain AppContainer ("Longshot.Game", CreateAppContainerProfile once, DeriveAppContainerSidFromAppContainerName after),
     not a Less Privileged one (LPAC): an LPAC loses what ALL APPLICATION PACKAGES is given, the GPU drivers' and the audio
     stack's registry and device access among it. **No capability**: not internetClient, nor any other, so the confined
     game has no network (spec 12.5), and no device class beyond what every AppContainer has.
   - The relaunch: CreateProcessW of this executable with the same command line, STARTUPINFOEX holding
     PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES (the container's SID, no capability) and PROC_THREAD_ATTRIBUTE_HANDLE_LIST
     (standard handles of this process's own making, NUL and two pipes relayed to this process's stdout and stderr, never
     the caller's, so a launcher that reads the game's output still does; and the player's .nup, opened here: the game
     reads through it whatever its grant did), suspended, put in a job object
     (KILL_ON_JOB_CLOSE: a launcher that ends this process ends the confined game too), then let go. Its environment is this
     one with LONGSHOT_BROKER_PIPE (the broker's pipe), LONGSHOT_SANDBOX_NOTE (these lines, for its log) and TMP/TEMP (the
     user folder's temp\). This process then serves the broker until every process of the job has ended, and ends with the
     confined game's exit code.
   - Files: the container's SID is granted, by an ACE this process adds with SetNamedSecurityInfoW (the confined game cannot
     grant itself anything), read on the game folder, write on the game's own folders, the user folder's, the drivers' shader
     caches and the NFC tags', and write in place on the settings file, the profile's profile.json, the mods' items journal and language.txt
     (host/sandbox_win_plan.h has the list and its rules). An ACE there already is left; one added is written to
     %LOCALAPPDATA%\Longshot\sandbox\sandbox_grants.txt (a folder no grant reaches, so the container cannot change the
     record), and `longshot-game-process --sandbox-revoke` (for the launcher, at uninstall or when the player turns the sandbox off) takes
     those back from the container's SID, derived from its name, and deletes the profile.
   - A drive with no ACLs (FAT32, exFAT) is skipped, its files said not protected from mods, and the confined game first
     checks it can read what it needs (LONGSHOT_SANDBOX_NEEDS): when it cannot, it ends with SBXW_NEED_EXIT and the start
     ends with it (never unconfined). A file's grant that fails (the .nup's, error 5) is said and left.
   - A failure at any other step (no userenv.dll, a folder this user may not change the ACL of, the pipe, the job, the
     process) ends the start, its error output saying which: the game never starts unconfined but by HOS_SANDBOX=0.
   - A confined game that was made and that Windows then could not load (0xc0000142 and its kin, no client at the broker:
     host/sandbox_win_diag.h) is never started unconfined: it is probed under a debugger, started again confined if a probe
     loaded, and else the start ends, the failing DLL written to logs\longshot_sandbox.txt.

   Inside the container (the token says TokenIsAppContainer), hos_sandbox_start only connects to the broker, tells mods'
   network to use it (bnet_use_broker, once host/broker_net.c is in the tree), and logs what the outer process did. A process already in an AppContainer that is
   not ours (the Test Farm's) is confined and has no broker.

   Untried (docs/dev/reference/sandbox.md#windows has the list the Test Farm's sandbox check settles): Vulkan on each vendor's
   driver and D3D's, WASAPI output and capture, XInput and HID pads through SDL, the Steam overlay and other injected overlays,
   the drivers' shader caches' place inside a container. */
#ifdef _WIN32
#ifndef _CRT_RAND_S
#define _CRT_RAND_S   /* (rand_s: the system's random, for the pipe's name) */
#endif
#include "sandbox.h"
#include "hos_paths.h"   /* (first: windows.h; hos_game_path_w) */
#include <aclapi.h>
#include <sddl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "broker.h"
/* (mods' network: the engine's files come with it, game/DESIGN.md "The together step's network and IPC") */
#if defined(__has_include)
#if __has_include("broker_net.h")
#include "broker_net.h"
#define BROKER_HAS_NET 1
#endif
#endif
#ifndef BROKER_HAS_NET
#define BROKER_HAS_NET 0
#endif
#include "hos_atomic_file.h"
#include "options_path.h"
#include "romfs_index.h"   /* (hos_romfs_index_nup_of: the player's .nup the RomFS is read from in place) */
#include "longshot_profile.h"   /* (LONGSHOT_PROFILE, LONGSHOT_DEV_MODS: the profile's list, trust file and mods) */
#include "save_dir.h"
#include "sandbox_win_plan.h"
#include "broker_files_windows.h"   /* (the broker's roots: the player's folders, opened for the game, no ACL changed) */
#include "hos_file_windows.h"      /* (inside: the game's file layer, which asks the broker) */
#include "sandbox_diag_windows.h"   /* (a confined game Windows could not load) */
#include "log_redact.h"

#ifndef PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES   /* (winbase.h has it from _WIN32_WINNT 0x0602; the game runs on 10 and 11) */
#define PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES 0x00020009u   /* (ProcThreadAttributeValue(9, FALSE, TRUE, FALSE)) */
#endif
#ifndef PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY
#define PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY 0x00020007u
#endif
#define EXTENSION_POINT_DISABLE (1ull << 32)   /* (PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON) */
#define REPORT_NAME "longshot_sandbox.txt"
#define PROBE_MS 120000   /* (a probe's longest: a virus scanner may read the whole program first) */
#define CONTAINER_NAME L"Longshot.Game"
#define RECORD_NAME "sandbox_grants.txt"

void hos_language_txt_ensure(void);   /* (host/nn_applet.c) */
#define LIST_MAX (1u << 20)                /* (a list's text at most: api::loader::list::LIST_MAX) */
const char *hos_nfc_dir(void);        /* (host/nn_nfp.c) */
extern const char *hos_user_dir;     /* (host/nn_fs.c: the saves' folder hos_main.c user_dir_early chose, before this) */

static int confined, network_closed, exit_code;
/* (the outer process's, for every confined start: the .nup's handle the child inherits, what it must read, the drives
   with no ACLs) */
static HANDLE nup_handle = INVALID_HANDLE_VALUE;
static char needs[SBXW_NEEDS_MAX], unprotected[64];
static char said[SBXW_NOTE_MAX + 1024];
static size_t said_n;

int hos_sandbox_confined(void) { return confined; }
int hos_sandbox_network_closed(void) { return network_closed; }
int hos_sandbox_lets_scripts(void) { return confined && network_closed; }   /* (a container reaches no other process's service) */
const char *hos_sandbox_held_why(void) {
    return confined && network_closed ? ""
                                      : "a player's script mod is held (the game plays without it): it runs only in the "
                                        "AppContainer, which this run is not in (the log's sandbox lines say why)";
}
int hos_sandbox_exit_code(void) { return exit_code; }
/* (the Mods tab's first line: hos_sandbox_note) */
static char note_text[640];
const char *hos_sandbox_note(void) { return note_text; }

static void say(const char *fmt, ...) {
    if (said_n + 2 >= sizeof said) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(said + said_n, sizeof said - said_n - 1, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    said_n += (size_t)n < sizeof said - said_n - 1 ? (size_t)n : sizeof said - said_n - 2;
    said[said_n++] = '\n';
    said[said_n] = 0;
}
void hos_sandbox_log(void) {
    void hos_log(const char *fmt, ...);
    for (char *line = said; *line;) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        if (*line) hos_log("%s", line);
        if (!end) break;
        *end = '\n';
        line = end + 1;
    }
}

/* ---- UTF-8 paths ---- */
static wchar_t *wide_of(const char *s) {
    if (!s) return NULL;
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? (wchar_t *)malloc((size_t)n * sizeof *w) : NULL;
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) != n) free(w), w = NULL;
    return w;
}
static int utf8_into(const wchar_t *w, char *out, size_t cap) {
    return w && WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) > 0;
}
static char pool[96][SBXW_PATH_MAX];   /* (the paths found: a few dozen; a full pool leaves a path out, which only denies more) */
static int pooled;
static const char *keep(const char *fmt, ...) {
    if (pooled >= (int)(sizeof pool / sizeof *pool)) return NULL;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(pool[pooled], SBXW_PATH_MAX, fmt, ap);
    va_end(ap);
    return n > 0 && n < SBXW_PATH_MAX ? pool[pooled++] : NULL;
}
static const char *env(const char *name) {
    wchar_t wn[64], w[SBXW_PATH_MAX];
    char v[SBXW_PATH_MAX];
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wn, 64)) return NULL;
    const DWORD n = GetEnvironmentVariableW(wn, w, SBXW_PATH_MAX);
    if (!n || n >= SBXW_PATH_MAX || !utf8_into(w, v, sizeof v) || !*v) return NULL;
    return keep("%s", v);
}
static DWORD attrs(const char *p) {
    wchar_t *w = wide_of(p);
    const DWORD a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    free(w);
    return a;
}
static int exists(const char *p) { return p && attrs(p) != INVALID_FILE_ATTRIBUTES; }
static int is_dir(const char *p) {
    const DWORD a = p ? attrs(p) : INVALID_FILE_ATTRIBUTES;
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
/* p made whole (against the working folder, as the game's own relative paths are) */
static const char *whole(const char *p) {
    if (!p || !*p) return NULL;
    wchar_t *w = wide_of(p), full[SBXW_PATH_MAX];
    const DWORD n = w ? GetFullPathNameW(w, SBXW_PATH_MAX, full, NULL) : 0;
    free(w);
    char out[SBXW_PATH_MAX];
    return n && n < SBXW_PATH_MAX && utf8_into(full, out, sizeof out) ? keep("%s", out) : NULL;
}
static void make_dirs(const char *p) {   /* (mkdir -p: a grant needs its folder there, as the game would make it later) */
    char path[SBXW_PATH_MAX];
    if (!sbxw_path_norm(p, path, sizeof path)) return;
    for (char *q = path + 3;; q++) {
        if (*q != '\\' && *q) continue;
        const char c = *q;
        *q = 0;
        wchar_t *w = wide_of(path);
        if (w) CreateDirectoryW(w, NULL);
        free(w);
        if (!c) break;
        *q = '\\';
    }
}
static char *read_small(const char *path, size_t cap, size_t *len) {
    wchar_t *w = wide_of(path);
    HANDLE f = w ? CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    char *t = (char *)malloc(cap + 1);
    DWORD n = 0;
    const BOOL ok = t && ReadFile(f, t, (DWORD)cap + 1, &n, NULL);
    CloseHandle(f);
    if (!ok || n > cap) return free(t), NULL;
    t[n] = 0;
    if (len) *len = n;
    return t;
}

/* ---- the files the game keeps its lists in ---- */
static int is_sep(char c) { return c == '\\' || c == '/'; }
/* a part of the profile (LONGSHOT_PROFILE, as the game side's loader reads it: game/crates/api/src/loader): its
   profile.json, the list of mods the game writes; its trust.json, read alone; its mods\, the manual mods. NULL without a
   profile: no player's mods, no list and no trust file */
static const char *profile_part(const char *name) {
    char p[SBXW_PATH_MAX];
    return longshot_profile_path(env(LONGSHOT_PROFILE), '\\', name, p, sizeof p) ? whole(p) : NULL;
}
/* the development mods' folders (LONGSHOT_DEV_MODS, joined by ';'), at most four, into out */
static void dev_mods_of(const char *out[4]) {
    const char *list = env(LONGSHOT_DEV_MODS);
    int k = 0;
    for (const char *p = list; p && *p && k < 4;) {
        const char *end = strchr(p, ';');
        const int n = end ? (int)(end - p) : (int)strlen(p);
        const char *d = n > 0 ? keep("%.*s", n, p) : NULL;
        if (d && is_dir(whole(d))) out[k++] = whole(d);
        p += n + (end ? 1 : 0);
    }
}
/* the player's .nup the RomFS is read from in place: named by the game files' index beside the image (the game folder's
   when started with nothing), read from its header now */
static const char *nup_of(const char *image, const char *game) {
    char dir[SBXW_PATH_MAX], nup[SBXW_PATH_MAX];
    snprintf(dir, sizeof dir, "%s", image ? image : game);
    if (image) {
        char *cut = NULL;
        for (char *q = dir; *q; q++)
            if (is_sep(*q)) cut = q;
        if (!cut) return NULL;
        *cut = 0;
    }
    const char *index = keep("%s\\longshot_romfs.idx", dir);
    if (index && !exists(index) && !image) index = keep("%s\\data\\longshot_romfs.idx", dir);   /* (an organized folder's, #2708) */
    return index && exists(index) && hos_romfs_index_nup_of(index, nup, sizeof nup) ? whole(nup) : NULL;
}

/* ---- the token ---- */
static int in_app_container(void) {
    HANDLE t = NULL;
    DWORD v = 0, len = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return 0;
    const BOOL ok = GetTokenInformation(t, TokenIsAppContainer, &v, sizeof v, &len);
    CloseHandle(t);
    return ok && v;
}
int hos_sandbox_in_container(void) { return in_app_container(); }
void hos_sandbox_probe(void) {
    wchar_t v[4];
    if (GetEnvironmentVariableW(L"LONGSHOT_SANDBOX_PROBE", v, 4) && in_app_container())
        TerminateProcess(GetCurrentProcess(), SBXW_PROBE_EXIT);   /* (nothing of the game has started) */
}
/* how many capabilities the token holds: 0 is no network (internetClient and the private network's are capabilities); -1 not known */
static int token_capabilities(void) {
    HANDLE t = NULL;
    uint8_t buf[4096];
    DWORD len = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return -1;
    const BOOL ok = GetTokenInformation(t, TokenCapabilities, buf, sizeof buf, &len);
    CloseHandle(t);
    return ok ? (int)((const TOKEN_GROUPS *)buf)->GroupCount : -1;
}
/* this user's SID as text (LocalFree it) */
static char *user_sid_text(void) {
    HANDLE t = NULL;
    uint8_t buf[256];
    DWORD len = 0;
    char *s = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return NULL;
    if (GetTokenInformation(t, TokenUser, buf, sizeof buf, &len)) ConvertSidToStringSidA(((TOKEN_USER *)buf)->User.Sid, &s);
    CloseHandle(t);
    return s;
}

/* ---- the AppContainer's profile (userenv.dll, looked up: Windows 8 and later) ---- */
typedef HRESULT(WINAPI *CreateProfileFn)(PCWSTR, PCWSTR, PCWSTR, PSID_AND_ATTRIBUTES, DWORD, PSID *);
typedef HRESULT(WINAPI *DeriveSidFn)(PCWSTR, PSID *);
typedef HRESULT(WINAPI *DeleteProfileFn)(PCWSTR);
static HMODULE userenv(void) {
    static HMODULE m;
    if (!m) m = LoadLibraryExW(L"userenv.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return m;
}
/* the container's SID (FreeSid it), its profile made the first time: NULL with why */
static PSID container_sid(const char **why) {
    HMODULE m = userenv();
    CreateProfileFn create = m ? (CreateProfileFn)(void *)GetProcAddress(m, "CreateAppContainerProfile") : NULL;
    DeriveSidFn derive = m ? (DeriveSidFn)(void *)GetProcAddress(m, "DeriveAppContainerSidFromAppContainerName") : NULL;
    if (!create || !derive) return *why = "this Windows has no AppContainers (userenv.dll's CreateAppContainerProfile)", NULL;
    PSID sid = NULL;
    const HRESULT hr = create(CONTAINER_NAME, L"Longshot", L"Longshot's game, confined", NULL, 0, &sid);
    if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
        if (FAILED(derive(CONTAINER_NAME, &sid))) return *why = "the AppContainer's SID could not be had", NULL;
    } else if (FAILED(hr)) {
        return *why = "the AppContainer's profile could not be made", NULL;
    }
    return sid;
}

/* ---- the grants ---- */
static int on_acl_drive(const wchar_t *w) {
    wchar_t root[MAX_PATH + 1];
    DWORD flags = 0;
    return GetVolumePathNameW(w, root, MAX_PATH) && GetVolumeInformationW(root, NULL, 0, NULL, NULL, &flags, NULL, 0) &&
           (flags & FILE_PERSISTENT_ACLS);
}
/* 2 the ACE is there already, 1 added, 0 failed (*err: the system's error, or ERROR_NOT_SUPPORTED: no ACLs on that drive) */
static int grant(const char *path, int access, PSID sid, DWORD *err) {
    *err = 0;
    wchar_t *w = wide_of(path);
    if (!w) return *err = ERROR_INVALID_NAME, 0;
    if (!on_acl_drive(w)) return free(w), *err = ERROR_NOT_SUPPORTED, 0;
    PACL old = NULL, next = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    DWORD r = GetNamedSecurityInfoW(w, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old, NULL, &sd);
    const DWORD mask = sbxw_access_mask(access), inherit = sbxw_access_inherit(access);
    int result = 0;
    for (DWORD i = 0; r == ERROR_SUCCESS && old && i < old->AceCount && !result; i++) {   /* (granted before: left as it is) */
        ACCESS_ALLOWED_ACE *ace = NULL;
        if (!GetAce(old, i, (void **)&ace) || ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE || (ace->Header.AceFlags & INHERITED_ACE)) continue;
        if (EqualSid((PSID)&ace->SidStart, sid) && (ace->Mask & mask) == mask && (ace->Header.AceFlags & inherit) == inherit) result = 2;
    }
    if (r == ERROR_SUCCESS && !result) {
        EXPLICIT_ACCESS_W ea;
        memset(&ea, 0, sizeof ea);
        ea.grfAccessPermissions = mask, ea.grfAccessMode = GRANT_ACCESS, ea.grfInheritance = inherit;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID, ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP, ea.Trustee.ptstrName = (LPWSTR)sid;
        r = SetEntriesInAclW(1, &ea, old, &next);
        /* (the ACE inherited by what the folder holds: SetNamedSecurityInfoW walks it once, the first start only) */
        if (r == ERROR_SUCCESS) r = SetNamedSecurityInfoW(w, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, next, NULL);
        if (r == ERROR_SUCCESS) result = 1;
    }
    *err = r;
    if (next) LocalFree(next);
    if (sd) LocalFree(sd);
    free(w);
    return result;
}
/* the container's ACEs on path taken back. Its DACL is rewritten only when it holds an ACE of the container's own (not
   inherited): a path the record names that never had one is left exactly as it is */
static int revoke(const char *path, PSID sid) {
    wchar_t *w = wide_of(path);
    PACL old = NULL, next = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    DWORD r = w ? GetNamedSecurityInfoW(w, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old, NULL, &sd) : ERROR_INVALID_NAME;
    int ours = 0;
    for (DWORD i = 0; r == ERROR_SUCCESS && old && i < old->AceCount && !ours; i++) {
        ACCESS_ALLOWED_ACE *ace = NULL;
        if (!GetAce(old, i, (void **)&ace) || ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE || (ace->Header.AceFlags & INHERITED_ACE)) continue;
        ours = EqualSid((PSID)&ace->SidStart, sid) != 0;
    }
    if (r == ERROR_SUCCESS && ours) {
        EXPLICIT_ACCESS_W ea;
        memset(&ea, 0, sizeof ea);
        ea.grfAccessMode = REVOKE_ACCESS;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID, ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP, ea.Trustee.ptstrName = (LPWSTR)sid;
        r = SetEntriesInAclW(1, &ea, old, &next);
        if (r == ERROR_SUCCESS) r = SetNamedSecurityInfoW(w, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, next, NULL);
    }
    if (next) LocalFree(next);
    if (sd) LocalFree(sd);
    free(w);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND || r == ERROR_PATH_NOT_FOUND;   /* (a folder gone has nothing to take back) */
}

/* ---- the folders, as the game will find them ---- */
typedef struct {
    const char *user, *romfs, *image;
    int user_chosen;   /* (the user folder is the one the game chooses itself, not --user's: the confined game is told it) */
} Found;
static void found_of(int argc, char **argv, const char *game, Found *f) {
    const char *user = NULL, *image = NULL, *romfs = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--romfs") && i + 1 < argc) romfs = argv[++i];
        else if (!strcmp(argv[i], "--user") && i + 1 < argc) user = argv[++i];
        else if ((!strcmp(argv[i], "--compile-shaders") || !strcmp(argv[i], "--mod-tests")) && i + 1 < argc) i++;
        else if (argv[i][0] == '-' && argv[i][1] == '-') continue;
        else if (!image) image = argv[i];
    }
    memset(f, 0, sizeof *f);
    const int beside = !image && (exists(keep("%s\\image.bin", game)) || exists(keep("%s\\data\\image.bin", game)));   /* (data\\: an organized folder's, #2708) */
    /* (as hos_main.c's game_main: --user, else, started with nothing, the saves' own folder user_dir_early chose before this
       (saves_dir's: %APPDATA%\Longshot, or the game folder's user\ it kept), else user\ in the working folder) */
    f->user = user ? whole(user)
            : beside ? (hos_user_dir && *hos_user_dir ? whole(hos_user_dir) : keep("%s\\user", game))
                     : whole("user");
    f->user_chosen = !user && beside;
    f->romfs = romfs ? whole(romfs) : beside ? keep("%s\\romfs", game) : NULL;
    f->image = image ? whole(image) : NULL;
}
/* (as host/options_path.c has_settings: a key=value line other than compile_shaders=) */
static int has_settings(const char *text, size_t n) {
    (void)n;
    for (const char *line = text; line && *line; line = strchr(line, '\n'), line = line ? line + 1 : NULL) {
        const char *eq = strchr(line, '='), *end = strchr(line, '\n');
        if (eq && eq != line && (!end || eq < end) && strncmp(line, "compile_shaders=", 16)) return 1;
    }
    return 0;
}
/* A file the game writes at the top of a folder it may not write: made now when it is not there, as the game would make it
   (from its old place, carry, when that has what to carry), so its grant has a file to name; the game then writes it in place
   (host/hos_atomic_file.h does so where it cannot make the stand-in beside it) */
static void prepare_file(const char *path, const char *carry, int (*worth)(const char *text, size_t n), const char *empty_text) {
    if (!path || exists(path)) return;
    size_t n = 0;
    char *text = carry && strcmp(carry, path) ? read_small(carry, LIST_MAX, &n) : NULL;
    const int take = text && worth(text, n);
    free(text);
    if (take && hos_atomic_copy_file(carry, path)) return;
    hos_atomic_write(path, empty_text, strlen(empty_text));
}
static const char *if_there(const char *p) { return exists(p) ? p : NULL; }

/* ---- the record ---- */
/* the folders never granted, nor anything above them (the plan's and a record's never list): the player's own folders,
   Windows', Program Files, ProgramData, and the record's folder; NULL-ended in out (cap at least 10) */
static void never_of(const char *record_dir, const char **out, int cap) {
    static const char *const names[] = {"USERPROFILE", "APPDATA", "LOCALAPPDATA", "SystemRoot", "ProgramFiles", "ProgramFiles(x86)",
                                        "ProgramData", "PUBLIC"};
    int n = 0;
    for (size_t i = 0; i < sizeof names / sizeof *names && n + 2 < cap; i++)
        if (env(names[i])) out[n++] = env(names[i]);
    if (record_dir && n + 1 < cap) out[n++] = record_dir;
    out[n] = NULL;
}
/* the record's file in %LOCALAPPDATA%\Longshot\sandbox (sbxw_record_dir), its folder in *dir: NULL when there is none */
static const char *record_path(const char **dir) {
    char d[SBXW_PATH_MAX];
    *dir = NULL;
    if (!sbxw_record_dir(env("LOCALAPPDATA"), d, sizeof d)) return NULL;
    *dir = keep("%s", d);
    return *dir ? keep("%s\\" RECORD_NAME, d) : NULL;
}
static void record_grants(const char *dir, const char *path, const SbxwPlan *plan, const int *added) {
    if (!dir || !path) {
        say("sandbox: no %%LOCALAPPDATA%% to record the grants in: --sandbox-revoke will not know them");
        return;
    }
    static SbxwRecord r;
    size_t n = 0;
    char *text = read_small(path, 1 << 20, &n);
    if (!text || !sbxw_record_read(text, n, &r)) memset(&r, 0, sizeof r);
    free(text);
    int more = 0;
    for (int i = 0; i < plan->n; i++) {
        if (!added[i]) continue;
        int have = 0;
        for (int k = 0; k < r.n && !have; k++) have = r.g[k].access == plan->g[i].access && sbxw_same(r.g[k].path, plan->g[i].path);
        if (have) continue;
        if (r.n >= SBXW_RECORD_MAX) {
            say("sandbox: the grants' record is full: %s is not in it, and --sandbox-revoke will not take it back", plan->g[i].path);
            continue;
        }
        snprintf(r.g[r.n].path, SBXW_PATH_MAX, "%s", plan->g[i].path);
        r.g[r.n++].access = plan->g[i].access;
        more = 1;
    }
    if (!more) return;
    make_dirs(dir);
    static char out[SBXW_RECORD_MAX * (SBXW_PATH_MAX + 32) + 512];
    const size_t len = sbxw_record_write(&r, out, sizeof out);
    if (!len || !hos_atomic_write(path, out, len)) say("sandbox: the grants could not be recorded in %s: --sandbox-revoke will not know them", path);
}
/* The grants an older start added that the broker now serves instead (the player's folders: the game folder, the user
   folder, the profile's), taken back once and dropped from the record: from this start on, no ACL of the container's is
   left on the player's folders. What the plan still grants as an ACL stays */
static void record_prune(const char *dir, const char *path, const SbxwPlan *plan, PSID sid) {
    static SbxwRecord r;
    size_t n = 0;
    char *text = dir && path ? read_small(path, 1 << 20, &n) : NULL;
    const int ok = text && sbxw_record_read(text, n, &r);
    free(text);
    if (!ok) return;
    const char *never[12];
    never_of(dir, never, 12);
    int k = 0, taken = 0, kept_back = 0;
    for (int i = 0; i < r.n; i++) {
        int acl = 0, above = 0;
        for (int j = 0; j < plan->n && !acl; j++)
            acl = !plan->g[j].brokered && plan->g[j].access == r.g[i].access && sbxw_same(plan->g[j].path, r.g[i].path);
        for (int v = 0; never[v] && !above; v++) {
            char nv[SBXW_PATH_MAX];
            above = sbxw_path_norm(never[v], nv, sizeof nv) && sbxw_under(nv, r.g[i].path);
        }
        if (acl || above) {
            r.g[k++] = r.g[i];
            continue;
        }
        if (revoke(r.g[i].path, sid)) taken++;
        else r.g[k++] = r.g[i], kept_back++;
    }
    if (!taken) return;
    r.n = k;
    static char out[SBXW_RECORD_MAX * (SBXW_PATH_MAX + 32) + 512];
    const size_t len = sbxw_record_write(&r, out, sizeof out);
    if (len) hos_atomic_write(path, out, len);
    say("sandbox: %d grants of an older start taken back (the broker opens those folders now)%s", taken,
        kept_back ? "; some could not be, and stay in the record for --sandbox-revoke" : "");
}
/* `longshot-game-process --sandbox-revoke`: the grants the record lists taken back from the container (its SID derived from its name,
   never taken from the record), but what the never list holds; the record and the profile deleted. 0 done, 1 some could not
   be, 2 no record */
static int revoke_all(void) {
    const char *dir = NULL, *path = record_path(&dir);
    static SbxwRecord r;
    size_t n = 0;
    char *text = path ? read_small(path, 1 << 20, &n) : NULL;
    const int ok = text && sbxw_record_read(text, n, &r);
    free(text);
    if (!ok) {
        printf("@@sandbox no record of grants%s%s\n", path ? " in " : "", path ? path : "");
        return 2;
    }
    const char *never[12];
    never_of(dir, never, 12);
    const int skipped = sbxw_record_keep(&r, never);
    HMODULE m = userenv();
    DeriveSidFn derive = m ? (DeriveSidFn)(void *)GetProcAddress(m, "DeriveAppContainerSidFromAppContainerName") : NULL;
    PSID sid = NULL;
    if (!derive || FAILED(derive(CONTAINER_NAME, &sid))) return printf("@@sandbox the AppContainer's SID could not be had\n"), 1;
    int failed = 0;
    for (int i = 0; i < r.n; i++)
        if (!revoke(r.g[i].path, sid)) failed++, printf("@@sandbox could not take back %s\n", r.g[i].path);
    FreeSid(sid);
    if (!failed) {
        wchar_t *w = wide_of(path);
        if (w) DeleteFileW(w);
        free(w);
        DeleteProfileFn del = m ? (DeleteProfileFn)(void *)GetProcAddress(m, "DeleteAppContainerProfile") : NULL;
        if (del) del(CONTAINER_NAME);
    }
    printf("@@sandbox %d grants taken back, %d not, %d left (at or above the player's own folders)\n", r.n - failed, failed, skipped);
    return failed ? 1 : 0;
}

/* ---- the relaunch ---- */
/* The confined game's standard handles are never the caller's: a console's handles or a pipe a shell made (PowerShell's
   redirection, a subshell's `> file 2>&1`) are objects of the caller's that a process started into an AppContainer may
   be refused while it starts, and Windows then ends it before main with 0xc0000142. This process makes its own: stdin
   NUL, stdout and stderr each an anonymous pipe whose write end the game inherits alone, and a thread of this process
   copies each to this process's own stdout and stderr (whatever they are: a console, a file, a launcher's pipe), so the
   game's output still reaches whoever reads this process's. A relay ends when the game's write end closes (every
   process of the job gone) */
static HANDLE relays[8];
static int nrelays;
typedef struct { HANDLE from, to; } Relay;
static DWORD WINAPI relay_run(void *arg) {
    Relay r = *(Relay *)arg;
    free(arg);
    char buf[4096];
    DWORD got = 0, put = 0;
    while (ReadFile(r.from, buf, sizeof buf, &got, NULL) && got) {
        for (DWORD at = 0; r.to && at < got; at += put)   /* (none to write to: read and dropped, so the game never blocks) */
            if (!WriteFile(r.to, buf + at, got - at, &put, NULL) || !put) {
                r.to = NULL;
                break;
            }
    }
    CloseHandle(r.from);
    return 0;
}
/* the game's three standard handles made (inheritable, into std[3]; its stdout and stderr pipes relayed to this
   process's): 1, 0 when a pipe or NUL could not be made */
static int std_handles(HANDLE std[3]) {
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    std[0] = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, NULL);
    if (std[0] == INVALID_HANDLE_VALUE) return std[0] = std[1] = std[2] = NULL, 0;
    static const DWORD which[2] = {STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    for (int i = 0; i < 2; i++) {
        HANDLE rd = NULL, wr = NULL;
        Relay *r = (Relay *)malloc(sizeof *r);
        if (!r || !CreatePipe(&rd, &wr, &inherit, 0) || !SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0)) {
            free(r);
            if (rd) CloseHandle(rd);
            if (wr) CloseHandle(wr);
            for (int k = 0; k <= i; k++)
                if (std[k]) CloseHandle(std[k]);
            return std[0] = std[1] = std[2] = NULL, 0;
        }
        HANDLE to = GetStdHandle(which[i]);
        r->from = rd, r->to = to && to != INVALID_HANDLE_VALUE && GetFileType(to) != FILE_TYPE_UNKNOWN ? to : NULL;
        HANDLE t = CreateThread(NULL, 64 * 1024, relay_run, r, 0, NULL);
        if (!t) CloseHandle(rd), free(r);   /* (no relay: the pipe's reader gone, the game's writes fail, and it runs on) */
        else if (nrelays < (int)(sizeof relays / sizeof *relays)) relays[nrelays++] = t;
        else CloseHandle(t);
        std[1 + i] = wr;
    }
    return 1;
}
/* the relays given time to copy what the game wrote last (its write ends closed when it ended) */
static void relays_finish(void) {
    if (nrelays) WaitForMultipleObjects((DWORD)nrelays, relays, TRUE, 3000);
    fflush(stdout), fflush(stderr);
}
/* this process's environment with sets added (sbxw_env_build), as a block for CreateProcessW: malloc'd */
static wchar_t *child_env(const char *const *sets) {
    wchar_t *block = GetEnvironmentStringsW();
    if (!block) return NULL;
    int count = 0;
    for (const wchar_t *p = block; *p; p += wcslen(p) + 1) count++;
    char **entries = (char **)calloc((size_t)count + 1, sizeof *entries);
    const char **merged = (const char **)calloc((size_t)count + 10, sizeof *merged);
    int k = 0;
    for (const wchar_t *p = block; entries && *p; p += wcslen(p) + 1) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, p, -1, NULL, 0, NULL, NULL);
        if (n <= 0 || !(entries[k] = (char *)malloc((size_t)n))) continue;
        WideCharToMultiByte(CP_UTF8, 0, p, -1, entries[k++], n, NULL, NULL);
    }
    FreeEnvironmentStringsW(block);
    wchar_t *out = NULL;
    const int m = entries && merged ? sbxw_env_build((const char *const *)entries, sets, merged, count + 10) : -1;
    if (m >= 0) {
        size_t total = 1;
        for (int i = 0; i < m; i++) total += (size_t)MultiByteToWideChar(CP_UTF8, 0, merged[i], -1, NULL, 0);
        out = (wchar_t *)malloc(total * sizeof *out);
        size_t at = 0;
        for (int i = 0; out && i < m; i++) at += (size_t)MultiByteToWideChar(CP_UTF8, 0, merged[i], -1, out + at, (int)(total - at));
        if (out) out[at] = 0;
    }
    for (int i = 0; entries && i < k; i++) free(entries[i]);
    free(entries), free(merged);
    return out;
}

/* how a confined start is made, as bits */
enum {
    START_PROBE = 1,           /* watched by this thread as its debugger, ending at main's first line */
    START_NO_EXTENSIONS = 2,   /* with Windows' legacy extension points off */
};
/* the game in the AppContainer, started: its process (its id in *pid; *job made unless there is one), NULL with why */
static HANDLE start_confined(PSID sid, const char *temp, const char *user, const char *pipe_name, HANDLE *job,
                             int how, DWORD *pid, const char **why) {
    static char reason[160];
    const int made_job = !*job;
    if (made_job) *job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
    memset(&lim, 0, sizeof lim);
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!*job || !SetInformationJobObject(*job, JobObjectExtendedLimitInformation, &lim, sizeof lim)) {
        if (*job && made_job) CloseHandle(*job), *job = NULL;
        return *why = "the job object could not be made", NULL;
    }
    static char set_pipe[SBXW_PIPE_MAX + 32], set_note[SBXW_NOTE_MAX + 32], set_tmp[SBXW_PATH_MAX + 8], set_temp[SBXW_PATH_MAX + 8];
    static char set_user[SBXW_PATH_MAX + 32], set_nup[64], set_needs[SBXW_NEEDS_MAX + 32];
    snprintf(set_pipe, sizeof set_pipe, "LONGSHOT_BROKER_PIPE=%s", pipe_name);
    snprintf(set_note, sizeof set_note, "LONGSHOT_SANDBOX_NOTE=%.*s", (int)(said_n < SBXW_NOTE_MAX ? said_n : SBXW_NOTE_MAX), said);
    const char *sets[12] = {set_pipe, set_note};
    int nset = 2;
    if (temp && is_dir(temp)) {
        snprintf(set_tmp, sizeof set_tmp, "TMP=%s", temp), snprintf(set_temp, sizeof set_temp, "TEMP=%s", temp);
        sets[nset++] = set_tmp, sets[nset++] = set_temp;
    }
    /* (the user folder the game chose and this process granted: the confined game keeps it, hos_main.c user_dir_early) */
    if (user && snprintf(set_user, sizeof set_user, "LONGSHOT_SANDBOX_USER=%s", user) < (int)sizeof set_user) sets[nset++] = set_user;
    /* (a probe: main ends at once, and its heap is a run's, not a debugged process's) */
    if (how & START_PROBE) sets[nset++] = "LONGSHOT_SANDBOX_PROBE=1", sets[nset++] = "_NO_DEBUG_HEAP=1";
    char hv[24];
    const int nup_passed = nup_handle != INVALID_HANDLE_VALUE && sbxw_handle_text((uint64_t)(uintptr_t)nup_handle, hv, sizeof hv);
    if (nup_passed) snprintf(set_nup, sizeof set_nup, SBXW_NUP_HANDLE_ENV "=%s", hv), sets[nset++] = set_nup;
    if (needs[0]) snprintf(set_needs, sizeof set_needs, SBXW_NEEDS_ENV "=%s", needs), sets[nset++] = set_needs;

    wchar_t *envblock = child_env(sets);
    wchar_t exe[MAX_PATH * 4];
    const DWORD exe_n = GetModuleFileNameW(NULL, exe, MAX_PATH * 4);   /* (the real one: the game's exe, not hos_game_path_w's) */
    const wchar_t *line = GetCommandLineW();
    wchar_t *cmd = (wchar_t *)malloc((wcslen(line) + 1) * sizeof *cmd);   /* (CreateProcessW may write into it) */
    if (cmd) wcscpy(cmd, line);
    HANDLE std[3], pass[4];
    const int have_std = std_handles(std);
    int npass = 0;
    if (have_std) pass[npass++] = std[0], pass[npass++] = std[1], pass[npass++] = std[2];
    if (nup_passed) pass[npass++] = nup_handle;   /* (the .nup's: read through it, whatever its grant did) */
    /* (a caller with no console of its own, a subshell's or a launcher's: the game gets none either, rather than a new
       console Windows would make for it inside the container. Its output goes through the relays) */
    const DWORD console = GetConsoleWindow() || GetConsoleCP() ? 0 : DETACHED_PROCESS;
    SECURITY_CAPABILITIES caps;
    memset(&caps, 0, sizeof caps);
    caps.AppContainerSid = sid, caps.Capabilities = NULL, caps.CapabilityCount = 0;   /* (none: no internetClient, no network) */
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(NULL, 3, 0, &bytes);
    LPPROC_THREAD_ATTRIBUTE_LIST list = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(bytes);
    STARTUPINFOEXW si;
    memset(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si;
    if (have_std) {
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = std[0], si.StartupInfo.hStdOutput = std[1], si.StartupInfo.hStdError = std[2];
    }
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    const int listed = list && InitializeProcThreadAttributeList(list, 3, 0, &bytes);
    DWORD64 mitigations = EXTENSION_POINT_DISABLE;   /* (other programs' DLLs put into every process kept out: tighter, never looser) */
    const int ready = envblock && cmd && exe_n && exe_n < MAX_PATH * 4 && listed &&
                      UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &caps, sizeof caps, NULL, NULL) &&
                      (!npass || UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass, sizeof(HANDLE) * (size_t)npass,
                                                           NULL, NULL)) &&
                      (!(how & START_NO_EXTENSIONS) || UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY,
                                                                                 &mitigations, sizeof mitigations, NULL, NULL));
    si.lpAttributeList = list;
    const int started = ready && CreateProcessW(exe, cmd, NULL, NULL, npass ? TRUE : FALSE,
                                                EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | console |
                                                    ((how & START_PROBE) ? DEBUG_ONLY_THIS_PROCESS : 0), envblock,
                                                NULL, &si.StartupInfo, &pi);
    DWORD err = started ? 0 : GetLastError();
    for (int i = 0; have_std && i < 3; i++) CloseHandle(std[i]);   /* (the game's own now: its relays end when it closes them) */
    if (listed) DeleteProcThreadAttributeList(list);
    free(list), free(cmd), free(envblock);
    if (started && (!AssignProcessToJobObject(*job, pi.hProcess) || ResumeThread(pi.hThread) == (DWORD)-1)) {
        err = GetLastError();
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
        pi.hProcess = NULL;
    } else if (started) {
        CloseHandle(pi.hThread);
    }
    if (!started || !pi.hProcess) {
        snprintf(reason, sizeof reason, "the game could not be started in the AppContainer (error %lu)", (unsigned long)err);
        if (made_job) CloseHandle(*job), *job = NULL;
        return *why = reason, NULL;
    }
    if (pid) *pid = pi.dwProcessId;
    return pi.hProcess;
}

/* ---- a confined game Windows could not load (host/sandbox_win_diag.h) ---- */
typedef struct { PSID sid; const char *temp, *user, *pipe_name, *game; } Launch;
static char report[3 * SBXW_DIAG_REPORT];
static size_t report_n;
/* the report written to the game folder's logs\longshot_sandbox.txt, the player's user name out: its path, NULL not
   written. The confined game may write that folder, so the file is made fresh and never through a link of its own */
static const char *write_report(const char *game) {
    const char *dir = keep("%s\\logs", game);
    if (!dir) return NULL;
    make_dirs(dir);
    const DWORD a = attrs(dir);
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_REPARSE_POINT)) return NULL;
    const char *path = keep("%s\\" REPORT_NAME, dir);
    wchar_t *w = path ? wide_of(path) : NULL;
    if (!w) return NULL;
    DeleteFileW(w);
    HANDLE f = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    free(w);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    for (const char *line = report; *line;) {
        const size_t len = strcspn(line, "\n");
        char raw[SBXW_PATH_MAX + 256], clean[SBXW_PATH_MAX + 256];
        snprintf(raw, sizeof raw, "%.*s", (int)(len < sizeof raw - 1 ? len : sizeof raw - 1), line);
        hos_log_redact(clean, sizeof clean - 2, raw);
        strcat(clean, "\r\n");
        DWORD done = 0;
        WriteFile(f, clean, (DWORD)strlen(clean), &done, NULL);
        line += len + (line[len] == '\n');
    }
    CloseHandle(f);
    return path;
}
/* what of this PC and this start a report's reader needs beside the probes */
static void facts(void) {
    HANDLE t = NULL;
    TOKEN_ELEVATION up = {0};
    DWORD len = 0, uac = 1, size = sizeof uac;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) {
        GetTokenInformation(t, TokenElevation, &up, sizeof up, &len);
        CloseHandle(t);
    }
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", L"EnableLUA",
                 RRF_RT_REG_DWORD, NULL, &uac, &size);
    wchar_t desk[128] = L"?";
    char name[256] = "?";
    GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, desk, sizeof desk, &len);
    utf8_into(desk, name, sizeof name);
    sbxw_append(report, sizeof report, &report_n, "started %s, UAC %s, desktop %s\n",
                up.TokenIsElevated ? "as administrator" : "without administrator rights", uac ? "on" : "off", name);
}
/* a probe of one way to start the game, confined, watched: 1 it reached main */
static int probe(const Launch *l, int how, const char *what) {
    static SbxwDiag d;
    HANDLE job = NULL;
    DWORD pid = 0;
    const char *why = "";
    sbxw_append(report, sizeof report, &report_n, "\n== a probe %s ==\n", what);
    HANDLE p = start_confined(l->sid, l->temp, l->user, l->pipe_name, &job, how | START_PROBE, &pid, &why);
    if (!p) return sbxw_append(report, sizeof report, &report_n, "%s\n", why), 0;
    hos_sbx_diag_watch(p, pid, PROBE_MS, &d);
    CloseHandle(p), CloseHandle(job);
    wchar_t wwin[MAX_PATH];
    char win[MAX_PATH * 3] = "";
    if (GetWindowsDirectoryW(wwin, MAX_PATH)) utf8_into(wwin, win, sizeof win);
    sbxw_diag_report(&d, win, l->game, report + report_n, sizeof report - report_n);
    report_n += strlen(report + report_n);
    return sbxw_diag_reached(&d);
}
/* The confined game ended with first before it ran: probed, and started again confined if a probe of it loaded (its
   broker served, exit_code its run's). It is never started unconfined: when nothing loads, the start ends with the
   loader's status, the report written and the player told where */
static void recover(const Launch *l, void *pipe, HANDLE job, uint32_t first) {
    const UINT mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);   /* (no box of Windows' for a probe) */
    report_n = 0;
    sbxw_append(report, sizeof report, &report_n,
                "longshot's sandbox: Windows ended the confined game with 0x%08lx (%s) before it ran\n%s",
                (unsigned long)first, sbxw_loader_status(first), said);
    facts();
    const int as_was = probe(l, 0, "as the game was started");
    const int without = as_was ? 0 : probe(l, START_NO_EXTENSIONS, "with Windows' legacy extension points off");
    const int retry = sbxw_retry(as_was, without);
    const char *path = write_report(l->game);
    SetErrorMode(mode | SEM_FAILCRITICALERRORS);
    if (retry != SBXW_RETRY_NONE) {
        say("sandbox: the confined game could not be loaded (0x%08lx); starting it again, still confined%s (%s)",
            (unsigned long)first,
            retry == SBXW_RETRY_NO_EXTENSIONS ? ", without Windows' legacy extension points: other programs' hooks stay out" : "",
            path ? path : "the report could not be written");
        const char *why = "";
        HANDLE p = start_confined(l->sid, l->temp, l->user, l->pipe_name, &job,
                                  retry == SBXW_RETRY_NO_EXTENSIONS ? START_NO_EXTENSIONS : 0, NULL, &why);
        if (p) exit_code = hos_broker_win_serve(pipe, l->pipe_name, job, p, l->sid, l->game);
        else sbxw_append(report, sizeof report, &report_n, "\n%s\n", why);
        if (p && !sbxw_never_ran((uint32_t)exit_code, hos_broker_win_reached())) {
            SetErrorMode(mode);
            return;
        }
        sbxw_append(report, sizeof report, &report_n, "\nstarted again, it could not be loaded either (0x%08lx)\n",
                    (unsigned long)(uint32_t)exit_code);
        path = write_report(l->game);
    }
    SetErrorMode(mode);
    fprintf(stderr, "%s\nsandbox: the confined game could not be loaded: the game does not start (%s)\n", report,
            path ? path : "the report could not be written");
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (!err || err == INVALID_HANDLE_VALUE || GetFileType(err) == FILE_TYPE_UNKNOWN) {   /* (a player's start: no one reads stderr) */
        static char text[SBXW_PATH_MAX + 512];
        snprintf(text, sizeof text,
                 "Longshot could not start in its sandbox: Windows ended the game with 0x%08lx before it ran.\n\n%s%s\n\n"
                 "Please attach that file to a bug report. HOS_SANDBOX=0 starts the game without the sandbox.",
                 (unsigned long)first, path ? "What failed is written in:\n" : "The report could not be written.", path ? path : "");
        wchar_t *w = wide_of(text);
        if (w) MessageBoxW(NULL, w, L"Longshot", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
        free(w);
    }
}

/* 1 this process served the confined game as its broker and the run is over (exit_code set); 0 a step failed (*why) */
static int relaunch(int argc, char **argv, const char *game, const char **why) {
    static char reason[SBXW_PATH_MAX + 160];
    Found f;
    found_of(argc, argv, game, &f);
    PSID sid = container_sid(why);
    if (!sid) return 0;
    char *sid_text = NULL, *user_sid = user_sid_text();
    int served = 0;
    if (!ConvertSidToStringSidA(sid, &sid_text) || !user_sid) {
        *why = "the SIDs could not be written as text";
        goto done;
    }
    /* the files the game writes at the top of folders it may not write, made first: the settings, the profile's
       profile.json, the items journal (the user folder's), language.txt; and the profile's trust.json, which it reads */
    const char *options = hos_options_file()[0] ? hos_options_file() : NULL;
    /* (settings.toml made empty: the game reads an empty one as none, and an older Longshot's file beside it into it, settings_file.rs
       OLD_FILES; never copied over, the old file's lines are not TOML) */
    prepare_file(options, NULL, has_settings, "");
    const char *mods_list = profile_part("profile.json");
    char items[SBXW_PATH_MAX];   /* (the mods' items journal, the user folder's: sbxw_plan grants it, once it is there) */
    static char trust[SBXW_PATH_MAX + 16];   /* (trust.json: read by the game alone; the broker keeps it) */
    const char *trust_at = profile_part("trust.json");
    snprintf(trust, sizeof trust, "%s", trust_at ? trust_at : "");
    hos_broker_trust_file(trust);
    make_dirs(f.user);   /* (the user folder first, for the journal: the game makes it at its start, which is now inside) */
    prepare_file(mods_list, NULL, NULL, "{\n  \"mods\": []\n}\n");
    if (trust[0]) prepare_file(trust, NULL, NULL, "{\n  \"mods\": []\n}\n");
    if (sbxw_items_file(f.user, items, sizeof items)) prepare_file(items, NULL, NULL, "");
    hos_language_txt_ensure();

    SbxwInput in;
    memset(&in, 0, sizeof in);
    in.game_dir = game, in.user_dir = f.user;
    in.organized = exists(keep("%s\\data\\image.bin", game));   /* (#2708's layout: sbxw_game_subdir) */
    {   /* (the exe's own folder: bin\, or the game folder for a development build) */
        static char program[SBXW_PATH_MAX];
        wchar_t wexe[MAX_PATH * 4];
        DWORD e = GetModuleFileNameW(NULL, wexe, MAX_PATH * 4);
        while (e && wexe[e - 1] != L'\\' && wexe[e - 1] != L'/') e--;
        if (e > 1 && e < MAX_PATH * 4) wexe[e - 1] = 0;
        if (e > 1 && utf8_into(wexe, program, sizeof program)) in.program_dir = program;
    }
    in.save_dir = hos_save_dir_chosen();   /* (the profile's saves/: chosen and made before this, hos_main.c main) */
    if (in.save_dir && hos_save_dir_share_root(in.save_dir)) {   /* (a container has no network: its saves would fail) */
        *why = "the profile's saves folder is on a network share, which the AppContainer cannot reach (it has no network)";
        goto done;
    }
    {   /* (the settings' own folder, a profile's settings\ or the game folder's without one: written whole beside the file, never
           the file alone in place) */
        static char settings_dir[SBXW_PATH_MAX];
        if (longshot_settings_folder_of(options, settings_dir, sizeof settings_dir) && is_dir(settings_dir))
            in.settings_dir = settings_dir;
    }
    in.mods_list = if_there(mods_list), in.mods_trust = trust[0] ? if_there(trust) : NULL;
    in.mods_dir = is_dir(profile_part("mods")) ? profile_part("mods") : NULL;
    dev_mods_of(in.dev_mods);
    {   /* (the builder's mod store, read: its blobs\ and versions\) */
        const char *store = whole(env("LONGSHOT_MOD_STORE"));
        const char *blobs = store ? keep("%s\\blobs", store) : NULL, *versions = store ? keep("%s\\versions", store) : NULL;
        in.mod_store[0] = blobs && is_dir(blobs) ? blobs : NULL;
        in.mod_store[1] = versions && is_dir(versions) ? versions : NULL;
    }
    in.romfs = is_dir(f.romfs) ? f.romfs : NULL;
    in.image = f.image && exists(f.image) ? f.image : NULL;
    in.nup = nup_of(f.image, game);
    in.local_appdata = env("LOCALAPPDATA");
    in.nfc_dir = whole(hos_nfc_dir());
    /* (the renderer's shader store, as gpu/vk/spirv_pack.h default_dir finds it; 0: none) */
    const char *store = env("LONGSHOT_SHADER_STORE");
    in.shader_store = store ? (strcmp(store, "0") ? whole(store) : NULL)
                            : env("LOCALAPPDATA") ? keep("%s\\Longshot\\shaders", env("LOCALAPPDATA")) : NULL;
    const char *ngx = env("LOCALAPPDATA") ? keep("%s\\Longshot\\ngx", env("LOCALAPPDATA")) : NULL;
    in.dlss_dirs[0] = is_dir(ngx) ? ngx : NULL;
    in.dlss_dirs[1] = is_dir(whole(env("RX_VK_DLSS_DIR"))) ? whole(env("RX_VK_DLSS_DIR")) : NULL;
    const char *record_dir = NULL, *record = record_path(&record_dir);
    const char *never[12];
    never_of(NULL, never, 12);
    for (int i = 0; i < 8 && never[i]; i++) in.never[i] = never[i];
    in.record_dir = record_dir;   /* (no grant at or above the record: the container never changes it) */
    in.extra_read[0] = if_there(whole(env("HOS_ENV_FILE")));
    in.extra_read[1] = if_there(whole(env("SDL_GAMECONTROLLERCONFIG_FILE")));
    static SbxwPlan plan;
    if (!sbxw_plan(&in, &plan)) {
        *why = "the game folder is not on a drive this sandbox can grant (a share, or a path Windows takes otherwise)";
        goto done;
    }
    for (int i = 0; i < plan.ndropped; i++) say("sandbox: not granted: %s (%s)", plan.dropped[i].path, plan.dropped[i].why);
    /* (the .nup opened here, as host/romfs_index.c opens it, and inherited: the confined game reads through this handle
       whatever the .nup's grant does, host/sandbox_win_plan.h "the .nup's handle") */
    unprotected[0] = needs[0] = 0;
    if (in.nup) {
        SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
        wchar_t *w = wide_of(in.nup);
        nup_handle = w ? CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING,
                                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL)
                       : INVALID_HANDLE_VALUE;
        free(w);
        if (nup_handle == INVALID_HANDLE_VALUE)
            say("sandbox: the .nup %s could not be opened here (error %lu): the confined game opens it itself",
                in.nup, (unsigned long)GetLastError());
    }
    /* (what the confined game must read, probed at its start: the game folder, its user folder, the RomFS or the .nup when
       no handle carries it, an image from elsewhere) */
    sbxw_needs_add(needs, sizeof needs, game);
    if (f.user && is_dir(f.user)) sbxw_needs_add(needs, sizeof needs, f.user);
    if (in.romfs) sbxw_needs_add(needs, sizeof needs, in.romfs);
    if (in.image) sbxw_needs_add(needs, sizeof needs, in.image);
    if (in.nup && nup_handle == INVALID_HANDLE_VALUE) sbxw_needs_add(needs, sizeof needs, in.nup);

    /* the broker's roots first (the player's folders: no ACL changed), each folder made first; then the grants that stay
       ACLs. A folder's grant that fails is a failure (the game would not run, or not save); a file's, or a folder's that is
       not there, is said and left (that setting is then not kept) */
    static int added[SBXW_GRANTS_MAX];
    int fresh = 0, failed = 0, rooted = 0;
    bfw_roots_clear();
    for (int i = 0; i < plan.n; i++) {
        const SbxwGrant *g = &plan.g[i];
        if (!g->brokered) continue;
        if (g->make) make_dirs(g->path);
        if (!exists(g->path) && !sbxw_access_is_file(g->access)) continue;
        if (!bfw_root(g->path, g->access)) {
            say("sandbox: not served: %s (its folder could not be opened here)", g->path);
            continue;
        }
        rooted++;
        wchar_t *w = wide_of(g->path);
        if (w && !on_acl_drive(w)) sbxw_drive_note(unprotected, sizeof unprotected, g->path);
        free(w);
        say("sandbox: allowed %s %s (%s), through the broker", sbxw_access_name(g->access), g->path, g->why);
    }
    record_prune(record_dir, record, &plan, sid);
    for (int i = 0; i < plan.n && !failed; i++) {
        const SbxwGrant *g = &plan.g[i];
        added[i] = 0;
        if (g->brokered) continue;
        if (g->make) make_dirs(g->path);
        else if (!exists(g->path)) continue;   /* (a cache not made: nothing to grant) */
        DWORD err = 0;
        const int r = grant(g->path, g->access, sid, &err);
        added[i] = r == 1, fresh += r == 1;
        if (r) {
            say("sandbox: allowed %s %s (%s)%s", sbxw_access_name(g->access), g->path, g->why, r == 2 ? ", granted before" : "");
            continue;
        }
        switch (sbxw_grant_failed(g->access, exists(g->path), (uint32_t)err)) {
        case SBXW_GF_NO_ACLS:   /* (no permissions there to grant, nor to keep anyone out: the confined game probes it reads them) */
            sbxw_drive_note(unprotected, sizeof unprotected, g->path);
            say("sandbox: not granted: %s is on a drive with no permissions (FAT32 or exFAT): skipped; the confined game reads "
                "it as any program may, and files on that drive are NOT protected from mods", g->path);
            break;
        case SBXW_GF_SAY:
            say("sandbox: not granted: %s (error %lu%s)", g->path, (unsigned long)err,
                err == ERROR_ACCESS_DENIED ? ": this account may not change its permissions" : "");
            break;
        default:
            snprintf(reason, sizeof reason, "%s could not be granted to the AppContainer (error %lu%s)", g->path, (unsigned long)err,
                     err == ERROR_ACCESS_DENIED ? ": this account may not change the program folder's permissions, which Windows "
                                                  "needs to load the game in the container" : "");
            *why = reason, failed = 1;
        }
    }
    record_grants(record_dir, record, &plan, added);   /* (what was added is recorded, a start that failed half way too) */
    if (failed) goto done;
    if (unprotected[0])
        say("sandbox: WARNING: files on %s are not protected from mods (a drive with no permissions: FAT32 or exFAT); the "
            "game runs confined, a player's script mods with it. NTFS keeps them out", unprotected);
    if (!rooted) {
        *why = "the broker could not open the game folder";
        goto done;
    }
    if (fresh && record) say("sandbox: %d grants added this start, recorded in %s (longshot --sandbox-revoke takes them back)", fresh, record);

    /* the broker's pipe, before the game: it connects at its first instructions */
    char name[SBXW_PIPE_MAX];
    unsigned int r1 = 0, r2 = 0;
    void *pipe = NULL;
    if (rand_s(&r1) || rand_s(&r2) || !sbxw_pipe_name(name, sizeof name, GetCurrentProcessId(), (uint64_t)r1 << 32 | r2) ||
        !hos_broker_win_listen(name, user_sid, sid_text, &pipe)) {
        *why = "the broker's pipe could not be made";
        goto done;
    }
    const size_t before = said_n;
    say("sandbox: confined (an AppContainer with no capabilities: no network; the player's folders opened through the broker, "
        "no permission changed on them: the game folder read, its own folders written; HOS_SANDBOX=0 turns it off, for "
        "debugging; docs/dev/reference/sandbox.md)");
    HANDLE job = NULL;
    const Launch launch = {sid, f.user ? keep("%s\\temp", f.user) : NULL, f.user_chosen ? f.user : NULL, name, game};
    HANDLE game_process = start_confined(sid, launch.temp, launch.user, name, &job, 0, NULL, why);
    if (!game_process) {
        said_n = before, said[said_n] = 0;   /* (not confined after all) */
        CloseHandle((HANDLE)pipe);
        goto done;
    }
    exit_code = hos_broker_win_serve(pipe, name, job, game_process, sid, game);
    /* (the confined game could not read what it needs, its stderr said which: the start ends there, never again unconfined.
       A native mod's exit with the same code later only gets this line too) */
    if ((uint32_t)exit_code == SBXW_NEED_EXIT)
        fprintf(stderr, "sandbox: the confined game could not read a folder or file it needs (named above; a drive with no "
                        "permissions to grant, FAT32 or exFAT, may refuse an AppContainer): it does not start. Move the game to "
                        "an NTFS drive, or HOS_SANDBOX=0 runs it unconfined, for debugging\n");
    served = 1;   /* (the job, the game's handle and the SID stay until the process ends: the broker's threads may still hold them) */
    if (sbxw_never_ran((uint32_t)exit_code, hos_broker_win_reached())) recover(&launch, pipe, job, (uint32_t)exit_code);
    relays_finish();
done:
    if (!served && nup_handle != INVALID_HANDLE_VALUE) CloseHandle(nup_handle), nup_handle = INVALID_HANDLE_VALUE;
    if (sid_text) LocalFree(sid_text);
    if (user_sid) LocalFree(user_sid);
    if (!served) FreeSid(sid);
    return served;
}

/* (inside the container) connected to the broker, mods' network told to use it, the outer process's lines kept for the log */
static void inside(void) {
    char note[SBXW_NOTE_MAX * 3 + 1];
    static wchar_t w[SBXW_NOTE_MAX + 1];
    const DWORD n = GetEnvironmentVariableW(L"LONGSHOT_SANDBOX_NOTE", w, SBXW_NOTE_MAX + 1);
    if (n && n <= SBXW_NOTE_MAX && utf8_into(w, note, sizeof note))
        for (char *line = note; line && *line;) {
            char *end = strchr(line, '\n');
            const size_t len = end ? (size_t)(end - line) : strlen(line);
            if (sbxw_note_line_ok(line, len)) say("%.*s", (int)len, line);
            if (sbxw_note_line_ok(line, len) && len > 26 && !strncmp(line, "sandbox: WARNING: files on ", 27))
                snprintf(note_text, sizeof note_text, "Sandbox partial: files on %.*s", (int)(len - 27 < 500 ? len - 27 : 500), line + 27);
            line = end ? end + 1 : NULL;
        }
    confined = 1;
    const int caps = token_capabilities();
    network_closed = caps == 0;
    const int broker = hos_broker_launch(NULL);
    /* (the game's file layer: a file of the player's folders Windows refuses the container is asked of the broker. Before
       anything opens a file of the game's: the log is opened after this) */
    const int layer = broker && hos_file_hooks_install();
    /* (what it must read, through the layer: one it cannot ends it, and the start with it) */
    static char list[SBXW_NEEDS_MAX];
    const DWORD ln = GetEnvironmentVariableA(SBXW_NEEDS_ENV, list, sizeof list);
    size_t at = 0;
    char need[SBXW_PATH_MAX];
    while (ln && ln < sizeof list && sbxw_needs_next(list, &at, need, sizeof need)) {
        wchar_t *w = wide_of(need);
        HANDLE h = w ? CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS, NULL)
                     : INVALID_HANDLE_VALUE;
        const DWORD e = GetLastError();
        free(w);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            continue;
        }
        fprintf(stderr, "sandbox: the confined game cannot read %s (error %lu): it does not start\n", need, (unsigned long)e);
        fflush(stderr);
        TerminateProcess(GetCurrentProcess(), SBXW_NEED_EXIT);
    }
    SetEnvironmentVariableA(SBXW_NEEDS_ENV, NULL);

#if BROKER_HAS_NET
    bnet_use_broker(hos_broker_running, hos_broker_net_channel);   /* (no broker: running says 0, and no link) */
#endif
    if (!broker && !getenv("LONGSHOT_BROKER_PIPE"))
        say("sandbox: in an AppContainer that is not Longshot's (no broker): no links or mods' network and local IPC");
    else if (!broker)
        say("sandbox: the broker could not be reached: no links or mods' network and local IPC");
    else
        say("sandbox: in the AppContainer, its broker reached (the player's files%s, links and folders, mods' network and local IPC)",
            layer ? "" : ": NOT reached, this Windows lacks a file function the layer replaces");
    if (caps != 0)   /* (host/hos_main.c game_set_confined: a container with no capability, or none of a player's scripts) */
        say("sandbox: the AppContainer holds %d capabilities (or they could not be read): the network may be open, and a "
            "player's script mod is held (the game plays without it)", caps);
}

// doc: docs/dev/reference/sandbox.md#windows
int hos_sandbox_start(int argc, char **argv) {
    const char *value = getenv("HOS_SANDBOX");
    const int mode = sbx_mode_of(value);
    int prepare = 0;
    const int revoke_run = argc >= 2 && !strcmp(argv[1], "--sandbox-revoke");
    for (int i = 1; i < argc; i++) prepare |= !strcmp(argv[i], "--prepare-shaders");
    char game[SBXW_PATH_MAX];
    wchar_t wgame[MAX_PATH * 4];
    DWORD g = hos_game_path_w(wgame, MAX_PATH * 4);
    while (g && wgame[g - 1] != L'\\' && wgame[g - 1] != L'/') g--;
    if (g > 1) wgame[g - 1] = 0;
    if (g <= 1 || !utf8_into(wgame, game, sizeof game)) snprintf(game, sizeof game, ".");
    const int contained = in_app_container();
    switch (sbxw_decide(mode, contained, prepare, revoke_run)) {
    case SBXW_REVOKE:   /* (a --user after it is taken and left: the record is the PC's, not a user folder's) */
        exit_code = revoke_all();
        return 1;
    case SBXW_INSIDE: inside(); return 0;
    case SBXW_RUN:
        if (prepare) return 0;
        say("sandbox: off (HOS_SANDBOX=%s): the game runs with everything its user can do, and so do a player's script mods",
            value);
        snprintf(note_text, sizeof note_text, "Sandbox off (HOS_SANDBOX=%s): the game and a player's script mods run with "
                 "everything your account can do", value ? value : "");
        return 0;
    default: break;
    }
    say("sandbox: confining the game in an AppContainer (%s)", sbx_mode_name(mode));
    const char *why = "a step failed";
    if (relaunch(argc, argv, game, &why)) return 1;
    say("sandbox: not confined: %s", why);
    if (!sbxw_failure_goes_on(mode)) {
        fprintf(stderr, "%s", said);
        fprintf(stderr, "sandbox: the game could not be confined, and it never starts unconfined: it does not start "
                        "(HOS_SANDBOX=0 runs it unconfined, for debugging)\n");
        return -1;
    }
    snprintf(note_text, sizeof note_text, "Sandbox off: %s. The game runs unconfined and a player's script mods are held", why);
    return 0;
}
#else
typedef int sandbox_windows_unused;   /* (Linux: host/sandbox_linux.c) */
#endif
