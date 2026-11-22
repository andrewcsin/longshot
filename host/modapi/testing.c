/* The game's test mode (assets/modding/docs/testing.md): `longshot --mod-tests <folder>` (or HOS_MOD_TESTS=<folder>) starts the
   game with the mod in that folder, or every mod of a suite folder, in dev mode (host/modapi/dev.c: a test run is), runs each mod's own tests in the game,
   writes the results and quits with an exit code. The same test files run against the fake game (`longshot-mod test`);
   here their `game` is the real game, through the API (modapi/testing/runner.js says what it does with each call).

     the start      modrt_tests_args, before the options file, the sandbox and the mods are looked at (host/hos_main.c):
                    the folder made whole, and the switches the rest of the start already follows set from it: HOS_MODS
                    (the suite's folder, or the mod's parent with HOS_MOD_TESTS_ONLY its folder's name: host/mods.c looks at
                    nothing else) and HOS_MODS_LIST=<game>/modcache/mod-tests/mods.json, a list of the
                    run's own made empty each time, so the player's mods.json is never read or written; the results'
                    folder, HOS_MOD_TESTS_OUT (one of the run's own) else <game>/logs/mod-tests, made and emptied. A path
                    too long for the start is refused, exit 2, before any switch is set. Every mod tested is
                    on, granted what its manifest lists (host/mods.c, loader.c modrt_listed): asking for it is the run, but of
                    the unsafe tier (native, memory.*, hooks.unsafe) only what the player's trust file grants that id
    the runners     once the mods started (loader.c on_frame calls modrt_tests_frame), one mod at a time in load order: a
                    runtime of the runner's own ("tests:<id>", the mod's folder as its root) whose entry, made here,
                    imports "longshot/testing" (the runner's alone: runtime.c), the API's modules and every test file of
                    the mod's test/ (*.test.ts, .mts, .tsx, .js or .mjs: the game compiles a TypeScript one as it loads it,
                    as it does the mod's src/, ts.c; nothing is built first), and runs them. It is granted what the setup API uses (state, actors, items, input,
                    the camera, and mods.inspect for the mod's log); its callbacks have a mod's budgets, so a test that
                    runs too long faults it, the runner fails that test and goes on. Its report ends it
    the end         the results' folder's results.json (every mod's results and the counts) and junit.xml, a line in the
                    log, and the game quits: 0 every test passed, 1 one failed, 2 the run did not finish (no test found,
                    HOS_MOD_TESTS_TIMEOUT seconds passed, 3600 when unset; a mod's results lost to memory, or the
                    report not written: junit.xml, then results.json, each whole or not at all)

   Nothing of it runs without HOS_MOD_TESTS (gate 5), but a live run: the control bridge's mod_test (host/modapi/control_mods.c,
   dev mode) runs one mod's tests with the same runner in the game as it runs, without quitting, and hands its results back
   in the shape of results.json (modrt_tests_live_*), writing nothing. */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <direct.h>
#else
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "modrt_internal.h"
#include "modrt.h"
#include "testing_js.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_FILES 128          /* test files of one mod, at most */
#define ENTRY_NAME "longshot-tests-entry.js"   /* (the runner's entry, made here: runtime.c compiles it from m->tests_entry) */
#define RUN_TIMEOUT_S 3600      /* HOS_MOD_TESTS_TIMEOUT unset */

/* The runner's grants: what the setup API calls (runner.js), and mods.inspect for the mod's log lines (inspect.c lets the
   runner hold it, as a system mod) */
#define RUNNER_GRANTS ((1u << LSAPI_PERM_STATE_READ) | (1u << LSAPI_PERM_STATE_WRITE) | (1u << LSAPI_PERM_ACTORS_READ) | \
                       (1u << LSAPI_PERM_ACTORS_WRITE) | (1u << LSAPI_PERM_ITEMS_READ) | (1u << LSAPI_PERM_ITEMS_GRANT) | \
                       (1u << LSAPI_PERM_INPUT_READ) | (1u << LSAPI_PERM_INPUT_WRITE) | (1u << LSAPI_PERM_CAMERA_WRITE) | \
                       (1u << LSAPI_PERM_CONTENT_READ) | (1u << LSAPI_PERM_MODS_INSPECT))

static struct {
    int on;                     /* -1 not read yet */
    char out[1024];             /* the results' folder */
    ModRtTestHooks hooks;
    int k;                      /* the next row to test (modrt_tests_row) */
    ModRt *rt;                  /* the runner running, or NULL */
    char id[160];               /* its mod's */
    int reported;
    char **json, **junit;       /* each mod's results */
    int n, cap;
    int passed, failed, skipped;
    int lost;                   /* mods whose results could not be kept (out of memory): the run is then no pass */
    int finished;
    int64_t started_ns;
} T = {-1};

