/* host/romfs.c, the host's one API over the game's RomFS, on both its backends: the .nup's index (host/romfs_index.c,
   zstd-stored files decoded at open with third_party/zstd) and a romfs folder. Against a romfs unpacked from the same
   .nup: every file found, of its size, read whole and in pieces from four threads at once, equal to the unpacked one;
   the two backends' folder listings the same; paths spelled as the game spells them; any case where it is asked for.
   Built and run by rust/crates/game-files (romfs.rs, the_host_s_reader), which makes the synthetic .nup, its index and
   the unpacked romfs, and checks that a .nup that is not the index's is refused.

       romfs_test <index> <unpacked romfs folder> <list of the files, one a line> */
#include "../host/romfs.h"
#include "../host/romfs_index.h"
#include "zstd.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *hos_romfs_dir;        /* (the host's: nn_fs.c) */
HosRomfsIndex *hos_romfs_index;
static int whole_decodes;   /* (how often a zstd-stored file was decoded whole: once per file kept, never for a head) */
size_t hos_zs_frame(void *dst, size_t cap, const void *src, size_t n);
size_t hos_zs_frame(void *dst, size_t cap, const void *src, size_t n) {   /* (the host's: zs.c) */
    __atomic_add_fetch(&whole_decodes, 1, __ATOMIC_RELAXED);
    const size_t got = ZSTD_decompress(dst, cap, src, n);
    return ZSTD_isError(got) ? (size_t)-1 : got;
}
size_t hos_zs_frame_head(void *dst, size_t cap, const void *src, size_t n);
size_t hos_zs_frame_head(void *dst, size_t cap, const void *src, size_t n) {   /* (the host's: zs.c) */
    ZSTD_DCtx *ctx = ZSTD_createDCtx();
    ZSTD_inBuffer ib = {src, n, 0};
    ZSTD_outBuffer ob = {dst, cap, 0};
    size_t r = 1;
    while (ob.pos < cap && r && ib.pos < ib.size && !ZSTD_isError(r = ZSTD_decompressStream(ctx, &ob, &ib))) {}
    ZSTD_freeDCtx(ctx);
    return ZSTD_isError(r) || (ob.pos < cap && r) ? (size_t)-1 : ob.pos;
}
void hos_log(const char *fmt, ...);
void hos_log(const char *fmt, ...) { (void)fmt; }

static char root[1024];
static char **names;
static int count, failures;

static unsigned char *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = (unsigned char *)malloc(*n + 1);
    if (fread(b, 1, *n, f) != *n) free(b), b = NULL;
    fclose(f);
    return b;
}

static void failed(const char *what, const char *name) {
    __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
    fprintf(stderr, "FAIL %s: %s\n", what, name);
}

/* every file read whole, and open in pieces of 7 bytes, checked against the unpacked one */
static void *check_all(void *arg) {
    (void)arg;
    for (int i = 0; i < count; i++) {
        char path[2048];
        snprintf(path, sizeof path, "%s/%s", root, names[i]);
        size_t want_n = 0, whole_n = 0;
        unsigned char *want = slurp(path, &want_n);
        uint64_t size = 0;
        if (hos_romfs_stat(names[i], &size) != 1 || size != want_n) { failed("stat", names[i]); free(want); continue; }
        unsigned char *whole = hos_romfs_read(names[i], &whole_n, 1u << 30);
        if (!whole || whole_n != want_n || memcmp(whole, want, want_n)) failed("read", names[i]);
        free(whole);
        HosRomfsFile *f = hos_romfs_open(names[i]);
        unsigned char *got = (unsigned char *)malloc(want_n + 1);
        size_t done = 0;
        while (f && done < want_n) {
            const int64_t n = hos_romfs_file_read(f, done, got + done, 7);
            if (n <= 0) break;
            done += (size_t)n;
        }
        if (!f || hos_romfs_file_size(f) != want_n || hos_romfs_file_read(f, want_n, got, 1) != 0) failed("open", names[i]);
        if (done != want_n || memcmp(got, want, want_n)) failed("pieces", names[i]);
        hos_romfs_file_close(f);
        free(got);
        free(want);
    }
    return NULL;
}

/* a folder's listing, sorted, as one string "a b/ c " (folders with a /) */
typedef struct { char *lines[256]; int n; } Listing;
static void collect(void *arg, const char *name, int is_dir, uint64_t size) {
    (void)size;
    Listing *l = (Listing *)arg;
    if (!l || l->n >= 256) return;
    l->lines[l->n] = (char *)malloc(strlen(name) + 2);
    sprintf(l->lines[l->n++], "%s%s", name, is_dir ? "/" : "");
}
static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static char *listing(const char *rel) {
    Listing l = {{0}, 0};
    if (hos_romfs_list(rel, collect, &l) < 0) return NULL;
    qsort(l.lines, (size_t)l.n, sizeof *l.lines, by_name);
    char *out = (char *)calloc(1, 4096);
    for (int i = 0; i < l.n; i++) {
        if (strlen(out) + strlen(l.lines[i]) + 2 < 4096) strcat(strcat(out, l.lines[i]), " ");
        free(l.lines[i]);
    }
    return out;
}

