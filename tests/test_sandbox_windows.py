"""The Windows process sandbox's decisions (host/sandbox_win_plan.h; the builder starts the confined game,
builder/crates/build-core/src/sandbox_windows.rs; host/sandbox_windows.c makes the plan and runs inside, host/broker_windows.c
is its broker; docs/dev/reference/sandbox.md#windows), with no Windows: the plain-C parts built for this host, and the
sources read.

- the start decision: HOS_SANDBOX's values (unset and 1: a game outside a container refuses to start, the builder starts it
  in one; 0: it runs; strict), a process already in an AppContainer (always INSIDE, whatever HOS_SANDBOX says), the
  builder's --prepare-shaders;
- paths: a drive's whole path made the plan's form ('/' to '\\', \\\\?\\ dropped, the drive upper-cased, no '\\' at the end);
  a share, a relative path, a "." or ".." part, an alternate stream and a name Windows takes otherwise refused; "under" by
  NTFS's ASCII case folding, and not by a common prefix ("C:\\Games2" is not under "C:\\Games");
- the ACL plan for a launcher's layout (the game folder read, its own folders and the user folder's written, the four files
  written in place, the drivers' shader caches, the shader store, DLSS's runtime, the .nup; nothing at or above the
  player's own folders, no drive's root, no share; the access masks and inheritance);
- the record of the grants written and read back, and every hostile record refused whole; a record's paths at or above the
  never list's folders dropped;
- the note's lines (LONGSHOT_SANDBOX_NOTE: sandbox lines only, no control characters), the .nup's handle text, a grant
  that failed, the needs list;
- host/broker_frame.h's Windows parts: a handle's value in a reply; what one ReadFile of a message-mode pipe says; what the
  broker opens on Windows;
- in the sources: the builder starts each process suspended with a handle list and the AppContainer with no capability,
  puts the game in its job before it runs, makes each broker pipe itself (one instance, its owner's DACL, connected by the
  builder), tries a start Windows could not load once more without extension points and writes logs\\longshot_sandbox.txt;
  the game never starts itself confined and makes or names no pipe; the broker serves the builder's handles, impersonates
  the game only to open a file it names and reverts at once; the client takes each handle once and reads each reply into a
  buffer of the call's own; Windows' main() calls the sandbox after the settings file is chosen and before the log and
  the game run's start; the sandbox's variables are refused from longshot_env.txt and have their rows;
- with LONGSHOT_MINGW set (llvm-mingw's folder), every Windows file of the sandbox and the broker syntax-checked for
  x86_64-w64-mingw32.

    python -I -B tests/test_sandbox_windows.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "builds the plan's plain C with the host's gcc; the Windows code itself is a Windows run's (docs/dev/reference/sandbox.md#windows)"}

ROOT = Path(__file__).resolve().parents[1]

DRIVER = r"""
#include "sandbox_win_plan.h"
#include "broker_frame.h"
#include <stdio.h>
#include <stdlib.h>

static int failed, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("ok %s\n", name); else { printf("FAIL %s\n", name); failed = 1; } } while (0)

static void decide(void) {
    CHECK("unset: refused", sbxw_decide(sbx_mode_of(NULL), 0, 0) == SBXW_REFUSE);
    CHECK("empty: refused", sbxw_decide(sbx_mode_of(""), 0, 0) == SBXW_REFUSE);
    CHECK("1: refused", sbxw_decide(sbx_mode_of("1"), 0, 0) == SBXW_REFUSE);
    CHECK("strict: refused", sbxw_decide(sbx_mode_of("strict"), 0, 0) == SBXW_REFUSE);
    CHECK("0: run", sbxw_decide(sbx_mode_of("0"), 0, 0) == SBXW_RUN);
    CHECK("off, FALSE, no: run", sbxw_decide(sbx_mode_of("off"), 0, 0) == SBXW_RUN &&
                                 sbxw_decide(sbx_mode_of("FALSE"), 0, 0) == SBXW_RUN && sbxw_decide(sbx_mode_of("no"), 0, 0) == SBXW_RUN);
    CHECK("in a container, 0: inside", sbxw_decide(sbx_mode_of("0"), 1, 0) == SBXW_INSIDE);
    CHECK("in a container, unset: inside", sbxw_decide(sbx_mode_of(NULL), 1, 0) == SBXW_INSIDE);
    CHECK("prepare-shaders, 1: run", sbxw_decide(sbx_mode_of("1"), 0, 1) == SBXW_RUN);
    CHECK("prepare-shaders, unset: run", sbxw_decide(sbx_mode_of(NULL), 0, 1) == SBXW_RUN);
    CHECK("prepare-shaders in a container: inside", sbxw_decide(sbx_mode_of("1"), 1, 1) == SBXW_INSIDE);
    CHECK("an unknown value is unset's: refused", sbxw_decide(sbx_mode_of("maybe"), 0, 0) == SBXW_REFUSE);
}

static int norm_is(const char *in, const char *want) {
    char out[SBXW_PATH_MAX];
    const int ok = sbxw_path_norm(in, out, sizeof out);
    return want ? ok && !strcmp(out, want) : !ok;
}
static void paths(void) {
    CHECK("norm plain", norm_is("C:\\Games\\Longshot", "C:\\Games\\Longshot"));
    CHECK("norm slashes and the end", norm_is("c:/Games/Longshot/", "C:\\Games\\Longshot"));
    CHECK("norm doubled", norm_is("C:\\Games\\\\Longshot", "C:\\Games\\Longshot"));
    CHECK("norm \\\\?\\", norm_is("\\\\?\\D:\\x", "D:\\x"));
    CHECK("norm root kept", norm_is("C:\\", "C:\\"));
    CHECK("norm UTF-8 kept", norm_is("C:\\Users\\J\xc3\xb6rg\\x", "C:\\Users\\J\xc3\xb6rg\\x"));
    CHECK("norm share refused", norm_is("\\\\server\\share\\Longshot", NULL));
    CHECK("norm relative refused", norm_is("Games\\Longshot", NULL));
    CHECK("norm drive-relative refused", norm_is("C:Games", NULL));
    CHECK("norm .. refused", norm_is("C:\\Games\\..\\Windows", NULL));
    CHECK("norm . refused", norm_is("C:\\Games\\.\\x", NULL));
    CHECK("norm stream refused", norm_is("C:\\Games\\a.txt:evil", NULL));
    CHECK("norm wildcard refused", norm_is("C:\\Games\\*", NULL));
    CHECK("norm trailing dot refused", norm_is("C:\\Games\\x.", NULL));
    CHECK("norm trailing space refused", norm_is("C:\\Games\\x ", NULL));
    CHECK("norm control refused", norm_is("C:\\Games\\a\nb", NULL));
    CHECK("under itself", sbxw_under("C:\\Games", "C:\\Games"));
    CHECK("under by case", sbxw_under("c:\\games\\Longshot", "C:\\Games"));
    CHECK("not under a sibling prefix", !sbxw_under("C:\\Games2\\x", "C:\\Games"));
    CHECK("under a root", sbxw_under("C:\\x", "C:\\"));
    CHECK("not under another drive", !sbxw_under("D:\\Games", "C:\\Games"));
    CHECK("same by case", sbxw_same("C:\\GAMES", "c:\\games") && !sbxw_same("C:\\Games", "C:\\Games\\x"));
}

