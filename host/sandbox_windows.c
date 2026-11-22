/* (longshot, Windows) The process sandbox on Windows (docs/dev/reference/sandbox.md#windows, spec 12.2): while a script mod is
   on (the same rule as Linux's, and HOS_SANDBOX the same: unset, 1, 0, strict), the game starts itself again inside an
   AppContainer and the first process stays outside as its broker (host/broker_windows.c).

   - A plain AppContainer ("Longshot.Game", CreateAppContainerProfile once, DeriveAppContainerSidFromAppContainerName after),
     not a Less Privileged one (LPAC): an LPAC loses what ALL APPLICATION PACKAGES is given, the GPU drivers' and the audio
     stack's registry and device access among it. **No capability**: not internetClient, nor any other, so the confined
     game has no network (spec 12.5), and no device class beyond what every AppContainer has.
   - The relaunch: CreateProcessW of this executable with the same command line, STARTUPINFOEX holding
     PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES (the container's SID, no capability) and PROC_THREAD_ATTRIBUTE_HANDLE_LIST
     (the standard handles alone, so a launcher that reads the game's output still does), suspended, put in a job object
     (KILL_ON_JOB_CLOSE: a launcher that ends this process ends the confined game too), then let go. Its environment is this
     one with LONGSHOT_BROKER_PIPE (the broker's pipe), LONGSHOT_SANDBOX_NOTE (these lines, for its log) and TMP/TEMP (the
     user folder's temp\). This process then serves the broker until every process of the job has ended, and ends with the
     confined game's exit code.
   - Files: the container's SID is granted, by an ACE this process adds with SetNamedSecurityInfoW (the confined game cannot
     grant itself anything), read on the game folder, write on the game's own folders, the user folder's, the drivers' shader
     caches and the NFC tags', and write in place on the settings file, mods.json, the mods' items journal and language.txt
     (host/sandbox_win_plan.h has the list and its rules). An ACE there already is left; one added is written to the user folder's
     sandbox_grants.txt, and `longshot --sandbox-revoke [--user <folder>]` (for the launcher, at uninstall or when the player
     turns the sandbox off) takes those back and deletes the profile.
   - A failure at any step (no userenv.dll, a folder on a drive with no ACLs such as exFAT, a folder this user may not change
     the ACL of, the pipe, the job, the process) leaves the game unconfined, as it would have been, with a line in its log
     saying which; HOS_SANDBOX=strict ends the start instead.

   Inside the container (the token says TokenIsAppContainer), hos_sandbox_start only connects to the broker, tells mods'
   network to use it (bnet_use_broker), and logs what the outer process did. A process already in an AppContainer that is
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
#include "broker_net.h"
#include "hos_atomic_file.h"
#include "mods_list.h"
#include "mods_trust.h"   /* (mods-trust.json: read by the game, kept by the broker) */
#include "mod_archive.h"   /* (a package's mod.json: script_mod_in) */
#include "options_path.h"
#include "sandbox_win_plan.h"

#ifndef PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES   /* (winbase.h has it from _WIN32_WINNT 0x0602; the game runs on 10 and 11) */
#define PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES 0x00020009u   /* (ProcThreadAttributeValue(9, FALSE, TRUE, FALSE)) */
#endif
#define CONTAINER_NAME L"Longshot.Game"
#define RECORD_NAME "sandbox_grants.txt"

void hos_language_txt_ensure(void);   /* (host/nn_applet.c) */
const char *hos_nfc_dir(void);        /* (host/nn_nfp.c) */

static int confined, network_closed, exit_code;
static char said[SBXW_NOTE_MAX + 1024];
static size_t said_n;

int hos_sandbox_confined(void) { return confined; }
int hos_sandbox_network_closed(void) { return network_closed; }
int hos_sandbox_exit_code(void) { return exit_code; }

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
static char pool[64][SBXW_PATH_MAX];   /* (the paths found: a few dozen; a full pool leaves a path out, which only denies more) */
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

/* ---- is a script mod on? (spec 5.2: a mod.json with a "runtime"; as host/sandbox_linux.c and host/mods.c find mods) ---- */
static int listed_in(const char *id, void *ctx) {
    const ModsList *list = (const ModsList *)ctx;
    for (int i = 0; list && i < list->nmods; i++)
        if (!strcmp(list->mods[i].id, id)) return list->mods[i].enabled;
    return -1;
}
/* a package (a .lsmod or .zip, path UTF-8), as host/sandbox_linux.c script_package: 1 when its mod.json says a script mod
   that is on */
