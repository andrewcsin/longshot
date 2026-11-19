/* Authored host-context adapter for test_coop_mods.py: the real host/mods.c (which finds the mods) and the real host/coop_mods.c (which hashes them on a
   thread of its own) over a mods folder the driver makes, with the co-op session's setter replaced by one that prints what it is given.
   Prints, one per line: LOG <text> for every game log line, DIGEST <known> <count> <shown> <whole as 16 hex digits>, ENTRY <name> <hash as 8 hex digits>, and
   PENDING when no digest has come after 30 seconds. No game, no guest code, no network. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_net.h"
#include "coop_proto.h"

const char *hos_romfs_dir;

void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("LOG ", stdout);
    vprintf(fmt, ap);
    putchar('\n');
    fflush(stdout);
    va_end(ap);
}
int hos_ini_option(const char *key, int otherwise) { (void)key; return otherwise; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
int hos_prompts_merge_sizes(const char *mod, const char *ours, char *out, size_t cap, int *raised, char *why, size_t why_cap) {   /* prompts.c's merge of a mod's size table (mods.c asks it): not under test here, it cannot merge */
    (void)mod; (void)ours; (void)out; (void)cap; (void)raised; (void)why; (void)why_cap;
    return 0;
}
int64_t hos_now_ns(void) { return 0; }   /* (mods.c times its size table merge) */
uint8_t *hos_zs_read(const char *path, size_t *n, size_t limit) { (void)path; (void)n; (void)limit; return NULL; }   /* (host/zs.c: no size table here) */
uint64_t hos_zs_content_size(const char *path) { (void)path; return 0; }
int hos_zs_write(const char *path, const uint8_t *data, size_t n) { (void)path; (void)data; (void)n; return 0; }

static CoopMods got;
static volatile int have;
void coop_set_mods(const CoopMods *mods) {
    got = *mods;
    __atomic_store_n(&have, 1, __ATOMIC_RELEASE);
}

void hos_mods_init(const char *image_path);
void hos_coop_mods_start(void);

int main(void) {
    hos_mods_init(NULL);
    hos_coop_mods_start();
    for (int i = 0; i < 3000 && !__atomic_load_n(&have, __ATOMIC_ACQUIRE); i++) coop_sleep_ms(10);
    if (!__atomic_load_n(&have, __ATOMIC_ACQUIRE)) {
        puts("PENDING");
        return 1;
    }
    printf("DIGEST %u %u %u %016llx\n", got.known, got.count, got.shown, (unsigned long long)got.whole);
    for (unsigned i = 0; i < got.shown; i++) printf("ENTRY %s %08x\n", got.mod[i].name, got.mod[i].hash);
    return 0;
}