static void pass(const char *mode) {
    pthread_t t[4];
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, check_all, NULL);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    if (hos_romfs_stat("/Pack\\\\ZsDic.pack.zs", NULL) != 1) failed("spelling", mode);   /* (the game's: \, //, a leading /) */
    if (hos_romfs_stat("Pack", NULL) != 2 || hos_romfs_stat("", NULL) != 2) failed("folder", mode);
    if (hos_romfs_stat("Pac", NULL) != 0 || hos_romfs_stat("Pack/ZsDic", NULL) != 0 || hos_romfs_open("Pack")) failed("no such", mode);
    char spelled[256];
    if (!hos_romfs_case("pack/ZSDIC.PACK.zs", spelled, sizeof spelled) || strcmp(spelled, "Pack/ZsDic.pack.zs")) failed("case", mode);
    if (hos_romfs_case("pack/none.zs", spelled, sizeof spelled) || strcmp(spelled, "pack/none.zs")) failed("case of none", mode);
    if (hos_romfs_list("big.bin", collect, NULL) != -1) failed("list a file", mode);
    /* a folder in any case (a mod's ui/ where the game has UI/), and of two names that differ in case only, the very one */
    if (!hos_romfs_case("pack", spelled, sizeof spelled) || strcmp(spelled, "Pack")) failed("case of a folder", mode);
    if (!hos_romfs_case("SYSTEM/resource", spelled, sizeof spelled) || strcmp(spelled, "System/Resource")) failed("case of a folder", mode);
    if (!hos_romfs_case("Case/same.txt", spelled, sizeof spelled) || strcmp(spelled, "Case/same.txt")) failed("the very spelling", mode);
    if (!hos_romfs_case("Case/Same.txt", spelled, sizeof spelled) || strcmp(spelled, "Case/Same.txt")) failed("the very spelling", mode);
    if (!hos_romfs_ready()) failed("ready", mode);
}

int main(int argc, char **argv) {
    char why[512];
    if (argc == 3 && !strcmp(argv[1], "bad")) {   /* (a damaged index: refused, said as romfs_index_bad) */
        HosRomfsIndex *ix = hos_romfs_index_open(argv[2], why, sizeof why);
        if (ix) hos_romfs_index_close(ix);
        printf("%s\n", ix ? "opened" : why);
        return !ix && !strncmp(why, "romfs_index_bad:", 16) ? 0 : 1;
    }
    if (argc != 4) return 2;
    snprintf(root, sizeof root, "%s", argv[2]);
    FILE *list = fopen(argv[3], "r");
    char line[1024];
    while (list && fgets(line, sizeof line, list)) {
        line[strcspn(line, "\r\n")] = 0;
        names = (char **)realloc(names, sizeof *names * (size_t)(count + 1));
        names[count++] = strdup(line);
    }
    if (list) fclose(list);
    char beside[64];   /* (the index beside image.bin: either separator, the last one; a path that does not fit refused) */
    if (!hos_romfs_index_beside("C:\\Games\\Oot/x\\image.bin", beside, sizeof beside) || strcmp(beside, "C:\\Games\\Oot/x\\longshot_romfs.idx") ||
        !hos_romfs_index_beside("/g/image.bin", beside, sizeof beside) || strcmp(beside, "/g/longshot_romfs.idx") ||
        !hos_romfs_index_beside("image.bin", beside, sizeof beside) || strcmp(beside, "longshot_romfs.idx") ||
        hos_romfs_index_beside("/a/very/long/path/that/does/not/fit/in/sixty-four/bytes/image.bin", beside, sizeof beside))
        failed("the index beside the image", beside);
    hos_romfs_dir = "/no/such/romfs";   /* (the game's, beside image.bin: no folder there) */
    if (hos_romfs_ready()) failed("ready", "no index and no folder");
    hos_romfs_index = hos_romfs_index_open(argv[1], why, sizeof why);
    if (!hos_romfs_index) { fprintf(stderr, "open: %s\n", why); return 1; }
    /* a zstd-stored file's first bytes, from its frame's start; then opened twice: decoded once, kept between */
    unsigned char head[8];
    uint64_t big = 0;
    if (hos_romfs_head("big.bin", head, sizeof head, &big) != 8 || whole_decodes) failed("a head without a whole decode", "big.bin");
    for (int i = 0; i < 2; i++) hos_romfs_file_close(hos_romfs_open("big.bin"));
    if (whole_decodes != 1) failed("a closed copy kept", "big.bin");
    pass("index");
    const char *folders[] = {"", "Pack", "Model", "System/Resource"};
    char *from_index[4];
    for (int i = 0; i < 4; i++) from_index[i] = listing(folders[i]);
    hos_romfs_index_close(hos_romfs_index);
    hos_romfs_index = NULL;
    hos_romfs_dir = root;
    pass("folder");
    for (int i = 0; i < 4; i++) {
        char *from_folder = listing(folders[i]);
        if (!from_index[i] || !from_folder || strcmp(from_index[i], from_folder)) failed("the same listing", folders[i]);
        if (i == 0) printf("root: %s\n", from_folder ? from_folder : "");
        free(from_folder);
        free(from_index[i]);
    }
    if (failures == 0) printf("ok %d files\n", count);
    return failures ? 1 : 0;
}