static int script_package(const char *path, const char *name, const ModsList *list) {
    char why[MOD_ARCHIVE_WHY], id[SBXW_PATH_MAX + 8];
    ModArchive *a = mod_archive_open(path, NULL, why, sizeof why);
    if (!a) return 0;
    void *data = NULL;
    size_t size = 0;
    const int has = mod_archive_has_manifest(a);
    const int read = has && mod_archive_read(a, mod_archive_find(a, "mod.json"), 1 << 20, &data, &size, why, sizeof why);
    mod_archive_close(a);
    if (!has) return 0;
    snprintf(id, sizeof id, "local/%s", name);
    char *text = read ? (char *)realloc(data, size + 1) : NULL;
    if (read && !text) free(data);
    if (text) text[size] = 0;
    const int on = sbx_script_on(text, size, id, listed_in, (void *)list);
    free(text);
    return on;
}
static int script_mod_in(const char *dir, const char *name, int depth, const ModsList *list) {
    char manifest[SBXW_PATH_MAX + 16];
    snprintf(manifest, sizeof manifest, "%s\\mod.json", dir);
    size_t n = 0;
    char *text = read_small(manifest, 1 << 20, &n);
    if (text || exists(manifest)) {
        char id[SBXW_PATH_MAX + 8];
        snprintf(id, sizeof id, "local/%s", name);
        const int on = sbx_script_on(text, n, id, listed_in, (void *)list);
        free(text);
        return on;
    }
    if (depth >= 4) return 0;
    char pattern[SBXW_PATH_MAX + 4];
    snprintf(pattern, sizeof pattern, "%s\\*", dir);
    wchar_t *wp = wide_of(pattern);
    WIN32_FIND_DATAW fd;
    HANDLE h = wp ? FindFirstFileW(wp, &fd) : INVALID_HANDLE_VALUE;
    free(wp);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int on = 0;
    do {
        char leaf[SBXW_PATH_MAX];
        const int folder = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!utf8_into(fd.cFileName, leaf, sizeof leaf) || (!folder && !sbx_package_name(leaf))) continue;
        if (leaf[0] == '.' || leaf[0] == '-' || leaf[0] == '_') continue;
        char sub[SBXW_PATH_MAX], sub_name[SBXW_PATH_MAX];
        if (snprintf(sub, sizeof sub, "%s\\%s", dir, leaf) >= (int)sizeof sub) continue;
        snprintf(sub_name, sizeof sub_name, "%s%s%s", name, *name ? "/" : "", leaf);
        on = folder ? script_mod_in(sub, sub_name, depth + 1, list) : script_package(sub, sub_name, list);
    } while (!on && FindNextFileW(h, &fd));
    FindClose(h);
    return on;
}
/* mods.json's place, as host/mods.c state_file chooses it: HOS_MODS_LIST's (the launcher's list for an instance), else beside
   the settings file, else the game folder's */