static const SbxwGrant *find(const SbxwPlan *p, const char *path) {
    for (int i = 0; i < p->n; i++)
        if (sbxw_same(p->g[i].path, path)) return &p->g[i];
    return NULL;
}
static int has(const SbxwPlan *p, const char *path, int access) {
    const SbxwGrant *g = find(p, path);
    return g && g->access == access;
}
static SbxwInput layout(void) {
    SbxwInput in;
    memset(&in, 0, sizeof in);
    in.game_dir = "C:\\Games\\Longshot";
    in.program_dir = "C:\\Games\\Longshot\\bin";
    in.user_dir = "C:\\Users\\p\\AppData\\Roaming\\Longshot";
    in.settings_dir = "C:\\Games\\Longshot\\settings";   /* (no profile: the game folder's settings\\, host/options_path.c) */
    in.mods_list = "C:\\Users\\p\\AppData\\Roaming\\Longshot\\profile.json";
    in.mods_trust = "C:\\Users\\p\\AppData\\Roaming\\Longshot\\trust.json";
    in.mods_dir = "C:\\Games\\Longshot\\mods";
    in.romfs = "C:\\Games\\Longshot\\romfs";
    in.local_appdata = "C:\\Users\\p\\AppData\\Local";
    in.nfc_dir = "C:\\Users\\p\\AppData\\Local\\Longshot\\nfc";
    in.shader_store = "C:\\Users\\p\\AppData\\Local\\Longshot\\shaders";
    in.dlss_dirs[0] = "C:\\Users\\p\\AppData\\Local\\Longshot\\ngx";
    in.nup = "C:\\Users\\p\\Downloads\\game.nup";
    in.never[0] = "C:\\Users\\p", in.never[1] = "C:\\Users\\p\\AppData\\Roaming", in.never[2] = "C:\\Users\\p\\AppData\\Local";
    in.never[3] = "C:\\Windows", in.never[4] = "C:\\Program Files", in.never[5] = "C:\\ProgramData";
    in.record_dir = "C:\\Users\\p\\AppData\\Local\\Longshot\\sandbox";
    return in;
}
static void plan(void) {
    SbxwInput in = layout();
    static SbxwPlan p;
    CHECK("plan made", sbxw_plan(&in, &p) && !p.full);
    CHECK("plan: the game folder read, first", p.n && !strcmp(p.g[0].path, "C:\\Games\\Longshot") && p.g[0].access == SBXW_READ);
    static const char *const game_w[] = {"cache", "logs", "bug-reports", "modcache", "perf_pending", "perf_sent", "user"};
    int all = 1;
    for (int i = 0; i < 7; i++) {
        char path[128];
        snprintf(path, sizeof path, "C:\\Games\\Longshot\\%s", game_w[i]);
        const SbxwGrant *g = find(&p, path);
        all &= g && g->access == SBXW_WRITE && g->make == (strcmp(game_w[i], "user") != 0);
    }
    CHECK("plan: the game folder's own folders written, made first (but user\\, the game's to make)", all);
    {   /* an organized game folder (#2708: data\\image.bin): its diagnostics in diagnostics\\, language.txt in config\\ */
        SbxwInput o = layout();
        o.organized = 1;
        static SbxwPlan q;
        CHECK("organized: plan made", sbxw_plan(&o, &q) && !q.full);
        CHECK("organized: diagnostics\\logs written, made first", has(&q, "C:\\Games\\Longshot\\diagnostics\\logs", SBXW_WRITE));
        CHECK("organized: diagnostics\\bug-reports, perf_pending, perf_sent written",
              has(&q, "C:\\Games\\Longshot\\diagnostics\\bug-reports", SBXW_WRITE) &&
              has(&q, "C:\\Games\\Longshot\\diagnostics\\perf_pending", SBXW_WRITE) &&
              has(&q, "C:\\Games\\Longshot\\diagnostics\\perf_sent", SBXW_WRITE));
        CHECK("organized: no logs\\ at the top", !find(&q, "C:\\Games\\Longshot\\logs"));
        CHECK("organized: cache\\ at the top, as flat", has(&q, "C:\\Games\\Longshot\\cache", SBXW_WRITE));
        CHECK("organized: config\\language.txt written in place", has(&q, "C:\\Games\\Longshot\\config\\language.txt", SBXW_FILE_RW));
        CHECK("flat: no diagnostics\\", !find(&p, "C:\\Games\\Longshot\\diagnostics\\logs"));
    }
    CHECK("plan: the user folder only listed", has(&p, "C:\\Users\\p\\AppData\\Roaming\\Longshot", SBXW_FILE_READ));
    static const char *const user_w[] = {"save", "save-work", "temp", "cache", "nfc", "recordings", "logs", "modcache", "modstore"};
    all = 1;
    for (int i = 0; i < 9; i++) {
        char path[128];
        snprintf(path, sizeof path, "C:\\Users\\p\\AppData\\Roaming\\Longshot\\%s", user_w[i]);
        all &= has(&p, path, SBXW_WRITE);
    }
    CHECK("plan: the user folder's folders written", all);
    CHECK("plan: no launcher folder", !find(&p, "C:\\Users\\p\\AppData\\Roaming\\Longshot\\launcher"));
    CHECK("plan: the settings' folder written (the file written beside itself, then moved over), never the file in place",
          has(&p, in.settings_dir, SBXW_WRITE) && !find(&p, "C:\\Games\\Longshot\\settings\\settings.toml"));
    CHECK("plan: the profile's profile.json written in place", has(&p, in.mods_list, SBXW_FILE_RW));
    CHECK("plan: the profile's trust.json read alone (the broker writes it)", has(&p, in.mods_trust, SBXW_FILE_READ));
    CHECK("plan: the items' journal in the user folder written in place",
          has(&p, "C:\\Users\\p\\AppData\\Roaming\\Longshot\\longshot_mod_items.txt", SBXW_FILE_RW));
    CHECK("plan: language.txt written in place", has(&p, "C:\\Games\\Longshot\\language.txt", SBXW_FILE_RW));
    CHECK("plan: the mods and the RomFS under the game folder: no grant of their own", !find(&p, in.mods_dir) && !find(&p, in.romfs));
    CHECK("plan: NVIDIA's cache", has(&p, "C:\\Users\\p\\AppData\\Local\\NVIDIA\\DXCache", SBXW_WRITE) &&
                                  has(&p, "C:\\Users\\p\\AppData\\Local\\NVIDIA\\GLCache", SBXW_WRITE));
    CHECK("plan: AMD's and Intel's caches", has(&p, "C:\\Users\\p\\AppData\\Local\\AMD\\VkCache", SBXW_WRITE) &&
                                            has(&p, "C:\\Users\\p\\AppData\\Local\\Intel\\ShaderCache", SBXW_WRITE));
    CHECK("plan: D3D's cache", has(&p, "C:\\Users\\p\\AppData\\Local\\D3DSCache", SBXW_WRITE));
    CHECK("plan: the NFC tags", has(&p, in.nfc_dir, SBXW_WRITE));
    CHECK("plan: the renderer's shader store written, made first", has(&p, in.shader_store, SBXW_WRITE) && find(&p, in.shader_store)->make);
    CHECK("plan: DLSS's runtime read", has(&p, in.dlss_dirs[0], SBXW_READ));
    CHECK("plan: the .nup read alone", has(&p, in.nup, SBXW_FILE_READ) && !find(&p, "C:\\Users\\p\\Downloads"));
    CHECK("plan: no grant on Longshot's own %LOCALAPPDATA% folder", !find(&p, "C:\\Users\\p\\AppData\\Local\\Longshot"));
    {   /* (the player's folders are the broker's roots, no ACL; what Windows itself opens as the container keeps one) */
        int roots = 1, acls = 1;
        for (int i = 0; i < p.n; i++) {
            const SbxwGrant *g = &p.g[i];
            const int local = sbxw_under(g->path, "C:\\Users\\p\\AppData\\Local");
            const int program = sbxw_same(g->path, "C:\\Games\\Longshot\\bin");
            if (local || program) acls &= !g->brokered;
            else roots &= g->brokered;
        }
        CHECK("plan: the game folder, the user folder and the profile's are the broker's (no ACL)", roots);
        CHECK("plan: the program folder, the drivers' caches, the shader store, the NFC tags and DLSS keep their ACL", acls);
        CHECK("plan: the program folder read by ACL, beside the game folder's root", find(&p, "C:\\Games\\Longshot\\bin") &&
              find(&p, "C:\\Games\\Longshot\\bin")->access == SBXW_READ && !find(&p, "C:\\Games\\Longshot\\bin")->brokered &&
              p.g[0].brokered);
    }
    int above = 0;
    for (int i = 0; i < p.n; i++)
        for (int k = 0; k < 8 && in.never[k]; k++) above |= sbxw_under(in.never[k], p.g[i].path);
    CHECK("plan: nothing at or above the player's folders", !above);
    CHECK("plan: nothing dropped", p.ndropped == 0);
    above = 0;
    for (int i = 0; i < p.n; i++) above |= sbxw_under(in.record_dir, p.g[i].path);
    CHECK("plan: nothing at or above the grants' record's folder", !above);
    in = layout();
    in.shader_store = "C:\\Users\\p\\AppData\\Local\\Longshot";
    sbxw_plan(&in, &p);
    CHECK("plan: a shader store above the grants' record: not granted", !find(&p, in.shader_store) && p.ndropped > 0);
    in = layout();
    in.nfc_dir = "C:\\Users\\p\\AppData\\Local\\Longshot\\sandbox";
    sbxw_plan(&in, &p);
    CHECK("plan: the grants' record's folder itself: not granted", !find(&p, in.nfc_dir) && p.ndropped > 0);

    /* A launcher profile's saves (host/save_dir.h): its save\\ and save-work\\ written (made first), itself
       listed; another profile's not granted */
    in = layout();
    in.save_dir = "D:\\Profiles\\two\\saves";
    sbxw_plan(&in, &p);
    CHECK("plan: the profile's saves listed", has(&p, "D:\\Profiles\\two\\saves", SBXW_FILE_READ));
    CHECK("plan: the profile's save\\ and save-work\\ written, made first",
          has(&p, "D:\\Profiles\\two\\saves\\save", SBXW_WRITE) && find(&p, "D:\\Profiles\\two\\saves\\save")->make &&
          has(&p, "D:\\Profiles\\two\\saves\\save-work", SBXW_WRITE) &&
          has(&p, "D:\\Profiles\\two\\saves\\modstore", SBXW_WRITE));
    CHECK("plan: the profile's saves: no other profile, nothing above it", !find(&p, "D:\\Profiles\\one\\saves\\save") &&
                                                                  !find(&p, "D:\\Profiles\\two") && !find(&p, "D:\\Profiles"));
    in.save_dir = "saves";
    sbxw_plan(&in, &p);
    CHECK("plan: a saves folder that is no whole path: not granted", !find(&p, "saves") && p.ndropped > 0);

    in = layout();
    in.romfs = "D:\\Dumps\\romfs", in.image = "D:\\Dumps\\image.bin", in.mods_dir = "E:\\Mods";
    in.dev_mods[0] = "F:\\Dev\\hud";
    sbxw_plan(&in, &p);
    CHECK("plan: a RomFS elsewhere read", has(&p, "D:\\Dumps\\romfs", SBXW_READ));
    CHECK("plan: an image elsewhere read as a file", has(&p, "D:\\Dumps\\image.bin", SBXW_FILE_READ));
    CHECK("plan: the profile's mods elsewhere read", has(&p, "E:\\Mods", SBXW_READ));
    CHECK("plan: a development mod's folder read", has(&p, "F:\\Dev\\hud", SBXW_READ));

    /* (a development mod's folder is never the home, a drive's root, a folder above them, nor a system folder: the
       same rule as Linux's dev_mod_dirs, sbx_folder_narrow) */
    in = layout();
    in.dev_mods[0] = "C:\\Users\\p", in.dev_mods[1] = "C:\\", in.dev_mods[2] = "C:\\Windows",
    in.dev_mods[3] = "C:\\Users";
    sbxw_plan(&in, &p);
    CHECK("plan: a development mod at the home, a root, a system folder or above the home: not granted",
          !find(&p, "C:\\Users\\p") && !find(&p, "C:\\") && !find(&p, "C:\\Windows") && !find(&p, "C:\\Users") &&
          p.ndropped >= 4);
    in.dev_mods[0] = "C:\\Users\\p\\mods\\hud", in.dev_mods[1] = NULL, in.dev_mods[2] = NULL, in.dev_mods[3] = NULL;
    sbxw_plan(&in, &p);
    CHECK("plan: a development mod in a folder of its own under the home: read",
          has(&p, "C:\\Users\\p\\mods\\hud", SBXW_READ));

    in = layout();
    in.user_dir = "C:\\Games\\Longshot\\user";
    in.settings_dir = "C:\\Games\\Longshot\\user\\settings";
    in.mods_list = "C:\\Games\\Longshot\\user\\mods.json";
    sbxw_plan(&in, &p);
    CHECK("plan: a user folder in the game folder: not listed apart", !find(&p, "C:\\Games\\Longshot\\user") ||
                                                                    has(&p, "C:\\Games\\Longshot\\user", SBXW_WRITE));
    CHECK("plan: files under a written folder: no grant of their own", !find(&p, in.settings_dir) && !find(&p, in.mods_list));
    CHECK("plan: a folder under a written one: none of its own", !find(&p, "C:\\Games\\Longshot\\user\\save"));

    in = layout();
    in.user_dir = "C:\\Users\\p\\AppData\\Roaming";
    sbxw_plan(&in, &p);
    CHECK("plan: %APPDATA% itself as the user folder: not listed", !find(&p, "C:\\Users\\p\\AppData\\Roaming"));
    in = layout();
    in.user_dir = "C:\\";
    sbxw_plan(&in, &p);
    CHECK("plan: a drive's root as the user folder: not granted", !find(&p, "C:\\") && p.ndropped > 0);
    in = layout();
    in.game_dir = "\\\\nas\\games\\Longshot";
    CHECK("plan: a game folder on a share: no plan", !sbxw_plan(&in, &p));
    in = layout();
    in.game_dir = "C:\\Users\\p";
    CHECK("plan: the profile as the game folder: no plan", !sbxw_plan(&in, &p));
    in = layout();
    in.game_dir = "C:\\Users";
    CHECK("plan: above the profile: no plan", !sbxw_plan(&in, &p));
    in = layout();
    in.extra_read[0] = "C:\\Users\\p\\env.txt";
    sbxw_plan(&in, &p);
    CHECK("plan: a file the game reads from the profile", has(&p, "C:\\Users\\p\\env.txt", SBXW_FILE_READ));

    /* (one with as much from higher up: the lower one goes, whichever comes first) */
    static SbxwPlan q;
    memset(&q, 0, sizeof q);
    SbxwInput none;
    memset(&none, 0, sizeof none);
    sbxw_add(&q, &none, "D:\\a\\b", SBXW_WRITE, 1, "low");
    sbxw_add(&q, &none, "D:\\a", SBXW_WRITE, 0, "high");
    sbxw_add(&q, &none, "D:\\a\\c", SBXW_READ, 0, "under");
    sbxw_add(&q, &none, "D:\\a", SBXW_WRITE, 0, "again");
    CHECK("dedup: one write left", q.n == 1 && !strcmp(q.g[0].path, "D:\\a") && q.g[0].access == SBXW_WRITE);
    memset(&q, 0, sizeof q);
    sbxw_add(&q, &none, "D:\\a", SBXW_READ, 0, "read");
    sbxw_add(&q, &none, "D:\\a\\w", SBXW_WRITE, 0, "write under read");
    CHECK("dedup: a write under a read kept", q.n == 2);
    memset(&q, 0, sizeof q);
    for (int i = 0; i < SBXW_GRANTS_MAX + 4; i++) {
        char path[32];
        snprintf(path, sizeof path, "D:\\x%d", i);
        sbxw_add(&q, &none, path, SBXW_READ, 0, "many");
    }
    CHECK("plan: full is said, never past the end", q.full && q.n == SBXW_GRANTS_MAX);

    CHECK("mask: read", sbxw_access_mask(SBXW_READ) == 0x1200a9u);
    CHECK("mask: write has DELETE", (sbxw_access_mask(SBXW_WRITE) & 0x10000u) && (sbxw_access_mask(SBXW_WRITE) & 0x2u));
    CHECK("mask: a file written in place has no DELETE", !(sbxw_access_mask(SBXW_FILE_RW) & 0x10000u) &&
                                                         (sbxw_access_mask(SBXW_FILE_RW) & 0x2u));
    CHECK("mask: a file read cannot write", !(sbxw_access_mask(SBXW_FILE_READ) & 0x6u));
    CHECK("inherit: a folder's", sbxw_access_inherit(SBXW_READ) == 3 && sbxw_access_inherit(SBXW_WRITE) == 3);
    CHECK("inherit: a file's none", !sbxw_access_inherit(SBXW_FILE_RW) && !sbxw_access_inherit(SBXW_FILE_READ));
    CHECK("access names both ways", sbxw_access_of("write") == SBXW_WRITE && sbxw_access_of("file-write") == SBXW_FILE_RW &&
                                    !sbxw_access_of("full") && !sbxw_access_name(9));
}

