/* Event flow patches (host/mod_evfl.c, host/mod_patch.c "flow") without a game, for tests/test_mod_evfl.py: a made-up flow
   (the test writes it), patch files applied in their order, each with its mod's name, the result written out. Prints
   each patch file's parse error, each op that does not apply, how many applied, and the conflicts mod_patch_conflicts
   finds among the patches.

       mod_evfl_test <flow in> <flow out> <mod>=<patch.json> [<mod>=<patch.json> ...] */
#include "mod_evfl.h"
#include "mod_patch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *slurp(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    void *b = malloc(*n + 1);
    if (!b || fread(b, 1, *n, f) != *n) return NULL;
    fclose(f);
    return b;
}
static void failed(int op, const char *why, void *ctx) { printf("%s: op %d: %s\n", (const char *)ctx, op + 1, why); }
static void conflict(const char *path, int loser, int winner, void *ctx) {
    (void)ctx;
    printf("conflict %s %d %d\n", path, loser, winner);
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    size_t n;
    uint8_t *cur = (uint8_t *)slurp(argv[1], &n);
    if (!cur) return 3;
    ModPatch patches[8];
    ModPatchUse uses[8];
    int np = 0;
    for (int a = 3; a < argc && np < 8; a++) {
        char *eq = strchr(argv[a], '=');
        if (!eq) return 2;
        *eq = 0;
        size_t tn;
        char *text = (char *)slurp(eq + 1, &tn);
        char why[300];
        if (!text || !mod_patch_parse(text, tn, &patches[np], why, sizeof why)) {
            printf("%s: not a patch file: %s\n", argv[a], text ? why : "unreadable");
            continue;
        }
        if (patches[np].kind != MOD_PATCH_FLOW) {
            printf("%s: not a flow patch\n", argv[a]);
            continue;
        }
        const ModJson **ops = (const ModJson **)calloc((size_t)patches[np].nops, sizeof *ops);
        for (int i = 0; i < patches[np].nops; i++) ops[i] = patches[np].ops[i].value;
        int done = 0;
        size_t on = 0;
        uint8_t *out = mod_evfl_apply(cur, n, ops, patches[np].nops, argv[a], failed, argv[a], &done, &on, why, sizeof why);
        printf("%s: applied %d of %d%s%s\n", argv[a], done, patches[np].nops, out ? "" : ": ", out ? "" : why);
        if (out) free(cur), cur = out, n = on;
        free(ops);
        uses[np] = (ModPatchUse){&patches[np], np};
        np++;
    }
    printf("conflicts %d\n", mod_patch_conflicts(uses, np, conflict, NULL));
    FILE *f = fopen(argv[2], "wb");
    if (!f || fwrite(cur, 1, n, f) != n) return 4;
    fclose(f);
    for (int i = 0; i < np; i++) mod_patch_free(&patches[i]);
    free(cur);
    return 0;
}