int modrt_tests_on(void) {
    if (T.on < 0) {
        const char *v = getenv("HOS_MOD_TESTS");
        T.on = v && v[0];
    }
    return T.on;
}

/* ---- the start: the switches set from --mod-tests or HOS_MOD_TESTS ---- */

static void set_env(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value);   /* (UTF-8: the game's code page is, by its manifest; tests/test_utf8_paths.py) */
#else
    setenv(name, value, 1);
#endif
}
static int is_file(const char *path) {
#ifdef _WIN32
    const DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}
static void make_dir(const char *path) {
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0755);
#endif
}

/* The folder asked for made whole (absolute; on Linux its links resolved), as long as it is, malloc'd: as asked when the
   system cannot (a folder not there), NULL out of memory */
static char *whole_path(const char *asked) {
#ifdef _WIN32
    const DWORD need = GetFullPathNameA(asked, 0, NULL, NULL);   /* (its size, the terminator counted) */
    if (need) {
        char *p = (char *)malloc(need);
        if (!p) return NULL;
        const DWORD got = GetFullPathNameA(asked, need, p, NULL);   /* (its length: below need, or it was not made) */
        if (got && got < need) return p;
        free(p);
    }
#else
    char *p = realpath(asked, NULL);   /* (POSIX.1-2008: malloc'd, however long) */
    if (p) return p;
#endif
    return strdup(asked);
}

/* A test run the start cannot keep as asked: said, and the game ends with 2 (the run did not finish) before it sets any
   switch or starts anything */
static void refuse(const char *what, const char *path, size_t most) {
    fprintf(stderr, "longshot: mod tests: %s is too long (%u bytes, %u at most): the test run did not start\n  %s\n", what,
            (unsigned)strlen(path), (unsigned)most, path);
    exit(2);
}

void modrt_tests_args(int argc, char **argv, const char *game_dir, const ModRtTestHooks *hooks) {
    const char *asked = NULL;
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--mod-tests")) asked = argv[i + 1];
    if (!asked) asked = getenv("HOS_MOD_TESTS");
    if (!asked || !asked[0]) return;
    static char whole[1024], parent[1024], list[1100];
    char dir[1000];
    /* (every path the start keeps checked first: one that does not fit is refused, not cut, before a switch is set) */
    char *made = whole_path(asked);
    if (!made) {
        fprintf(stderr, "longshot: mod tests: out of memory: the test run did not start\n");
        exit(2);
    }
    size_t n = strlen(made);
    while (n > 1 && (made[n - 1] == '/' || made[n - 1] == '\\')) made[--n] = 0;
    if (n + sizeof "/mod.json" > sizeof whole) refuse("the folder to test", made, sizeof whole - sizeof "/mod.json");
    memcpy(whole, made, n + 1);
    free(made);
    if (strlen(game_dir) + sizeof "/modcache/mod-tests" > sizeof dir)
        refuse("the game's folder", game_dir, sizeof dir - sizeof "/modcache/mod-tests");
    /* (the results' folder: HOS_MOD_TESTS_OUT, one of the run's own (dev.py game-tests gives each run one, so runs sharing
       a game folder never take each other's reports), else the game folder's logs/mod-tests/) */
    const char *own = getenv("HOS_MOD_TESTS_OUT");
    if (own && own[0] && strlen(own) + 1 > sizeof dir) refuse("HOS_MOD_TESTS_OUT", own, sizeof dir - 1);
    char probe[1100];
    snprintf(probe, sizeof probe, "%s/mod.json", whole);
    set_env("HOS_MOD_TESTS", whole);
    if (is_file(probe)) {   /* (one mod: its parent is the mods folder, and only its folder is looked at there) */
        snprintf(parent, sizeof parent, "%s", whole);
        char *sep = strrchr(parent, '/');
#ifdef _WIN32
        char *bs = strrchr(parent, '\\');
        if (!sep || (bs && bs > sep)) sep = bs;
#endif
        if (sep && sep != parent) {
            *sep = 0;
            set_env("HOS_MODS", parent);
            set_env("HOS_MOD_TESTS_ONLY", sep + 1);
        }
    } else {
        set_env("HOS_MODS", whole);
    }
    /* (a list of the run's own, empty: the player's mods.json is neither read nor written by a test run) */
    snprintf(dir, sizeof dir, "%s%smodcache", game_dir, *game_dir ? "/" : "");
    make_dir(dir);
    snprintf(dir, sizeof dir, "%s%smodcache/mod-tests", game_dir, *game_dir ? "/" : "");
    make_dir(dir);
    snprintf(list, sizeof list, "%s/mods.json", dir);
    FILE *f = fopen(list, "wb");
    if (f) fputs("{\n  \"mods\": []\n}\n", f), fclose(f);
    /* (the player's list as the run was started, kept: its trust file is the one host/mods.c reads in a test run, and an
       unsafe permission is granted only when the player granted it there, audit L8) */
    const char *player = getenv("HOS_MODS_LIST");
    if (player && player[0] && strcmp(player, list) && !getenv("HOS_MOD_TESTS_PLAYER_LIST")) set_env("HOS_MOD_TESTS_PLAYER_LIST", player);
    set_env("HOS_MODS_LIST", list);
    if (own && own[0]) {
        snprintf(dir, sizeof dir, "%s", own);
        make_dir(dir);
    } else {
        snprintf(dir, sizeof dir, "%s%slogs", game_dir, *game_dir ? "/" : "");
        make_dir(dir);
        snprintf(dir, sizeof dir, "%s%slogs/mod-tests", game_dir, *game_dir ? "/" : "");
        make_dir(dir);
    }
    for (int i = 0; i < 2; i++) {   /* (an earlier run's results are not this one's) */
        snprintf(probe, sizeof probe, "%s/%s", dir, i ? "junit.xml" : "results.json");
        remove(probe);
    }
    snprintf(T.out, sizeof T.out, "%s", dir);
    if (hooks) T.hooks = *hooks;
    T.on = 1;
}