static int record_ok(const char *text) {
    static SbxwRecord r;
    return sbxw_record_read(text, strlen(text), &r);
}
static void record(void) {
    static SbxwRecord r, back;
    memset(&r, 0, sizeof r);
    snprintf(r.g[0].path, SBXW_PATH_MAX, "C:\\Games\\Longshot"), r.g[0].access = SBXW_READ;
    snprintf(r.g[1].path, SBXW_PATH_MAX, "C:\\Users\\p\\AppData\\Roaming\\Longshot\\save"), r.g[1].access = SBXW_WRITE;
    snprintf(r.g[2].path, SBXW_PATH_MAX, "C:\\Games\\Longshot\\language.txt"), r.g[2].access = SBXW_FILE_RW;
    r.n = 3;
    static char text[1 << 16];
    const size_t n = sbxw_record_write(&r, text, sizeof text);
    CHECK("record written", n > 0 && !strncmp(text, SBXW_RECORD_HEAD, strlen(SBXW_RECORD_HEAD)) && !strstr(text, "sid"));
    CHECK("record read back", sbxw_record_read(text, n, &back) && back.n == 3 && back.g[2].access == SBXW_FILE_RW &&
                              !strcmp(back.g[1].path, r.g[1].path));
    CHECK("record: too small a buffer", !sbxw_record_write(&r, text, 40));
    const char *head = SBXW_RECORD_HEAD;
    char bad[2048];
#define BAD(name, body) do { snprintf(bad, sizeof bad, "%s%s", head, body); CHECK(name, !record_ok(bad)); } while (0)
    snprintf(bad, sizeof bad, "%sgrant\tread\tC:\\G\n", head);
    CHECK("record: a small good one", record_ok(bad));
    CHECK("record: none yet", record_ok(head));
    /* (the SID is the container's, derived from its name: a record cannot name another, ALL APPLICATION PACKAGES' among them) */
    BAD("record: a SID of its own", "sid\tS-1-15-2-1\ngrant\tread\tC:\\G\n");
    CHECK("record: the first form's (a SID of its own)", !record_ok("# longshot sandbox grants 1\nsid\tS-1-15-2-9\ngrant\tread\tC:\\G\n"));
    BAD("record: CRLF", "grant\tread\tC:\\G\r\n");
    BAD("record: an unknown access", "grant\tall\tC:\\G\n");
    BAD("record: a relative path", "grant\tread\tGames\n");
    BAD("record: a ..", "grant\twrite\tC:\\G\\..\\Windows\n");
    BAD("record: a drive's root", "grant\twrite\tC:\\\n");
    BAD("record: not the plan's form", "grant\tread\tc:/G\n");
    BAD("record: a tab too many", "grant\tread\tC:\\G\tx\n");
    BAD("record: a share", "grant\tread\t\\\\nas\\G\n");
    BAD("record: an unknown line", "revoke\tC:\\G\n");
    BAD("record: the last line cut", "grant\tread\tC:\\G");
    CHECK("record: another head", !record_ok("# longshot sandbox grants 3\ngrant\tread\tC:\\G\n"));
    snprintf(bad, sizeof bad, "%sgrant\tread\tC:\\G\n", head);
    bad[strlen(head) + 3] = 0;
    CHECK("record: a NUL", !sbxw_record_read(bad, strlen(head) + 15, &back));
    static char many[1 << 20];
    size_t k = (size_t)snprintf(many, sizeof many, "%s", head);
    for (int i = 0; i <= SBXW_RECORD_MAX; i++) k += (size_t)snprintf(many + k, sizeof many - k, "grant\tread\tC:\\G%d\n", i);
    CHECK("record: too many grants", !sbxw_record_read(many, k, &back));

    /* the never list holds for what a record names as it does for the plan: nothing at or above the player's own folders or
       the record's own is taken back (a DACL rewritten there would reach the player's other files) */
    snprintf(bad, sizeof bad, "%sgrant\tread\tC:\\Users\ngrant\twrite\tC:\\Users\\p\n"
                              "grant\tread\tC:\\Users\\p\\AppData\\Local\\Packages\\other.app\ngrant\tread\tC:\\Games\\Longshot\n"
                              "grant\twrite\tC:\\Users\\p\\AppData\\Local\\Longshot\n", head);
    const char *never[] = {"C:\\Users\\p", "C:\\Users\\p\\AppData\\Local", "C:\\Users\\p\\AppData\\Local\\Longshot\\sandbox", NULL};
    CHECK("record kept: the never list", sbxw_record_read(bad, strlen(bad), &back) && back.n == 5 &&
                                         sbxw_record_keep(&back, never) == 3 && back.n == 2 &&
                                         !strcmp(back.g[0].path, "C:\\Users\\p\\AppData\\Local\\Packages\\other.app") &&
                                         !strcmp(back.g[1].path, "C:\\Games\\Longshot"));
    const char *none[] = {NULL};
    CHECK("record kept: no never list, all", sbxw_record_read(bad, strlen(bad), &back) && sbxw_record_keep(&back, none) == 0 &&
                                             back.n == 5);
    char dir[SBXW_PATH_MAX];
    CHECK("record's folder: Longshot's own under %LOCALAPPDATA%",
          sbxw_record_dir("C:\\Users\\p\\AppData\\Local", dir, sizeof dir) && !strcmp(dir, "C:\\Users\\p\\AppData\\Local\\Longshot\\sandbox"));
    CHECK("record's folder: in the plan's form", sbxw_record_dir("c:/Users/p/AppData/Local/", dir, sizeof dir) &&
                                                 !strcmp(dir, "C:\\Users\\p\\AppData\\Local\\Longshot\\sandbox"));
    CHECK("record's folder: none without %LOCALAPPDATA%, or on a share", !sbxw_record_dir(NULL, dir, sizeof dir) &&
                                                                        !sbxw_record_dir("", dir, sizeof dir) &&
                                                                        !sbxw_record_dir("\\\\nas\\p", dir, sizeof dir));
}