static const char *mods_list_path(const char *game) {
    if (env("HOS_MODS_LIST")) return whole(env("HOS_MODS_LIST"));
    const char *options = hos_options_file();
    const char *slash = options && options[0] ? strrchr(options, '\\') : NULL;
    const char *fwd = options && options[0] ? strrchr(options, '/') : NULL;
    if (fwd > slash) slash = fwd;
    return slash ? keep("%.*s\\mods.json", (int)(slash - options), options) : keep("%s\\mods.json", game);
}
static const char *mods_root(const char *game) { return env("HOS_MODS") ? whole(env("HOS_MODS")) : keep("%s\\mods", game); }
static int script_mod_on(const char *game) {
    const char *root = mods_root(game);
    if (!is_dir(root)) return 0;
    ModsList list;
    memset(&list, 0, sizeof list);
    size_t n = 0;
    char *text = read_small(mods_list_path(game), MODS_LIST_MAX, &n);
    const char *why = NULL;
    const int have = text && mods_list_parse(&list, text, n, &why);
    free(text);
    const int on = script_mod_in(root, "", 0, have ? &list : NULL);
    if (have) mods_list_free(&list);
    return on;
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
    const HRESULT hr = create(CONTAINER_NAME, L"Longshot", L"Longshot's game, confined while a script mod is on", NULL, 0, &sid);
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
static int revoke(const char *path, PSID sid) {
    wchar_t *w = wide_of(path);
    PACL old = NULL, next = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    DWORD r = w ? GetNamedSecurityInfoW(w, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old, NULL, &sd) : ERROR_INVALID_NAME;
    if (r == ERROR_SUCCESS) {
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
    const int beside = !image && exists(keep("%s\\image.bin", game));
    /* (as hos_main.c's game_main: --user, else the game folder's user\ when started with nothing, else user\ in the working folder) */
    f->user = user ? whole(user) : beside ? keep("%s\\user", game) : whole("user");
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
static int is_mods_list(const char *text, size_t n) {
    ModsList list;
    memset(&list, 0, sizeof list);
    const char *why = NULL;
    const int ok = mods_list_parse(&list, text, n, &why);
    if (ok) mods_list_free(&list);
    return ok;
}
/* A file the game writes at the top of a folder it may not write: made now when it is not there, as the game would make it
   (from its old place, carry, when that has what to carry), so its grant has a file to name; the game then writes it in place
   (host/hos_atomic_file.h does so where it cannot make the stand-in beside it) */
static void prepare_file(const char *path, const char *carry, int (*worth)(const char *text, size_t n), const char *empty_text) {
    if (!path || exists(path)) return;
    size_t n = 0;
    char *text = carry && strcmp(carry, path) ? read_small(carry, MODS_LIST_MAX, &n) : NULL;
    const int take = text && worth(text, n);
    free(text);
    if (take && hos_atomic_copy_file(carry, path)) return;
    hos_atomic_write(path, empty_text, strlen(empty_text));
}
static const char *if_there(const char *p) { return exists(p) ? p : NULL; }

/* ---- the record ---- */
static void record_grants(const char *user, const char *sid, const SbxwPlan *plan, const int *added) {
    const char *path = user ? keep("%s\\" RECORD_NAME, user) : NULL;
    if (!path) return;
    static SbxwRecord r;
    size_t n = 0;
    char *text = read_small(path, 1 << 20, &n);
    if (!text || !sbxw_record_read(text, n, &r) || strcmp(r.sid, sid)) memset(&r, 0, sizeof r);
    free(text);
    snprintf(r.sid, sizeof r.sid, "%s", sid);
    int more = 0;
    for (int i = 0; i < plan->n; i++) {
        if (!added[i]) continue;
        int have = 0;
        for (int k = 0; k < r.n && !have; k++) have = r.g[k].access == plan->g[i].access && sbxw_same(r.g[k].path, plan->g[i].path);
        if (have || r.n >= SBXW_RECORD_MAX) continue;
        snprintf(r.g[r.n].path, SBXW_PATH_MAX, "%s", plan->g[i].path);
        r.g[r.n++].access = plan->g[i].access;
        more = 1;
    }
    if (!more) return;
    static char out[SBXW_RECORD_MAX * (SBXW_PATH_MAX + 32) + 512];
    const size_t len = sbxw_record_write(&r, out, sizeof out);
    if (!len || !hos_atomic_write(path, out, len)) say("sandbox: the grants could not be recorded in %s: --sandbox-revoke will not know them", path);
}
/* `longshot --sandbox-revoke [--user <folder>]`: the grants the record lists taken back, the profile deleted. 0 done, 1 some
   could not be, 2 no record */
static int revoke_all(const char *user) {
    const char *path = user ? keep("%s\\" RECORD_NAME, user) : NULL;
    static SbxwRecord r;
    size_t n = 0;
    char *text = path ? read_small(path, 1 << 20, &n) : NULL;
    const int ok = text && sbxw_record_read(text, n, &r);
    free(text);
    if (!ok) {
        printf("@@sandbox no record of grants%s%s\n", path ? " in " : "", path ? path : "");
        return 2;
    }
    PSID sid = NULL;
    if (!ConvertStringSidToSidA(r.sid, &sid)) return printf("@@sandbox the record's SID is not one\n"), 1;
    int failed = 0;
    for (int i = 0; i < r.n; i++)
        if (!revoke(r.g[i].path, sid)) failed++, printf("@@sandbox could not take back %s\n", r.g[i].path);
    LocalFree(sid);
    if (!failed) {
        wchar_t *w = wide_of(path);
        if (w) DeleteFileW(w);
        free(w);
        HMODULE m = userenv();
        DeleteProfileFn del = m ? (DeleteProfileFn)(void *)GetProcAddress(m, "DeleteAppContainerProfile") : NULL;
        if (del) del(CONTAINER_NAME);
    }
    printf("@@sandbox %d grants taken back, %d not\n", r.n - failed, failed);
    return failed ? 1 : 0;
}

/* ---- the relaunch ---- */
/* the standard handles worth passing (a file, a pipe, a console), each once, made inheritable: their count */
static int std_handles(HANDLE out[3], HANDLE std[3]) {
    static const DWORD which[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    int n = 0;
    for (int i = 0; i < 3; i++) {
        HANDLE h = GetStdHandle(which[i]);
        std[i] = NULL;
        if (!h || h == INVALID_HANDLE_VALUE || GetFileType(h) == FILE_TYPE_UNKNOWN) continue;
        if (!SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) continue;
        std[i] = h;
        int dup = 0;
        for (int k = 0; k < n; k++) dup |= out[k] == h;
        if (!dup) out[n++] = h;   /* (a handle twice in the list is refused) */
    }
    return n;
}
/* this process's environment with sets added (sbxw_env_build), as a block for CreateProcessW: malloc'd */
static wchar_t *child_env(const char *const *sets) {
    wchar_t *block = GetEnvironmentStringsW();
    if (!block) return NULL;
    int count = 0;
    for (const wchar_t *p = block; *p; p += wcslen(p) + 1) count++;
    char **entries = (char **)calloc((size_t)count + 1, sizeof *entries);
    const char **merged = (const char **)calloc((size_t)count + 8, sizeof *merged);
    int k = 0;
    for (const wchar_t *p = block; entries && *p; p += wcslen(p) + 1) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, p, -1, NULL, 0, NULL, NULL);
        if (n <= 0 || !(entries[k] = (char *)malloc((size_t)n))) continue;
        WideCharToMultiByte(CP_UTF8, 0, p, -1, entries[k++], n, NULL, NULL);
    }
    FreeEnvironmentStringsW(block);
    wchar_t *out = NULL;
    const int m = entries && merged ? sbxw_env_build((const char *const *)entries, sets, merged, count + 8) : -1;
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

/* the game in the AppContainer, started: its process (and *job), NULL with why */
static HANDLE start_confined(PSID sid, const char *temp, const char *pipe_name, HANDLE *job, const char **why) {
    static char reason[160];
    *job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
    memset(&lim, 0, sizeof lim);
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!*job || !SetInformationJobObject(*job, JobObjectExtendedLimitInformation, &lim, sizeof lim)) {
        if (*job) CloseHandle(*job);
        *job = NULL;
        return *why = "the job object could not be made", NULL;
    }
    static char set_pipe[SBXW_PIPE_MAX + 32], set_note[SBXW_NOTE_MAX + 32], set_tmp[SBXW_PATH_MAX + 8], set_temp[SBXW_PATH_MAX + 8];
    snprintf(set_pipe, sizeof set_pipe, "LONGSHOT_BROKER_PIPE=%s", pipe_name);
    snprintf(set_note, sizeof set_note, "LONGSHOT_SANDBOX_NOTE=%.*s", (int)(said_n < SBXW_NOTE_MAX ? said_n : SBXW_NOTE_MAX), said);
    const char *sets[5] = {set_pipe, set_note, NULL, NULL, NULL};
    if (temp && is_dir(temp)) {
        snprintf(set_tmp, sizeof set_tmp, "TMP=%s", temp), snprintf(set_temp, sizeof set_temp, "TEMP=%s", temp);
        sets[2] = set_tmp, sets[3] = set_temp;
    }
    wchar_t *envblock = child_env(sets);
    wchar_t exe[MAX_PATH * 4];
    const DWORD exe_n = GetModuleFileNameW(NULL, exe, MAX_PATH * 4);   /* (the real one: bin\longshot.exe, not hos_game_path_w's) */
    const wchar_t *line = GetCommandLineW();
    wchar_t *cmd = (wchar_t *)malloc((wcslen(line) + 1) * sizeof *cmd);   /* (CreateProcessW may write into it) */
    if (cmd) wcscpy(cmd, line);
    HANDLE pass[3], std[3];
    const int npass = std_handles(pass, std);
    SECURITY_CAPABILITIES caps;
    memset(&caps, 0, sizeof caps);
    caps.AppContainerSid = sid, caps.Capabilities = NULL, caps.CapabilityCount = 0;   /* (none: no internetClient, no network) */
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(NULL, 2, 0, &bytes);
    LPPROC_THREAD_ATTRIBUTE_LIST list = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(bytes);
    STARTUPINFOEXW si;
    memset(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si;
    if (npass) {
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = std[0], si.StartupInfo.hStdOutput = std[1], si.StartupInfo.hStdError = std[2];
    }
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    const int listed = list && InitializeProcThreadAttributeList(list, 2, 0, &bytes);
    const int ready = envblock && cmd && exe_n && exe_n < MAX_PATH * 4 && listed &&
                      UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &caps, sizeof caps, NULL, NULL) &&
                      (!npass || UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass, sizeof(HANDLE) * (size_t)npass,
                                                           NULL, NULL));
    si.lpAttributeList = list;
    const int started = ready && CreateProcessW(exe, cmd, NULL, NULL, npass ? TRUE : FALSE,
                                                EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, envblock,
                                                NULL, &si.StartupInfo, &pi);
    DWORD err = started ? 0 : GetLastError();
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
        CloseHandle(*job);
        *job = NULL;
        return *why = reason, NULL;
    }
    return pi.hProcess;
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
    /* the files the game writes at the top of folders it may not write, made first */
    const char *options = hos_options_file()[0] ? hos_options_file() : NULL;
    prepare_file(options, env("HOS_OPTIONS_FILE") ? NULL : keep("%s\\longshot_options.ini", game), has_settings, "");
    const char *mods_list = mods_list_path(game);
    char items[SBXW_PATH_MAX];   /* (the mods' items journal, beside the settings: sbxw_plan grants it, once it is there) */
    static char trust[SBXW_PATH_MAX + 16];   /* (mods-trust.json: read by the game alone; the broker keeps it) */
    if (!mods_trust_path(mods_list, game, trust, sizeof trust)) trust[0] = 0;
    hos_broker_trust_file(trust);
    if (is_dir(mods_root(game))) {
        /* (nothing is carried into HOS_MODS_LIST's list, as host/mods.c carry_state has it) */
        const int own = env("HOS_OPTIONS_FILE") || env("HOS_MODS_LIST");
        prepare_file(mods_list, own ? NULL : keep("%s\\mods.json", game), is_mods_list, "{\n  \"mods\": []\n}\n");
        if (trust[0]) prepare_file(trust, NULL, is_mods_list, "{\n  \"mods\": []\n}\n");
        if (sbxw_items_file(options, items, sizeof items)) prepare_file(items, NULL, NULL, "");
    }
    hos_language_txt_ensure();

    SbxwInput in;
    memset(&in, 0, sizeof in);
    in.game_dir = game, in.user_dir = f.user;
    in.options_file = if_there(options), in.mods_list = if_there(mods_list), in.mods_trust = trust[0] ? if_there(trust) : NULL;
    in.mods_dir = is_dir(mods_root(game)) ? mods_root(game) : NULL;
    in.romfs = is_dir(f.romfs) ? f.romfs : NULL;
    in.image = f.image && exists(f.image) ? f.image : NULL;
    in.local_appdata = env("LOCALAPPDATA");
    in.nfc_dir = whole(hos_nfc_dir());
    static const char *const never[] = {"USERPROFILE", "APPDATA", "LOCALAPPDATA", "SystemRoot", "ProgramFiles", "ProgramFiles(x86)",
                                        "ProgramData", "PUBLIC"};
    int nv = 0;
    for (size_t i = 0; i < sizeof never / sizeof *never && nv < 8; i++)
        if (env(never[i])) in.never[nv++] = env(never[i]);
    in.extra_read[0] = if_there(whole(env("HOS_ENV_FILE")));
    in.extra_read[1] = if_there(whole(env("SDL_GAMECONTROLLERCONFIG_FILE")));
    static SbxwPlan plan;
    if (!sbxw_plan(&in, &plan)) {
        *why = "the game folder is not on a drive this sandbox can grant (a share, or a path Windows takes otherwise)";
        goto done;
    }
    for (int i = 0; i < plan.ndropped; i++) say("sandbox: not granted: %s (%s)", plan.dropped[i].path, plan.dropped[i].why);

    /* the grants: each folder made first. A folder's that fails is a failure (the game would not run, or not save); a file's,
       or a folder's that is not there, is said and left (that setting is then not kept) */
    static int added[SBXW_GRANTS_MAX];
    int fresh = 0, failed = 0;
    make_dirs(f.user);   /* (the user folder first: the game makes it at its start, which is now inside) */
    for (int i = 0; i < plan.n && !failed; i++) {
        const SbxwGrant *g = &plan.g[i];
        added[i] = 0;
        if (g->make) make_dirs(g->path);
        else if (!exists(g->path)) continue;   /* (the game folder's user\ with a --user elsewhere, a cache not made: nothing to grant) */
        DWORD err = 0;
        const int r = grant(g->path, g->access, sid, &err);
        added[i] = r == 1, fresh += r == 1;
        if (r) say("sandbox: allowed %s %s (%s)%s", sbxw_access_name(g->access), g->path, g->why, r == 2 ? ", granted before" : "");
        else if (sbxw_access_is_file(g->access) || !exists(g->path)) say("sandbox: not granted: %s (error %lu)", g->path, (unsigned long)err);
        else {
            snprintf(reason, sizeof reason, err == ERROR_NOT_SUPPORTED ? "%s is on a drive with no permissions to grant (FAT or exFAT)"
                                                                       : "%s could not be granted to the AppContainer (error %lu)",
                     g->path, (unsigned long)err);
            *why = reason, failed = 1;
        }
    }
    record_grants(f.user, sid_text, &plan, added);   /* (what was added is recorded, a start that failed half way too) */
    if (failed) goto done;
    if (fresh) say("sandbox: %d grants added this start, recorded in the user folder's " RECORD_NAME " (longshot --sandbox-revoke takes them back)", fresh);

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
    say("sandbox: confined (an AppContainer with no capabilities: no network; the game folder read, its own folders written; "
        "HOS_SANDBOX=0 turns it off, for debugging; docs/dev/reference/sandbox.md)");
    HANDLE job = NULL;
    HANDLE game_process = start_confined(sid, f.user ? keep("%s\\temp", f.user) : NULL, name, &job, why);
    if (!game_process) {
        said_n = before, said[said_n] = 0;   /* (not confined after all) */
        CloseHandle((HANDLE)pipe);
        goto done;
    }
    exit_code = hos_broker_win_serve(pipe, name, job, game_process, sid, game);
    served = 1;   /* (the job, the game's handle and the SID stay until the process ends: the broker's threads may still hold them) */
done:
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
            line = end ? end + 1 : NULL;
        }
    confined = 1;
    const int caps = token_capabilities();
    network_closed = caps == 0;
    const int broker = hos_broker_launch(NULL);
    bnet_use_broker(hos_broker_running, hos_broker_net_channel);   /* (no broker: running says 0, and no link) */
    if (!broker && !getenv("LONGSHOT_BROKER_PIPE"))
        say("sandbox: in an AppContainer that is not Longshot's (no broker): no crash reports, links or mods' network and local IPC");
    else if (!broker)
        say("sandbox: the broker could not be reached: no crash reports, links or mods' network and local IPC");
    else
        say("sandbox: in the AppContainer, its broker reached (crash reports, links and folders, mods' network and local IPC)");
    if (caps != 0)   /* (host/hos_main.c sandbox_lets_scripts: a container with no capability, or none of a player's scripts) */
        say("sandbox: the AppContainer holds %d capabilities (or they could not be read): the network may be open, and a "
            "player's script mod is held (the game plays without it)", caps);
}