int modrt_tests_wants(const char *name) {
    const char *only = getenv("HOS_MOD_TESTS_ONLY");
    return !modrt_tests_on() || !only || !only[0] || !strcmp(name, only);
}

void modrt_tests_setup(const char *out_dir, const ModRtTestHooks *hooks) {
    snprintf(T.out, sizeof T.out, "%s", out_dir);
    if (hooks) T.hooks = *hooks;
}

/* ---- text for the results ---- */

typedef struct {
    char *s;
    size_t n, cap;
    int lost;   /* (a part not put: out of memory, the text is not whole) */
} Buf;
static void put(Buf *b, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    va_list c;
    va_copy(c, a);
    const int need = vsnprintf(NULL, 0, fmt, c);
    va_end(c);
    if (need > 0 && b->n + (size_t)need + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->n + (size_t)need + 1) cap *= 2;
        char *grown = (char *)realloc(b->s, cap);
        if (!grown) {
            b->lost = 1;
            va_end(a);
            return;
        }
        b->s = grown, b->cap = cap;
    }
    if (need > 0) vsnprintf(b->s + b->n, b->cap - b->n, fmt, a), b->n += (size_t)need;
    va_end(a);
}
static void put_json(Buf *b, const char *s) {
    put(b, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') put(b, "\\%c", *p);
        else if (*p < 0x20) put(b, "\\u%04x", *p);
        else put(b, "%c", *p);
    }
    put(b, "\"");
}
static void put_xml(Buf *b, const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '&') put(b, "&amp;");
        else if (*p == '<') put(b, "&lt;");
        else if (*p == '>') put(b, "&gt;");
        else if (*p == '"') put(b, "&quot;");
        else if (*p < 0x20 && *p != '\n' && *p != '\t') put(b, "?");
        else put(b, "%c", *p);
    }
}

/* A mod's results kept for the run's report. Its counts go into the totals whatever happens; results not whole (NULL: out
   of memory) or that cannot be kept are counted lost, and a run with any lost is not a pass (finish) */
static void keep(char *json, char *junit, int passed, int failed, int skipped) {
    T.passed += passed, T.failed += failed, T.skipped += skipped;
    if (!json || !junit) {
        free(json), free(junit);
        T.lost++;
        return;
    }
    if (T.n == T.cap) {
        const int cap = T.cap ? T.cap * 2 : 8;
        char **j = (char **)realloc(T.json, sizeof *j * (size_t)cap);
        if (j) T.json = j;
        char **x = (char **)realloc(T.junit, sizeof *x * (size_t)cap);
        if (x) T.junit = x;
        if (!j || !x) {
            free(json), free(junit);
            T.lost++;
            return;
        }
        T.cap = cap;
    }
    T.json[T.n] = json, T.junit[T.n] = junit, T.n++;
}

