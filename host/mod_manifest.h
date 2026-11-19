/* A mod's manifest, mod.json, read and checked (host/mod_manifest.c), and the dependency resolver that decides which of the
   enabled mods load and in which order (host/mod_resolve.c). The Modding API spec's sections 5.1 to 5.3, 9.8, 12.4 and
   14.1; every field, default and rule is written for mod authors in docs/modding/manifest.md, and the resolver's algorithm
   step by step in docs/modding/manifest.md#how-the-resolver-decides.

   The launcher (C#) resolves too, to decide what to fetch; it implements the same rules and passes the same vectors:
   tests/mod_vectors/manifest.json (which manifests are taken, and which field refuses the others) and
   tests/mod_vectors/resolve.json (what loads, in which order, and why the rest does not). A change of a rule here is a
   change of those vectors and of that page.

   Plain C, no game state and no globals. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint32_t major, minor, patch; } ModVersion;

enum { MOD_ID_PART = 64 };   /* bytes of an owner or a name */
enum { MOD_VERSION_PART_MAX = 65535 };

enum ModDepKind {
    MOD_DEP_REQUIRED,      /* (no prefix) loads after it; does not load without it */
    MOD_DEP_OPTIONAL,      /* ?   loads after it when it loads */
    MOD_DEP_HIDDEN,        /* (?) the same, not shown to players */
    MOD_DEP_INCOMPATIBLE,  /* !   cannot be enabled together */
    MOD_DEP_UNORDERED      /* ~   required, but does not order (breaks a cycle) */
};
enum ModDepOp { MOD_OP_ANY, MOD_OP_LT, MOD_OP_LE, MOD_OP_EQ, MOD_OP_GE, MOD_OP_GT };

typedef struct {
    int kind;             /* ModDepKind */
    char *id;             /* owner/name, or "longshot" (the Longshot release) */
    int op;               /* ModDepOp */
    ModVersion version;   /* (op != MOD_OP_ANY) */
} ModDep;

enum ModMultiplayer { MOD_MP_LOCAL, MOD_MP_ALL, MOD_MP_HOST };
enum ModSaves { MOD_SAVES_SHARED, MOD_SAVES_SEPARATE };

typedef struct {
    char *id, *name, *license, *runtime, *entry, *default_language;
    ModVersion version;
    int has_api;                  /* api given: */
    uint32_t api_major, api_minor;
    char **builds;                /* game.builds; ["*"] when absent */
    int nbuilds;
    char **permissions, **optional_permissions;
    int npermissions, noptional_permissions;
    ModDep *deps;
    int ndeps;
    char **requires, **claims, **replaces;
    int nrequires, nclaims, nreplaces;
    int multiplayer, saves;       /* ModMultiplayer, ModSaves */
    int nsettings, nsites;        /* (their contents are checked by their own readers: sections 11.5 and 8.3) */
} ModManifest;

enum {
    MOD_MANIFEST_BUILTIN = 1   /* the engine's own content: a longshot/ id is allowed */
};

/* The manifest of a mod.json's text: 1, or 0 with why and *field (the top-level key at fault, or "" for the file itself:
   a constant). m needs no value before; mod_manifest_free it either way */
int mod_manifest_parse(ModManifest *m, const char *text, size_t len, unsigned flags, char *why, size_t why_cap, const char **field);
void mod_manifest_free(ModManifest *m);

/* "1.2.0": three whole numbers from 0 to 65535, no leading zeros. A dependency's version may stop after one or two
   ("2", "2.1": the rest 0). 1, or 0 */
int mod_version_parse(const char *s, ModVersion *v, int allow_short);
int mod_version_cmp(ModVersion a, ModVersion b);
int mod_version_satisfies(ModVersion v, int op, ModVersion want);
/* "owner/name": each 1 to 64 of a-z 0-9 . _ -, starting and ending with a letter or a digit, no two of . _ - together. 1, or 0 */
int mod_id_valid(const char *id);
/* One entry of "dependencies": 1, or 0 with why. dep->id malloc'd */
int mod_dep_parse(const char *s, ModDep *dep, char *why, size_t why_cap);

/* ---- the resolver (host/mod_resolve.c) ---- */

typedef struct {
    const char *id;
    int enabled;
    const char *version;   /* a pinned version, or NULL for the newest installed */
} ModListEntry;

typedef struct {
    const ModManifest *const *installed;   /* every mod there, at most one per id and version (a folder before a package) */
    int ninstalled;
    const ModListEntry *list;              /* mods.json's "mods", in its order */
    int nlist;
    ModVersion longshot;                   /* this Longshot release */
    uint32_t api_major, api_minor;         /* this Longshot's API version */
    const char *game_build;                /* the game's build id, or NULL: game.builds not checked */
    const char *const *features;           /* the API features this game has, or NULL: requires not checked */
    int nfeatures;
} ModResolveInput;

/* Why an enabled mod does not load: the codes the vectors and the launcher use */
#define MOD_OFF_REASONS(X) \
    X(NOT_INSTALLED, "not-installed")                 /* no mod with this id is there */ \
    X(VERSION_NOT_INSTALLED, "version-not-installed") /* the pinned version is not there */ \
    X(API, "api")                                     /* written for an API this Longshot does not run */ \
    X(LONGSHOT, "longshot")                           /* needs another Longshot release */ \
    X(GAME_BUILD, "game-build")                       /* not for this game's build */ \
    X(FEATURE, "feature")                             /* requires an API feature this game lacks */ \
    X(DEPENDENCY_MISSING, "dependency-missing")       /* a required mod is not there */ \
    X(DEPENDENCY_DISABLED, "dependency-disabled")     /* a required mod is there and off */ \
    X(DEPENDENCY_FAILED, "dependency-failed")         /* a required mod is on and does not load itself */ \
    X(DEPENDENCY_VERSION, "dependency-version")       /* a required or optional mod loads at a version it does not take */ \
    X(INCOMPATIBLE, "incompatible")                   /* it names a loading mod incompatible */ \
    X(CLAIM, "claim")                                 /* another loading mod claims what it claims */ \
    X(CYCLE, "cycle")                                 /* its dependencies order it after itself */
enum ModOffReason {
#define X(name, code) MOD_OFF_##name,
    MOD_OFF_REASONS(X)
#undef X
    MOD_OFF_COUNT
};
const char *mod_off_code(int reason);

typedef struct {
    const char *id;       /* the list's id */
    int reason;           /* ModOffReason */
    char *other;          /* the mod, feature, build or claim the reason names (malloc'd), or NULL */
} ModOff;

typedef struct {
    const ModManifest **order;   /* the mods that load, in load order */
    int norder;
    ModOff *off;                 /* the enabled mods that do not, in the list's order */
    int noff;
} ModResolveResult;

/* 1, or 0 when out of memory */
int mod_resolve(const ModResolveInput *in, ModResolveResult *out);
void mod_resolve_free(ModResolveResult *r);

#ifdef __cplusplus
}
#endif