static void note(void) {
    CHECK("note: a sandbox line", sbxw_note_line_ok("sandbox: confined", 17));
    CHECK("note: another line", !sbxw_note_line_ok("vk: hello there", 15));
    CHECK("note: a control character", !sbxw_note_line_ok("sandbox: a\033[2J", 14));
}

static void frames(void) {
    uint8_t v[8];
    uint64_t h = 0;
    broker_handle_put(v, 0x1234);
    CHECK("handle round trip", broker_handle_take(v, 8, &h) && h == 0x1234);
    broker_handle_put(v, 0);
    CHECK("handle 0 refused", !broker_handle_take(v, 8, &h));
    broker_handle_put(v, ~0ull);
    CHECK("handle all ones refused", !broker_handle_take(v, 8, &h));
    broker_handle_put(v, 0x1235);
    CHECK("handle low bits refused", !broker_handle_take(v, 8, &h));
    broker_handle_put(v, 0x100000000ull);
    CHECK("handle past 32 bits refused", !broker_handle_take(v, 8, &h));
    broker_handle_put(v, 0x1234);
    CHECK("handle: not 8 bytes", !broker_handle_take(v, 4, &h) && !broker_handle_take(v, 9, &h));

    uint8_t buf[BROKER_HEADER + BROKER_PAYLOAD_MAX + 1];
    BrokerFrame f;
    const size_t n = broker_frame_put(buf, sizeof buf, BROKER_NET_CHANNEL, NULL, 0);
    CHECK("win read: a whole request", broker_win_read_result(1, 0, n, sizeof buf, buf, 0, &f) == BROKER_PARSE_OK &&
                                       f.type == BROKER_NET_CHANNEL);
    CHECK("win read: a request where a reply is wanted", broker_win_read_result(1, 0, n, sizeof buf, buf, 1, &f) == BROKER_PARSE_TYPE);
    CHECK("win read: longer than the buffer", broker_win_read_result(0, 234ul, sizeof buf, sizeof buf, buf, 0, &f) == BROKER_PARSE_OVERSIZE);
    CHECK("win read: as long as the buffer", broker_win_read_result(1, 0, sizeof buf, sizeof buf, buf, 0, &f) == BROKER_PARSE_OVERSIZE);
    CHECK("win read: the peer gone", broker_win_read_result(0, 109ul, 0, sizeof buf, buf, 0, &f) == 1 &&
                                     broker_win_read_result(0, 233ul, 0, sizeof buf, buf, 0, &f) == 1);
    CHECK("win read: a zero-length message is the end", broker_win_read_result(1, 0, 0, sizeof buf, buf, 0, &f) == 1);
    CHECK("win read: short", broker_win_read_result(1, 0, 5, sizeof buf, buf, 0, &f) == BROKER_PARSE_SHORT);
    const size_t r = broker_frame_put(buf, sizeof buf, BROKER_NET_CHANNEL | BROKER_REPLY, "\0\0\0\0\x34\x12\0\0\0\0\0\0", 12);
    CHECK("win read: a reply with a handle", broker_win_read_result(1, 0, r, sizeof buf, buf, 1, &f) == BROKER_PARSE_OK &&
                                             f.length == 12 && broker_handle_take(f.payload + 4, f.length - 4, &h) && h == 0x1234);
    const size_t next = broker_frame_put(buf, sizeof buf, BROKER_TYPE_LAST + 1, NULL, 0);
    CHECK("the type past the last unknown", BROKER_TYPE_LAST == BROKER_FILE &&
                                            broker_win_read_result(1, 0, next, sizeof buf, buf, 0, &f) == BROKER_PARSE_TYPE);

    const char *roots[] = {"C:\\Games\\Longshot\\logs", "C:\\Games\\Longshot\\bug-reports"};
    CHECK("win open: a log", broker_win_path_allowed("C:\\Games\\Longshot\\logs\\longshot_log.txt", 0, roots, 2));
    CHECK("win open: by case", broker_win_path_allowed("c:\\games\\longshot\\LOGS\\A.TXT", 0, roots, 2));
    CHECK("win open: \\\\?\\ dropped", broker_win_path_allowed("\\\\?\\C:\\Games\\Longshot\\bug-reports\\r.json", 0, roots, 2));
    CHECK("win open: a folder", broker_win_path_allowed("C:\\Games\\Longshot\\bug-reports", 1, roots, 2) &&
                                broker_win_path_allowed("C:\\Games\\Longshot\\bug-reports\\sent", 1, roots, 2));
    CHECK("win open: an exe", !broker_win_path_allowed("C:\\Games\\Longshot\\logs\\x.exe", 0, roots, 2));
    CHECK("win open: a shortcut", !broker_win_path_allowed("C:\\Games\\Longshot\\logs\\x.lnk", 0, roots, 2));
    CHECK("win open: no extension", !broker_win_path_allowed("C:\\Games\\Longshot\\logs\\x", 0, roots, 2));
    CHECK("win open: the root's prefix", !broker_win_path_allowed("C:\\Games\\Longshot\\logs2\\a.txt", 0, roots, 2));
    CHECK("win open: a stream", !broker_win_path_allowed("C:\\Games\\Longshot\\logs\\a.txt:x.exe", 0, roots, 2));
    CHECK("win open: ..", !broker_win_path_allowed("C:\\Games\\Longshot\\logs\\..\\image.bin.txt", 0, roots, 2));
    CHECK("win open: a slash", !broker_win_path_allowed("C:\\Games\\Longshot\\logs/a.txt", 0, roots, 2));
    CHECK("win open: doubled", !broker_win_path_allowed("C:\\Games\\Longshot\\logs\\\\a.txt", 0, roots, 2));
    CHECK("win open: a quote", !broker_win_path_allowed("C:\\Games\\Longshot\\logs\\a\".txt", 0, roots, 2));
    CHECK("win open: the game folder", !broker_win_path_allowed("C:\\Games\\Longshot", 1, roots, 2));
    CHECK("win open: a share", !broker_win_path_allowed("\\\\nas\\Games\\Longshot\\logs\\a.txt", 0, roots, 2));
    const char *empty[] = {"", NULL};
    CHECK("win open: no roots", !broker_win_path_allowed("C:\\Games\\Longshot\\logs\\a.txt", 0, empty, 2));
}