/* A mod none of whose tests ran (it did not start, it has none, its runner stopped): one error */
static void keep_error(const char *id, const char *what, const char *why) {
    Buf j = {0}, x = {0};
    put(&j, "{\"mod\":"), put_json(&j, id), put(&j, ",\"where\":\"game\",\"error\":"), put_json(&j, why);
    put(&j, ",\"tests\":[],\"passed\":0,\"failed\":1,\"skipped\":0}");
    put(&x, "  <testsuite name=\""), put_xml(&x, id), put(&x, "\" tests=\"1\" failures=\"0\" errors=\"1\" skipped=\"0\">\n");
    put(&x, "    <testcase classname=\""), put_xml(&x, id), put(&x, "\" name=\"%s\"><error message=\"", what), put_xml(&x, why);
    put(&x, "\"/></testcase>\n  </testsuite>");
    if (j.lost || x.lost) free(j.s), free(x.s), j.s = x.s = NULL;   /* (not whole: lost, keep says) */
    keep(j.s, x.s, 0, 1, 0);
    hos_log_at(MODRT_LOG_WARN, "mod tests: %s: %s", id, why);
}

/* name in the results' folder, whole or not at all: written beside it, then renamed over it */
static int write_text(const char *name, const char *text) {
    char path[1200], part[1220];
    snprintf(path, sizeof path, "%s/%s", T.out, name);
    snprintf(part, sizeof part, "%s.part", path);
    FILE *f = fopen(part, "wb");   /* (a UTF-8 path: the game's code page is UTF-8) */
    if (!f) return 0;
    const size_t n = strlen(text);
    const int ok = fwrite(text, 1, n, f) == n;
    if (fclose(f) != 0 || !ok) return remove(part), 0;
    remove(path);   /* (Windows' rename does not replace) */
    if (rename(part, path) != 0) return remove(part), 0;
    return 1;
}

static void finish(const char *why) {
    if (T.finished) return;
    T.finished = 1;
    /* (results lost to memory: the report is not whole, so the run is not a pass, whatever its counts) */
    char lost[120] = "";
    if (T.lost && !why)
        snprintf(lost, sizeof lost, "the results of %d mod%s were lost (out of memory): the report is not whole", T.lost,
                 T.lost == 1 ? "" : "s"), why = lost;
    int code = why ? 2 : T.failed ? 1 : T.passed + T.skipped ? 0 : 2;
    Buf j = {0}, x = {0};
    put(&j, "{\"where\":\"game\",\"passed\":%d,\"failed\":%d,\"skipped\":%d,\"exit\":%d,", T.passed, T.failed, T.skipped, code);
    if (why) put(&j, "\"error\":"), put_json(&j, why), put(&j, ",");
    put(&j, "\"mods\":[");
    for (int i = 0; i < T.n; i++) put(&j, "%s%s", i ? "," : "", T.json[i] ? T.json[i] : "null");
    put(&j, "]}\n");
    put(&x, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<testsuites name=\"longshot mod tests (the game)\" tests=\"%d\" "
         "failures=\"%d\">\n", T.passed + T.failed + T.skipped, T.failed);
    for (int i = 0; i < T.n; i++) put(&x, "%s\n", T.junit[i] ? T.junit[i] : "");
    put(&x, "</testsuites>\n");
    /* (junit.xml first, results.json last: a results.json there says the report is whole. One not written is a run that
       did not finish, exit 2: a passing run whose report is lost is not a pass) */
    const int wrote = j.s && x.s && !j.lost && !x.lost && write_text("junit.xml", x.s) && write_text("results.json", j.s);
    if (!wrote) code = 2;
    hos_log_at(code ? MODRT_LOG_WARN : MODRT_LOG_INFO, "mod tests: %d passed, %d failed, %d skipped%s%s: %s%s/results.json "
               "(exit %d)", T.passed, T.failed, T.skipped, why ? ": " : "", why ? why : "", wrote ? "" : "NOT written to ",
               T.out, code);
    free(j.s), free(x.s);
    if (T.hooks.quit) T.hooks.quit(code);
}

/* ---- the test files ---- */

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int test_name(const char *n) {
    static const char *const ends[] = {".test.ts", ".test.mts", ".test.tsx", ".test.js", ".test.mjs"};
    const size_t k = strlen(n);
    for (size_t i = 0; i < sizeof ends / sizeof *ends; i++) {
        const size_t e = strlen(ends[i]);
        if (k > e && !strcmp(n + k - e, ends[i])) return 1;
    }
    return 0;
}