// doc: docs/dev/reference/architecture.md#the-process-sandbox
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
    const int scripts = !contained && !revoke_run && mode == SBX_MODE_AUTO ? script_mod_on(game) : 0;
    switch (sbxw_decide(mode, scripts, contained, prepare, revoke_run)) {
    case SBXW_REVOKE: {
        Found f;
        found_of(argc - 1, argv + 1, game, &f);
        exit_code = revoke_all(f.user);
        return 1;
    }
    case SBXW_INSIDE: inside(); return 0;
    case SBXW_RUN:
        if (prepare) return 0;
        if (mode == SBX_MODE_OFF) say("sandbox: off (HOS_SANDBOX=%s): the game runs with everything its user can do", value);
        else say("sandbox: not confined: no script mod is on (HOS_SANDBOX=1 confines every run; docs/dev/reference/sandbox.md)");
        return 0;
    default: break;
    }
    say("sandbox: confining the game in an AppContainer (%s)",
        mode == SBX_MODE_AUTO ? "a script mod is on" : mode == SBX_MODE_STRICT ? "HOS_SANDBOX=strict" : "HOS_SANDBOX=1");
    const char *why = "a step failed";
    if (relaunch(argc, argv, game, &why)) return 1;
    say("sandbox: not confined: %s (the game runs unconfined; HOS_SANDBOX=strict refuses that)", why);
    if (!sbxw_failure_goes_on(mode)) {
        fprintf(stderr, "%s", said);
        fprintf(stderr, "sandbox: HOS_SANDBOX=strict and the game could not be confined: it does not start\n");
        return -1;
    }
    return 0;
}
#else
typedef int sandbox_windows_unused;   /* (Linux: host/sandbox_linux.c) */
#endif
