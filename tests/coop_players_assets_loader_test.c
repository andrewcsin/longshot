/* Authored host-context adapter for test_coop_players_assets.py.
   mods.c is compiled unchanged; directory enumeration and file indexing are real.
   No game, guest calls, asset decoding or prompt generation runs here. */
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

const char *hos_romfs_dir;

void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("LOG\t", stdout);
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
}

int hos_ini_option(const char *key, int otherwise) {   /* the options file's coop_players and coop lines, when the test gives them */
    const char *value = !strcmp(key, "coop_players") ? getenv("TEST_PLAYERS_OPTION") : !strcmp(key, "coop") ? getenv("TEST_COOP_OPTION") : NULL;
    return value ? atoi(value) : otherwise;
}

int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) {
    (void)key; (void)mod; (void)out; (void)cap;
    return 0;
}

int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) {   /* (mods.c asks it where no mod has the file: the texts' PC wording) */
    (void)key; (void)mod; (void)out; (void)cap;
    return 0;
}

/* prompts.c's merge of a mod's resource size table with the generated one's entries (mods.c asks it when a mod replaces only the table).
   Its own work (zstd frames, the tables' entries) is tested over real folders in test_mods_size_table.py; here only what mods.c does with
   the answer: TEST_MERGE is "ok" (the merged table is at TEST_MERGED_OUT, 8 entries went in) or the sentence it cannot give; nothing
   in the environment: it cannot. Every call is printed, with the two tables it was given. */
int hos_prompts_merge_sizes(const char *mod, const char *ours, char *out, size_t cap, int *raised, char *why, size_t why_cap) {
    const char *mode = getenv("TEST_MERGE");
    printf("MERGE\t%s\t%s\n", mod, ours);
    if (mode && !strcmp(mode, "ok")) {
        snprintf(out, cap, "%s", getenv("TEST_MERGED_OUT"));
        *raised = 8;
        return 1;
    }
    snprintf(why, why_cap, "%s", mode ? mode : "this fixture has no merge");
    return 0;
}

void hos_mods_init(const char *image_path);
int hos_coop_players_assets(void);
int hos_mods_file(const char *rel, char *out, size_t cap);
int hos_mods_dir_extras(const char *rel, const char *base_dir, void (*fn)(void *, const char *, int, uint64_t), void *arg);

static void listed(void *rel, const char *name, int is_dir, uint64_t size) {   /* (nn_fs.c's folder listing: what mods add to a folder) */
    (void)size;
    printf("DIR\t%s\t%s\t%d\n", (const char *)rel, name, is_dir);
}

int main(int argc, char **argv) {
    hos_romfs_dir = getenv("TEST_ROMFS");
    hos_mods_init(NULL);
    printf("READY\t%d\n", hos_coop_players_assets());
    for (int i = 1; i < argc; i++) {
        char out[4096];
        if (argv[i][0] == '@') {   /* "@AS": the mod entries directly in that RomFS folder, as the game's directory listing gets them */
            hos_mods_dir_extras(argv[i] + 1, "<", listed, argv[i] + 1);   /* ("<": no such game folder: every entry counts) */
            continue;
        }
        const int found = hos_mods_file(argv[i], out, sizeof out);
        printf("FILE\t%s\t%s\n", argv[i], found ? out : "(base)");
    }
    return 0;
}