/* rel's test files (rel under root, '/' between folders) into out, as paths under root: how many */
static int find_tests(const char *root, const char *rel, char **out, int n, int depth) {
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/%s", root, rel);
#ifdef _WIN32
    char pattern[1300];
    snprintf(pattern, sizeof pattern, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return n;
    do {
        const char *name = fd.cFileName;
        const int folder = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const int link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    DIR *d = opendir(dir);
    if (!d) return n;
    for (struct dirent *e; (e = readdir(d));) {
        const char *name = e->d_name;
        char full[1500];
        snprintf(full, sizeof full, "%s/%s", dir, name);
        struct stat st;
        if (lstat(full, &st)) continue;
        const int folder = S_ISDIR(st.st_mode), link = S_ISLNK(st.st_mode);
#endif
        if (name[0] == '.' || link || n >= TEST_FILES) continue;
        char sub[1200];
        snprintf(sub, sizeof sub, "%s/%s", rel, name);
        if (folder && depth < 4 && strcmp(name, "node_modules")) n = find_tests(root, sub, out, n, depth + 1);
        else if (!folder && test_name(name) && (out[n] = (char *)malloc(strlen(sub) + 1))) strcpy(out[n++], sub);
#ifdef _WIN32
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    }
    closedir(d);
#endif
    return n;
}

/* The runner's entry: longshot/testing's run() over every test file, with the API's modules it drives the game with */
static char *entry_of(char **files, int n) {
    Buf b = {0};
    put(&b, "import run from \"longshot/testing\";\nimport * as longshot from \"longshot\";\n");
    static const char *const mods[] = {"game", "player", "input", "items", "actors", "mods", "camera", "world", "rules"};
    for (size_t i = 0; i < sizeof mods / sizeof *mods; i++) put(&b, "import %s from \"longshot/%s\";\n", mods[i], mods[i]);
    for (int i = 0; i < n; i++) {
        put(&b, "import * as t%d from ", i);
        Buf rel = {0};
        put(&rel, "./%s", files[i]);
        put_json(&b, rel.s ? rel.s : "");
        free(rel.s);
        put(&b, ";\n");
    }
    put(&b, "run([");
    for (int i = 0; i < n; i++) put(&b, "%s[", i ? ", " : ""), put_json(&b, files[i]), put(&b, ", t%d]", i);
    put(&b, "], { longshot");
    for (size_t i = 0; i < sizeof mods / sizeof *mods; i++) put(&b, ", %s", mods[i]);
    put(&b, " });\n");
    return b.s;
}

/* A runner for the mod's tests, running (its entry run, among the running mods): NULL with why. n: its test files */
static ModRt *make_runner(const char *id, const char *root, int *nfiles, char *why, size_t cap) {
    char *files[TEST_FILES];
    int n = find_tests(root, "test", files, 0, 0);
    if (!n) {
        snprintf(why, cap, "no test files: test/*.test.ts (or .js), run as they are: the game compiles TypeScript itself");
        return NULL;
    }
    qsort(files, (size_t)n, sizeof *files, by_name);
    char *src = entry_of(files, n);
    for (int i = 0; i < n; i++) free(files[i]);
    if (!src) return snprintf(why, cap, "out of memory"), NULL;
    char rid[200];
    snprintf(rid, sizeof rid, "tests:%s", id);
    ModRt *m = modrt_create(rid, root, RUNNER_GRANTS, MODRT_HEAP_LIMIT, why, cap);
    if (!m) {
        free(src);
        return NULL;
    }
    m->tests = 1;
    m->tests_entry = src;   /* (freed with the runtime) */
    if (!modrt_run_entry(m, ENTRY_NAME, why, cap) || m->stopped || !modrt_run_add(m)) {
        if (m->stopped && !why[0]) snprintf(why, cap, "%s", m->stop_why);
        modrt_destroy(m);
        return NULL;
    }
    *nfiles = n;
    return m;
}

static int start_runner(const char *id, const char *root, char *why, size_t cap) {
    int n = 0;
    ModRt *m = make_runner(id, root, &n, why, cap);
    if (!m) return 0;
    T.rt = m, T.reported = 0;
    snprintf(T.id, sizeof T.id, "%s", id);
    hos_log_at(MODRT_LOG_INFO, "mod tests: %s: %d test file%s of test/ run", id, n, n == 1 ? "" : "s");
    return 1;
}

/* ---- (longshot) a live run: the control bridge's mod_test (host/modapi/control_mods.c), in the game as it runs ---- */

static struct {
    ModRt *rt;              /* the runner running, NULL none */
    char id[160];
    char *filter;           /* the text a test's name holds to run, NULL every test */
    char *json;             /* its mod's results, once it reported */
    int passed, failed, skipped, reported, done;
    int making;             /* (its runner's entry runs now) */
    char why[400];          /* (done, no results) why */
} L;

int modrt_tests_live_start(const char *id, const char *root, const char *filter, char *why, size_t cap) {
    if (modrt_tests_on()) return snprintf(why, cap, "the game runs its test mode (--mod-tests): its own runs only"), 0;
    if (L.rt) return snprintf(why, cap, "the tests of %s run now: one live run at a time", L.id), 0;
    free(L.filter), free(L.json);
    memset(&L, 0, sizeof L);
    if (filter && filter[0] && !(L.filter = strdup(filter))) return snprintf(why, cap, "out of memory"), 0;
    int n = 0;
    snprintf(L.id, sizeof L.id, "%s", id);
    L.making = 1;   /* (its entry runs in make_runner: native.filter() is asked then) */
    L.rt = make_runner(id, root, &n, why, cap);
    L.making = 0;
    if (!L.rt) return 0;
    hos_log_at(MODRT_LOG_INFO, "mod tests: %s: %d test file%s of test/ run live (the control bridge's mod_test)%s%s", id, n,
               n == 1 ? "" : "s", L.filter ? ", the tests named with " : "", L.filter ? L.filter : "");
    return 1;
}

void modrt_tests_live_frame(void) {
    if (!L.rt) return;
    if (L.reported) {   /* (done: it stops, and the reap at this frame's end takes it) */
        modrt_stop(L.rt, "its tests are done");
        L.rt = NULL, L.done = 1;
    } else if (L.rt->stopped) {   /* (stopped by its faults before it reported) */
        snprintf(L.why, sizeof L.why, "the test runner stopped before its tests ended: %s", L.rt->stop_why);
        L.rt = NULL, L.done = 1;
    }
}

void modrt_tests_live_gone(const ModRt *m) {
    if (m && L.rt == m) {
        snprintf(L.why, sizeof L.why, "the test runner went before its tests ended: %s", m->stop_why);
        L.rt = NULL, L.done = 1;
    }
}

int modrt_tests_live_poll(char **json, char *why, size_t cap) {
    *json = NULL;
    if (!L.done) return L.rt ? 0 : (snprintf(why, cap, "no live run"), -1);
    L.done = 0;
    if (!L.json) return snprintf(why, cap, "%s", L.why[0] ? L.why : "no results"), -1;
    /* (the test mode's results.json, of this one mod) */
    Buf b = {0};
    const int code = L.failed ? 1 : L.passed + L.skipped ? 0 : 2;
    put(&b, "{\"where\":\"game\",\"live\":true,\"passed\":%d,\"failed\":%d,\"skipped\":%d,\"exit\":%d,", L.passed, L.failed,
        L.skipped, code);
    if (L.filter) put(&b, "\"filter\":"), put_json(&b, L.filter), put(&b, ",");
    put(&b, "\"mods\":[%s]}", L.json);
    free(L.json), L.json = NULL;
    if (!b.s || b.lost) return free(b.s), snprintf(why, cap, "out of memory"), -1;
    *json = b.s;
    return 1;
}

void modrt_tests_live_cancel(void) {
    if (L.rt) modrt_stop(L.rt, "its live run was let go"), L.rt = NULL;
    L.done = 0;
}

/* ---- the frame (loader.c on_frame, before anything of the mods' runs) ---- */

void modrt_tests_frame(void) {
    if (!modrt_tests_on() || T.finished) return;
    const int64_t now = hos_now_ns();
    if (!T.started_ns) {
        T.started_ns = now;
        hos_log_at(MODRT_LOG_INFO, "mod tests: on (HOS_MOD_TESTS=%s): each mod's tests run once it started and the game is in "
                   "play; the results go to %s", getenv("HOS_MOD_TESTS") ? getenv("HOS_MOD_TESTS") : "", T.out);
    }
    const char *limit = getenv("HOS_MOD_TESTS_TIMEOUT");
    const int64_t secs = limit && atoi(limit) > 0 ? atoi(limit) : RUN_TIMEOUT_S;
    if (now - T.started_ns > secs * 1000000000LL) {
        char why[160];
        snprintf(why, sizeof why, "the run took over %lld s (HOS_MOD_TESTS_TIMEOUT)", (long long)secs);
        if (T.rt) keep_error(T.id, "(the run)", why), modrt_stop(T.rt, "its tests ran out of time"), T.rt = NULL;
        finish(why);
        return;
    }
    if (T.rt) {
        if (T.reported) {   /* (done: it stops, and the reap at this frame's end takes it) */
            modrt_stop(T.rt, "its tests are done");
            T.rt = NULL;
        } else if (T.rt->stopped) {   /* (stopped by its faults before it reported: three in a minute) */
            char why[400];
            snprintf(why, sizeof why, "the test runner stopped before its tests ended: %s", T.rt->stop_why);
            keep_error(T.id, "(the runner)", why);
            T.rt = NULL;
        } else {
            return;
        }
    }
    for (;;) {
        const char *id = NULL, *root = NULL, *why = NULL;
        const int st = modrt_tests_row(T.k, &id, &root, &why);
        if (st == -2) {
            finish(T.n ? NULL : "no mod to test was found (a folder with mod.json, or a folder of them)");
            return;
        }
        if (st == 0) return;   /* (it is still starting: its entry runs at a frame of its own) */
        T.k++;
        if (st == -1) {
            char said[400];
            snprintf(said, sizeof said, "the mod did not start: %s", why && why[0] ? why : "(no reason given)");
            keep_error(id, "(the start)", said);
            continue;
        }
        char failed[400] = "";
        if (start_runner(id, root, failed, sizeof failed)) return;
        keep_error(id, "(the tests)", failed);
    }
}

/* ---- longshot/testing: the runner's own module (runtime.c resolves it for a runner alone) ---- */

static ModRt *mod_of(JSContext *cx) { return (ModRt *)JS_GetContextOpaque(cx); }

static JSValue n_mod(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    const ModRt *m = mod_of(cx);
    return JS_NewString(cx, !strncmp(m->id, "tests:", 6) ? m->id + 6 : m->id);
}
static JSValue n_save(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    const char *s = getenv("HOS_MOD_TESTS_SAVE");
    return s && s[0] ? JS_NewString(cx, s) : JS_NULL;
}
static JSValue n_destinations(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    JSValue a = JS_NewArray(cx);
    const char *child, *adult;
    for (int i = 0; T.hooks.destination && !JS_IsException(a) && T.hooks.destination(i, &child, &adult); i++) {
        JSValue d = JS_NewArray(cx);
        JS_SetPropertyUint32(cx, d, 0, child ? JS_NewString(cx, child) : JS_NULL);
        JS_SetPropertyUint32(cx, d, 1, adult ? JS_NewString(cx, adult) : JS_NULL);
        JS_SetPropertyUint32(cx, a, (uint32_t)i, d);
    }
    return a;
}
static JSValue n_teleport(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    int32_t index = -1;
    if (argc < 1 || JS_ToInt32(cx, &index, argv[0])) return JS_EXCEPTION;
    return JS_NewInt32(cx, T.hooks.teleport ? T.hooks.teleport(index) : 0);
}
static JSValue n_age(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    return JS_NewInt32(cx, T.hooks.age && argc > 0 ? T.hooks.age(JS_ToBool(cx, argv[0]) == 1) : 0);
}
static JSValue n_result(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    int32_t ticket = 0;
    if (argc < 1 || JS_ToInt32(cx, &ticket, argv[0])) return JS_EXCEPTION;
    char why[160] = "", map[96] = "";
    int accepted = 0;
    const int r = T.hooks.result ? T.hooks.result(ticket, why, sizeof why, map, sizeof map, &accepted) : -2;
    JSValue a = JS_NewArray(cx);
    JS_SetPropertyUint32(cx, a, 0, JS_NewInt32(cx, r));
    JS_SetPropertyUint32(cx, a, 1, JS_NewString(cx, why));
    JS_SetPropertyUint32(cx, a, 2, JS_NewString(cx, map));
    return a;
}
static JSValue n_filter(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    const ModRt *m = mod_of(cx);
    return L.filter && m->tests && (L.making || L.rt == m) ? JS_NewString(cx, L.filter) : JS_NULL;
}
static JSValue n_faults(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    const ModRt *m = mod_of(cx);
    JSValue a = JS_NewArray(cx);
    JS_SetPropertyUint32(cx, a, 0, JS_NewInt32(cx, m->faults_total));
    JS_SetPropertyUint32(cx, a, 1, JS_NewString(cx, m->last_error));
    return a;
}
static JSValue n_say(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    const char *s = argc > 0 ? JS_ToCString(cx, argv[0]) : NULL;
    if (s) hos_log_at(MODRT_LOG_INFO, "%s", s), JS_FreeCString(cx, s);
    return JS_UNDEFINED;
}
static JSValue n_report(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    const int live = m->tests && ((L.rt && L.rt == m) || L.making);   /* (L.making: it reported in its entry's own jobs) */
    if (argc < 2 || (live ? L.reported : T.rt != m || T.reported)) return JS_UNDEFINED;   /* (once, by the runner running) */
    size_t jn = 0, xn = 0;
    const char *j = JS_ToCStringLen(cx, &jn, argv[0]), *x = JS_ToCStringLen(cx, &xn, argv[1]);
    char *json = j ? (char *)malloc(jn + 1) : NULL, *junit = x ? (char *)malloc(xn + 1) : NULL;
    if (json) memcpy(json, j, jn + 1);
    if (junit) memcpy(junit, x, xn + 1);
    if (j) JS_FreeCString(cx, j);
    if (x) JS_FreeCString(cx, x);
    int32_t passed = 0, failed = 0, skipped = 0;
    if (argc > 2) JS_ToInt32(cx, &passed, argv[2]);
    if (argc > 3) JS_ToInt32(cx, &failed, argv[3]);
    if (argc > 4) JS_ToInt32(cx, &skipped, argv[4]);
    if (live) {   /* (a live run's: its results kept for mod_test's reply, nothing written) */
        free(junit);
        L.json = json, L.passed = passed, L.failed = failed, L.skipped = skipped, L.reported = 1;
        hos_log_at(failed ? MODRT_LOG_WARN : MODRT_LOG_INFO, "mod tests: %s: %d passed, %d failed, %d skipped (live)", L.id,
                   passed, failed, skipped);
        return JS_UNDEFINED;
    }
    keep(json, junit, passed, failed, skipped);
    T.reported = 1;
    hos_log_at(failed ? MODRT_LOG_WARN : MODRT_LOG_INFO, "mod tests: %s: %d passed, %d failed, %d skipped", T.id, passed,
               failed, skipped);
    return JS_UNDEFINED;
}

static int module_init(JSContext *cx, JSModuleDef *def) {
    JSValue obj = JS_GetModulePrivateValue(cx, def);
    const int ok = JS_SetModuleExport(cx, def, "default", JS_GetPropertyStr(cx, obj, "run")) >= 0;
    JS_FreeValue(cx, obj);
    return ok ? 0 : -1;
}

JSModuleDef *modrt_tests_module(JSContext *cx, ModRt *m) {
    if (!m->tests) {
        JS_ThrowReferenceError(cx, "import \"longshot/testing\": the test runner's module (the game's test mode)");
        return NULL;
    }
    static const struct { const char *name; JSCFunction *fn; int length; } fns[] = {
        {"mod", n_mod, 0}, {"save", n_save, 0}, {"destinations", n_destinations, 0}, {"teleport", n_teleport, 1},
        {"age", n_age, 1}, {"result", n_result, 1}, {"faults", n_faults, 0}, {"say", n_say, 1}, {"report", n_report, 5},
        {"filter", n_filter, 0},
    };
    JSValue native = JS_NewObjectProto(cx, JS_NULL);
    int ok = !JS_IsException(native);
    for (size_t i = 0; ok && i < sizeof fns / sizeof *fns; i++)
        ok = JS_DefinePropertyValueStr(cx, native, fns[i].name, JS_NewCFunction(cx, fns[i].fn, fns[i].name, fns[i].length),
                                       JS_PROP_ENUMERABLE) >= 0;
    /* (report's counts from the runner's summary: its JSON's passed, failed and skipped, given as numbers too) */
    JSValue fn = ok ? JS_Eval(cx, modtesting_js_source, sizeof modtesting_js_source - 1, "<longshot/testing>",
                              JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT) : JS_EXCEPTION;
    JSValue lib = JS_IsFunction(cx, fn) ? JS_Call(cx, fn, JS_UNDEFINED, 1, (JSValueConst *)&native) : JS_EXCEPTION;
    JS_FreeValue(cx, fn);
    JS_FreeValue(cx, native);
    if (JS_IsException(lib)) return NULL;
    JSModuleDef *def = JS_NewCModule(cx, "longshot/testing", module_init);
    ok = def && JS_AddModuleExport(cx, def, "default") >= 0 && JS_SetModulePrivateValue(cx, def, JS_DupValue(cx, lib)) >= 0;
    JS_FreeValue(cx, lib);
    return ok ? def : NULL;
}
