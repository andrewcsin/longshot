/* host/romfs_index.c against a romfs unpacked from the same .nup: every file found, of its size, read whole and in
   pieces from four threads at once, equal to the unpacked one; folders listed; paths spelled as the game spells them.
   Built and run by rust/crates/game-files (romfs.rs, the_host_s_reader), which makes the synthetic .nup, its index and
   the unpacked romfs.

       romfs_index_test <index> <unpacked romfs folder> <list of the files, one a line> */
#include "../host/romfs_index.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HosRomfsIndex *ix;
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

/* every file, read in pieces of 7 bytes (or the unpacked file), checked against the folder's */
static void *check_all(void *arg) {
    (void)arg;
    for (int i = 0; i < count; i++) {
        char path[2048];
        snprintf(path, sizeof path, "%s/%s", root, names[i]);
        size_t want_n = 0;
        unsigned char *want = slurp(path, &want_n);
        HosRomfsEntry e;
        if (hos_romfs_index_find(ix, names[i], &e) != 1 || e.size != want_n) { failed("find", names[i]); free(want); continue; }
        unsigned char *got = (unsigned char *)malloc(want_n + 1);
        size_t done = 0;
        if (e.unpacked) {
            char up[2048];
            size_t un = 0;
            unsigned char *u = hos_romfs_index_unpacked_path(ix, names[i], up, sizeof up) ? slurp(up, &un) : NULL;
            if (u && un == want_n) memcpy(got, u, un), done = un;
            free(u);
        } else {
            while (done < want_n) {
                const int64_t n = hos_romfs_index_read(ix, &e, done, got + done, 7);
                if (n <= 0) break;
                done += (size_t)n;
            }
            if (hos_romfs_index_read(ix, &e, want_n, got, 1) != 0) failed("read past the end", names[i]);
        }
        if (done != want_n || memcmp(got, want, want_n)) failed("bytes", names[i]);
        free(got);
        free(want);
    }
    return NULL;
}

static void counted(void *arg, const char *name, int is_dir, uint64_t size) {
    (void)size;
    printf("  %s%s\n", name, is_dir ? "/" : "");
    ++*(int *)arg;
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    char why[512];
    ix = hos_romfs_index_open(argv[1], why, sizeof why);
    if (!ix) { fprintf(stderr, "open: %s\n", why); return 1; }
    snprintf(root, sizeof root, "%s", argv[2]);
    FILE *list = fopen(argv[3], "r");
    char line[1024];
    while (list && fgets(line, sizeof line, list)) {
        line[strcspn(line, "\r\n")] = 0;
        names = (char **)realloc(names, sizeof *names * (size_t)(count + 1));
        names[count++] = strdup(line);
    }
    if (list) fclose(list);
    pthread_t t[4];
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, check_all, NULL);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    /* the game's spellings: a backslash, a doubled separator, a leading one */
    HosRomfsEntry e;
    if (hos_romfs_index_find(ix, "/Pack\\\\ZsDic.pack.zs", &e) != 1) failed("spelling", "Pack/ZsDic.pack.zs");
    if (hos_romfs_index_find(ix, "Pack", NULL) != 2 || hos_romfs_index_find(ix, "", NULL) != 2) failed("folder", "Pack");
    if (hos_romfs_index_find(ix, "Pac", NULL) != 0 || hos_romfs_index_find(ix, "Pack/ZsDic", NULL) != 0) failed("no such", "Pac");
    int n = 0;
    printf("root:\n");
    if (hos_romfs_index_list(ix, "", counted, &n) != n || n == 0) failed("list", "root");
    printf("System:\n");
    n = 0;
    if (hos_romfs_index_list(ix, "System/", counted, &n) != 1) failed("list", "System");
    if (hos_romfs_index_list(ix, "big.bin", counted, &n) != -1) failed("list a file", "big.bin");
    hos_romfs_index_close(ix);
    /* a .nup that is not the index's: said, with its code */
    if (failures == 0) printf("ok %d files\n", count);
    return failures ? 1 : 0;
}