/* a player's report (Windows 11): the .nup's read grant failed with error 5, which ended the start with nup_moved; a drive
   with no ACLs ended confinement */
static void handles_and_failures(void) {
    char t[24];
    uint64_t h = 0;
    CHECK("nup handle: written", sbxw_handle_text(0x1a4, t, sizeof t) && !strcmp(t, "0x1a4"));
    CHECK("nup handle: read back", sbxw_handle_parse(t, &h) && h == 0x1a4);
    CHECK("nup handle: 0, a low bit, past 32 bits refused",
          !sbxw_handle_text(0, t, sizeof t) && !sbxw_handle_text(0x1a5, t, sizeof t) && !sbxw_handle_text(1ull << 32, t, sizeof t));
    CHECK("nup handle: not hex, empty, too long, a low bit refused",
          !sbxw_handle_parse("1a4", &h) && !sbxw_handle_parse("0x", &h) && !sbxw_handle_parse("0x1a4g", &h) &&
          !sbxw_handle_parse("0x100000000", &h) && !sbxw_handle_parse("0x1a6", &h) && !sbxw_handle_parse("0x0", &h) &&
          !sbxw_handle_parse(NULL, &h));
    CHECK("the .nup's grant refused (error 5): said, never the start's end",
          sbxw_grant_failed(SBXW_FILE_READ, 1, 5) == SBXW_GF_SAY);
    CHECK("a folder on FAT32/exFAT: skipped, confined anyway",
          sbxw_grant_failed(SBXW_READ, 1, SBXW_ERROR_NOT_SUPPORTED) == SBXW_GF_NO_ACLS &&
          sbxw_grant_failed(SBXW_WRITE, 1, SBXW_ERROR_NOT_SUPPORTED) == SBXW_GF_NO_ACLS &&
          sbxw_grant_failed(SBXW_FILE_READ, 1, SBXW_ERROR_NOT_SUPPORTED) == SBXW_GF_NO_ACLS);
    CHECK("a folder there refused on NTFS: the confined start ends", sbxw_grant_failed(SBXW_WRITE, 1, 5) == SBXW_GF_FAIL);
    CHECK("a folder not there: said", sbxw_grant_failed(SBXW_WRITE, 0, 5) == SBXW_GF_SAY);
    char drives[16] = "";
    CHECK("drives noted once each", sbxw_drive_note(drives, sizeof drives, "e:\\Games\\x.nup") &&
                                    sbxw_drive_note(drives, sizeof drives, "E:\\Other") &&
                                    sbxw_drive_note(drives, sizeof drives, "F:\\Games") && !strcmp(drives, "E: F:"));
    CHECK("a drive note that does not fit", !sbxw_drive_note(drives, 6, "G:\\x"));
    char needs[64] = "", one[SBXW_PATH_MAX];
    size_t at = 0;
    CHECK("needs: added", sbxw_needs_add(needs, sizeof needs, "D:\\Game") && sbxw_needs_add(needs, sizeof needs, "E:\\a.nup") &&
                          !strcmp(needs, "D:\\Game|E:\\a.nup"));
    CHECK("needs: a '|' refused, a full list refused", !sbxw_needs_add(needs, sizeof needs, "D:\\a|b") &&
                                                      !sbxw_needs_add(needs, 20, "D:\\Longer\\path"));
    CHECK("needs: read back in order", sbxw_needs_next(needs, &at, one, sizeof one) && !strcmp(one, "D:\\Game") &&
                                       sbxw_needs_next(needs, &at, one, sizeof one) && !strcmp(one, "E:\\a.nup") &&
                                       !sbxw_needs_next(needs, &at, one, sizeof one));
    at = 0;
    CHECK("needs: empty parts skipped", sbxw_needs_next("||D:\\x|", &at, one, sizeof one) && !strcmp(one, "D:\\x"));
}

