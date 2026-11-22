/* host/mod_archive.c driven from the command line, for tests/test_mod_archive.py:

     mod_archive_test open <archive>             "ok <count> <manifest> <emulator>" and "entry <folder> <size> <name>" lines,
                                                 or "refused <why>"
     mod_archive_test unpack <archive> <cache>   "unpacked <folder>", or "refused <why>"
     mod_archive_test read <archive> <name>      the entry's bytes on stdout, or "refused <why>"
     mod_archive_test memory <archive>           as open, with the archive read into memory first
     mod_archive_test limits <entries> <total> <entry> <name> <archive>
                                                 as open, with those limits (the rest the defaults) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod_archive.h"

static int listing(ModArchive *a) {
    printf("ok %d %d %d\n", mod_archive_count(a), mod_archive_has_manifest(a), mod_archive_is_emulator_mod(a));
    for (int i = 0; i < mod_archive_count(a); i++)
        printf("entry %d %llu %s\n", mod_archive_is_folder(a, i), (unsigned long long)mod_archive_size(a, i), mod_archive_name(a, i));
    return 0;
}

int main(int argc, char **argv) {
    char why[MOD_ARCHIVE_WHY];
    if (argc < 3) return 2;
    if (!strcmp(argv[1], "limits")) {
        if (argc < 7) return 2;
        ModArchiveLimits l;
        mod_archive_limits_default(&l);
        l.max_entries = (uint32_t)strtoul(argv[2], NULL, 10);
        l.max_total = strtoull(argv[3], NULL, 10);
        l.max_entry = strtoull(argv[4], NULL, 10);
        l.max_name = (uint32_t)strtoul(argv[5], NULL, 10);
        ModArchive *a = mod_archive_open(argv[6], &l, why, sizeof why);
        if (!a) return printf("refused %s\n", why), 0;
        listing(a);
        mod_archive_close(a);
        return 0;
    }
    if (!strcmp(argv[1], "memory")) {
        FILE *f = fopen(argv[2], "rb");
        if (!f) return 2;
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *buf = (char *)malloc(n ? (size_t)n : 1);
        if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) return 2;
        fclose(f);
        ModArchive *a = mod_archive_open_memory(buf, (size_t)n, NULL, why, sizeof why);
        if (!a) return printf("refused %s\n", why), 0;
        listing(a);
        mod_archive_close(a);
        free(buf);
        return 0;
    }
    ModArchive *a = mod_archive_open(argv[2], NULL, why, sizeof why);
    if (!a) return printf("refused %s\n", why), 0;
    int rc = 0;
    if (!strcmp(argv[1], "open")) listing(a);
    else if (!strcmp(argv[1], "unpack") && argc > 3) {
        char out[4096];
        if (mod_archive_unpack(a, argv[3], out, sizeof out, why, sizeof why)) printf("unpacked %s\n", out);
        else printf("refused %s\n", why);
    } else if (!strcmp(argv[1], "read") && argc > 3) {
        void *data;
        size_t size;
        if (mod_archive_read(a, mod_archive_find(a, argv[3]), 1 << 20, &data, &size, why, sizeof why)) {
            fwrite(data, 1, size, stdout);
            free(data);
        } else printf("refused %s\n", why);
    } else rc = 2;
    mod_archive_close(a);
    return rc;
}