int main(void) {
    handles_and_failures();
    decide();
    paths();
    plan();
    record();
    note();
    frames();
    printf("checks %d\n", checks);
    return failed;
}
"""


def check(ok, what):
    if not ok:
        raise SystemExit("FAIL: " + what)


def test_source():
    sbx = (ROOT / "host/sandbox_windows.c").read_text(encoding="utf-8")
    broker = (ROOT / "host/broker_windows.c").read_text(encoding="utf-8")
    rs = (ROOT / "builder/crates/build-core/src/sandbox_windows.rs").read_text(encoding="utf-8")
    # (the builder starts the confined game: build_core::sandbox_windows; nothing of the game starts a process confined)
    start = between(rs, "fn start(s: Start<'_>)", "use windows_sys::Win32::System::Threading::UpdateProcThreadAttribute;")
    check("caps.AppContainerSid = sid.0" in start and "PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES" in start and
          "CapabilityCount" not in start and "Capabilities =" not in start, "the AppContainer is given no capability")
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", sbx + broker + rs, flags=re.S)
    check("S-1-15-3-" not in code and "WinCapability" not in code and "DeriveCapabilitySids" not in code,
          "no capability SID anywhere in the sandbox's code (internetClient is S-1-15-3-1)")
    check("CREATE_SUSPENDED" in start and "PROC_THREAD_ATTRIBUTE_HANDLE_LIST" in start and "STARTF_USESTDHANDLES" in start,
          "a process is started suspended, inheriting its handle list alone, its standard handles the builder's")
    check("EXTENSION_POINT_DISABLE" in start and "if s.no_extensions" in start,
          "the second try turns Windows' legacy extension points off")
    confined = between(rs, "    fn confined(", "    /// The broker's output after its plan")
    check(confined.index("adopt(game.as_raw_handle())") < confined.index("writeln!(pid_write") <
          confined.index("ResumeThread(thread.as_raw_handle()"),
          "the game is put in the builder's job, its id given to the broker, then let go")
    check(confined.index("plan.take(l)") < confined.index("grant(p, *a, &sid)") < confined.index("sid: Some(&sid)"),
          "the broker's plan, then the grants, then the game")
    check("CreateProcessW" not in re.sub(r"/\*.*?\*/|//[^\n]*", "", sbx, flags=re.S) and "start_confined" not in sbx and
          "relaunch(" not in sbx, "the game never starts itself or another process in the container")
    check("JOB_OBJECT_LIMIT_BREAKAWAY_OK" not in code, "nothing breaks away from the job")
    # (the pipes: made by the builder, one instance, its owner's alone, connected by the builder and checked)
    pipe = between(rs, "    fn pipe_pair()", "    /// The environment block")
    check("FILE_FLAG_FIRST_PIPE_INSTANCE" in pipe and "PIPE_REJECT_REMOTE_CLIENTS" in pipe and '"D:P(A;;GA;;;OW)"' in pipe and
          "GetNamedPipeClientProcessId" in pipe and "SECURITY_IDENTIFICATION" in pipe,
          "each broker pipe: the first instance, local only, its owner's DACL, its client the builder's own end")
    check("CreateNamedPipe" not in broker and "ConnectNamedPipe" not in broker and "LONGSHOT_BROKER_PIPE" not in broker + sbx,
          "the game and its broker make and name no pipe")
    # (the .nup: opened by the builder and passed; a confined game that cannot read what it needs ends)
    check("LONGSHOT_NUP_HANDLE" in confined and "LONGSHOT_SANDBOX_NEEDS" in confined and "code == 72" in confined,
          "the .nup's handle and the needs list passed; a confined game that could not read what it needs is said")
    inner = block(sbx, "static void inside(void) {")
    check(inner.index("hos_file_hooks_install()") < inner.index("SBXW_NEEDS_ENV") < inner.index("bnet_use_broker") and
          "TerminateProcess(GetCurrentProcess(), SBXW_NEED_EXIT)" in inner,
          "the confined game installs its file layer, then probes what it needs (through the broker) before anything else")
    ix = (ROOT / "host/romfs_index.c").read_text(encoding="utf-8")
    check("SBXW_NUP_HANDLE_ENV" in ix and "FILE_TYPE_DISK" in ix and "nup_denied:" in ix and "ERROR_ACCESS_DENIED" in ix,
          "the .nup's reader takes the passed handle, and says denied apart from gone")
    # (a confined start Windows could not load: once more without extension points, never unconfined; the report)
    run = between(rs, "    pub fn run(", "    /// One confined start:")
    check("confined(cmd, started, adopt, true)" in run and "report(cmd, code, what, &second)" in run and
          "longshot_sandbox.txt" in run, "a start Windows could not load: tried again confined, the report written")
    sandbox_start = block(sbx, "int hos_sandbox_start(int argc, char **argv) {")
    check("SBXW_REFUSE" in sandbox_start and "return -1;" in sandbox_start and 'getenv("HOS_SANDBOX")' in sandbox_start,
          "a game to be confined that the builder did not start in its container does not start")
    check(sandbox_start.index("BROKER_WIN_SERVE_ENV") < sandbox_start.index("sbxw_decide(") and
          "!in_app_container()" in sandbox_start, "the broker's mode only outside a container")

    # (the broker: the handles the builder gave, one thread each; the game's token taken to open what it names)
    main_ = block(broker, "int hos_broker_win_main(int argc, char **argv) {")
    check("BROKER_WIN_SERVE_ENV" in main_ and "sbxw_handle_parse(" in main_ and "HANDLE_FLAG_INHERIT, 0" in main_ and
          main_.index("hos_sandbox_broker_plan(") < main_.index("take_game()") < main_.index("CreateThread("),
          "the broker serves the builder's handles, after its plan and once it has the game's process")
    opened = block(broker, "static HANDLE open_as_client(HANDLE pipe, const wchar_t *path) {")
    check(opened.index("ImpersonateLoggedOnUser(") < opened.index("CreateFileW(") < opened.index("RevertToSelf()") and
          "ExitProcess" in opened, "a file the client names is opened as the game, and the broker reverts at once")
    check(broker.count("ImpersonateLoggedOnUser(") == 1 and "ImpersonateNamedPipeClient(" not in broker,
          "impersonation in one place, open_as_client")
    slot = block(broker, "static int connect_pipe_slot(int slot, HANDLE *cp, SRWLOCK *lk, uint32_t *capabilities, int controller_channel) {")
    check("BROKER_WIN_HANDLES_ENV" in slot and "InterlockedExchange(&taken[slot], 1)" in slot and "HANDLE_FLAG_INHERIT, 0" in slot,
          "the game takes each of its pipe ends once, from the builder's handles, kept from what it starts")
    named = block(broker, "static HANDLE client_file(Client *cl, const uint8_t *payload, size_t n, int *regular, long long *size) {")
    check("open_as_client(cl->pipe" in named and "FILE_ATTRIBUTE_REPARSE_POINT" in named and "FILE_TYPE_DISK" in named,
          "a file a client names (a summary, a download) is opened as the client, a plain file on a disk")
    perf = block(broker, "static int perf_send(Client *cl, const uint8_t *payload, size_t n, uint8_t *out) {")
    check("client_file(" in perf and "perf_reports)" in perf and "--proto =https" in perf and "--disable" in perf and
          "--location" not in perf and "broker_perf_allowed(" in perf,
          "a performance summary goes to the stamp's perf_reports= address, https only, no redirect, within its limits")
    save = block(broker, "static int save_download(Client *cl, const uint8_t *payload, size_t n, char *dir, size_t cap, int *where) {")
    save += block(broker, "static int save_counted(HANDLE f, long long size, const char *name, char *dir, size_t cap, wchar_t *wdir, int show, int *where) {")
    check("broker_win_download_take(" in save and "client_file(" in save and "CREATE_NEW" in save and
          "FILE_FLAG_OPEN_REPARSE_POINT" in save and save.index("DeleteFileW(wpart)") < save.index("CreateFileW(wpart") <
          save.index("MoveFileExW(wpart, wpath") and "BROKER_DOWNLOADS_MAX" in save,
          "a download: a name of Longshot's, read as the client, <name>.new made fresh (never through a link), renamed over")
    # (the reply's buffer is the call's own: the game's channel and the side channel each hold only their own lock)
    req = block(broker, "static int request_in(HANDLE *cp, SRWLOCK *lk, uint16_t type,")
    req_code = re.sub(r"/\*.*?\*/|//[^\n]*", "", req[req.index("{"):], flags=re.S)   # (the body, its comments out)
    check(not re.search(r"\bstatic\b", req_code), "request_in keeps nothing static: each call reads its reply into a buffer of its own")
    # (the grants' record: the container's SID from its name, never the record's; its paths held to the never list)
    revoke_all = between(rs, "    pub fn revoke_all()", "    /// A handle made inheritable")
    check("r.sid" not in revoke_all and "container_sid(false)" in revoke_all and "r.keep(&never(" in revoke_all,
          "sandbox-revoke takes the container's SID from its name, never the record's, and drops what the never list holds")
    client = block(broker, "int hos_broker_perf_send(const char *path) {")
    check("side_request(BROKER_PERF_SEND" in client, "a summary's send waits on the side channel, never the game's")
    dbus = block(broker, "int hos_broker_dbus_proxy(char *out, size_t cap) {")
    check("HOS_BROKER_NOT_ON_WINDOWS" in dbus and "-1" not in dbus, "the session bus's filter: not on Windows, never 'no broker'")

    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    win_main = between(main, "int main(int argc, char **argv) {\n#else\nstatic int game_main(int argc, char **argv) {",
                       "longshot_log.txt")
    at = win_main.index("hos_sandbox_start(argc, argv)")
    check(win_main.index("load_longshot_env();") < at and win_main.index("hos_options_choose();") < at,
          "the sandbox after longshot_env.txt and the settings file are chosen")
    check("hos_sandbox_exit_code()" in win_main, "the broker's run ends with its own exit code")
    check("hos_sandbox_probe" not in main, "no probe at main's first line: the builder only starts the game again")
    rest = main[main.index("hos_sandbox_start(argc, argv);\n        if (sandbox < 0)"):]
    check(rest.index("longshot_log.txt") < rest.index("    game_init();"), "the sandbox before the log and the game side's start")
    allowed = block(main, "static int env_sandbox_own(const char *name) {")   # (env_line_allowed's and HOS_ENV_FILE's refusals)
    table = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    for name in ("LONGSHOT_NUP_HANDLE", "LONGSHOT_SANDBOX_NEEDS", "LONGSHOT_BROKER_HANDLES", "LONGSHOT_BROKER_SERVE",
                 "LONGSHOT_SANDBOX_NOTE", "LONGSHOT_SANDBOX_USER"):
        check('"%s"' % name in allowed and "SW(%s," % name in table,
              "%s is refused from longshot_env.txt and has its row" % name)
    check("LONGSHOT_BROKER_PIPE" not in allowed + table and "LONGSHOT_SANDBOX_PROBE" not in allowed + table,
          "the named pipe's and the probe's variables are gone")
    # (the saves' folder: chosen (and an older user\ moved into it) before the plan, the confined game told the one chosen)
    check(win_main.index("user_dir_early(argc, argv);") < at, "the saves' folder is chosen before the sandbox's plan")
    early = block(main, "static void user_dir_early(int argc, char **argv) {")
    check('getenv("LONGSHOT_SANDBOX_USER")' in early and "hos_sandbox_in_container()" in early,
          "the confined game keeps the user folder the broker planned")
    found = block(sbx, "static void found_of(int argc, char **argv, const char *game, Found *f) {")
    check("hos_user_dir && *hos_user_dir ? whole(hos_user_dir)" in found, "the plan takes the user folder the game chose")
    check('("LONGSHOT_SANDBOX_USER", plan.user.clone())' in confined, "the builder tells the confined game that user folder")
    if (ROOT / "host/broker_net.c").exists():   # (mods' network engine)
        net = (ROOT / "host/broker_net.c").read_text(encoding="utf-8")
        link = block(net, "BNetLink *bnet_link_open(void) {")
        check(link.index("routed()") < link.index("bnet_link_from_handle") < link.index("engine_new("),
              "a confined game asks the broker for mods' network and never starts an engine of its own")


def test_mingw():
    mingw = os.environ.get("LONGSHOT_MINGW")
    clang = Path(mingw, "bin", "x86_64-w64-mingw32-clang") if mingw else None
    if not clang or not clang.exists():
        print("(no LONGSHOT_MINGW: the Windows files were not syntax-checked here)")
        return 0
    files = ["host/sandbox_windows.c", "host/broker_windows.c", "host/broker_files_windows.c", "host/hos_file_windows.c"]
    files += ["host/broker_net.c"] if (ROOT / "host/broker_net.c").exists() else []
    for f in files:
        r = subprocess.run([str(clang), "-fsyntax-only", "-std=gnu11", "-fms-extensions", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "host"), "-I", str(ROOT / "builder/rt"), str(ROOT / f)],
                           capture_output=True, text=True, timeout=120)
        check(r.returncode == 0, "%s for x86_64-w64-mingw32: %s" % (f, r.stderr.strip()[:2000]))
    return len(files)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        src, exe = tmp / "driver.c", tmp / "driver"
        src.write_text(DRIVER, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-D_GNU_SOURCE", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"),
                        str(src), "-o", str(exe)], check=True, timeout=120)
        out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    lines = out.stdout.splitlines()
    bad = [l for l in lines if l.startswith("FAIL")]
    if bad or out.returncode:
        raise SystemExit("FAIL: " + "; ".join(bad or ["the driver ended with %d" % out.returncode]))
    if len(lines) < 140:
        raise SystemExit("FAIL: only %d checks ran" % len(lines))
    test_source()
    syntax = test_mingw()
    print("PASS: %d checks of the Windows sandbox's start decision, ACL plan, grant record and note, and the "
          "broker's Windows framing and open rule; the sources' order and limits%s" %
          (len(lines) - 1, "; %d Windows files syntax-checked" % syntax if syntax else ""))


if __name__ == "__main__":
    main()
