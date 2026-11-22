/* A mod's manifest, mod.json, read and checked (host/mod_manifest.c), and the dependency resolver that decides which of the
   enabled mods load and in which order (host/mod_resolve.c). The Modding API spec's sections 5.1 to 5.3, 9.8, 12.4 and
   14.1; every field, default and rule is written for mod authors in assets/modding/docs/manifest.md, and the resolver's algorithm
   step by step in assets/modding/docs/manifest.md#how-the-resolver-decides.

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
enum { MOD_EXPORTS_MAX = 256, MOD_NET_MAX = 64, MOD_IPC_MAX = 32 };   /* names in "exports", origins in "net", patterns in "ipc" */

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

/* ---- declared settings (spec 11.5; assets/modding/docs/settings.md has every rule for authors, and the launcher keeps the same
   rules: tests/mod_vectors/manifest.json) ---- */

enum ModSettingType {
    MOD_SETTING_TOGGLE, MOD_SETTING_CHOICE, MOD_SETTING_SLIDER, MOD_SETTING_NUMBER, MOD_SETTING_TEXT, MOD_SETTING_KEYBIND,
    MOD_SETTING_COLOR, MOD_SETTING_TYPES
};
enum ModSettingScope { MOD_SCOPE_GLOBAL, MOD_SCOPE_PROFILE, MOD_SCOPE_SAVE };   /* storage.c's three, in its order */
enum {
    MOD_SETTINGS_MAX = 64,          /* settings a mod declares */
    MOD_SETTING_ID = 64,            /* bytes of an id */
    MOD_SETTING_LABEL = 128,        /* bytes of a label, and of each choice's option */
    MOD_SETTING_HELP = 1024,        /* bytes of a help text */
    MOD_SETTING_OPTIONS = 64,       /* a choice's options */
    MOD_SETTING_UNIT = 16,          /* bytes of a slider's or a number's unit */
    MOD_SETTING_TEXT_MAX = 4096,    /* a text's maxLength, at most */
    MOD_SETTING_TEXT_DEFAULT = 256, /* a text's maxLength when it gives none */
    MOD_SETTING_KEY = 32,           /* bytes of a key's or a button's name */
    MOD_SETTING_STEPS = 10000       /* a slider's steps from min to max, at most (the menu moves it a step a press) */
};

typedef struct {
    char *id, *label, *help;      /* help: NULL when none */
    int type;                     /* ModSettingType */
    int scope;                    /* ModSettingScope; "profile" when not given */
    int restart;                  /* takes effect at the next start (the page says so) */
    int secret;                   /* text only: shown as dots, never logged */
    char **options;               /* choice: its options' labels */
    int noptions;
    double min, max, step;        /* slider: min and max given, step 1 when not; number: has_min, has_max, step 0 none */
    int has_min, has_max;
    char *unit;                   /* slider, number: NULL when none */
    int max_length;               /* text: bytes of UTF-8 */
    /* the default: toggle def_bool; choice def_num (an option's index); slider, number def_num; text and color def_text;
       keybind def_key and def_pad (NULL: none) */
    int def_bool;
    double def_num;
    char *def_text, *def_key, *def_pad;
    char *legacy_option;          /* (system mods only) "legacyOption": the longshot_options.ini key whose line was this
                                     setting before it was a mod's, taken once as its first value (host/modapi/settings.c
                                     modrt_settings_migrate); NULL none */
} ModSetting;

/* The names a keybind's key and its pad button may have (the menu's and longshot/ui's Keybind's): 1 when known */
int mod_setting_key_ok(const char *name);
int mod_setting_pad_ok(const char *name);
/* A setting's type by name (-1 when unknown), and the names of a type and of a scope */
int mod_setting_type_of(const char *name);
const char *mod_setting_type_name(int type);
const char *mod_setting_scope_name(int scope);
/* A value for setting s, as a JSON tree (host/mod_json.h): 1 when it is one of its values, else 0 with why. toggle: true or
   false; choice: an option's index; slider: min to max, on a step from min; number: a finite number within its bounds (and
   on a step from min, or from 0, when it has a step); text: a string of at most max_length bytes with no control
   character; keybind: {"key": name or null, "pad": name or null}; color: "#rrggbb" */
struct ModJson;
int mod_setting_value_ok(const ModSetting *s, const struct ModJson *v, char *why, size_t why_cap);
/* The default as JSON text (malloc'd): what get() gives while nothing is stored. NULL when out of memory */
char *mod_setting_default_json(const ModSetting *s);
/* A value as JSON text, as a setting's value is kept (malloc'd; NULL when out of memory): what mod_setting_default_json
   and the settings store write. For text and keybind names the JSON escapes are made here */
char *mod_setting_json_of(const ModSetting *s, const struct ModJson *v);

/* ---- declared save flags (spec 9.6: a mod's own flags, kept with the save slot in its storage.save data; assets/modding/docs/
   storage.md#save-flags; the launcher keeps the same rules: tests/mod_vectors/manifest.json) ---- */
enum { MOD_SAVE_FLAGS_MAX = 256, MOD_SAVE_FLAG_ID = 64 };
enum ModSaveFlagKind { MOD_FLAG_SWITCH, MOD_FLAG_COUNTER };
typedef struct {
    char *id;                     /* 1 to 64 of letters, digits, . _ - */
    int kind;                     /* ModSaveFlagKind */
    int64_t def, min, max;        /* a switch: 0 to 1; a counter: within -2147483648 to 2147483647 (0 to 2147483647 when
                                     not given), the default within them (0 when it is in them, else the nearer end) */
} ModSaveFlag;

typedef struct {
    char *id, *name, *license, *runtime, *entry, *default_language;
    char *content;                /* the content module (spec 6.2: host/modapi/content.c), a path inside the mod; NULL none */
    char *author;                 /* who made it, as the Mods tab shows it: NULL when not given */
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
    char **exports;               /* the entry module's named exports other mods may call (spec 9.8) */
    int nexports;
    char **net;                   /* the origins it may reach ("wss://host[:port]", "https://host[:port]", "*"); each is
                                     also a permission "net:<origin>" ("net:*"), required unless optional (spec 9.4) */
    int nnet;
    char **ipc;                   /* (system mods only, for now) the local endpoints it may connect to: "unix:<path>" and
                                     "pipe:<name>" patterns (host/ipc_endpoint.h; assets/modding/docs/ipc.md); needs the
                                     permission "ipc" */
    int nipc;
    int multiplayer, saves;       /* ModMultiplayer, ModSaves */
    ModSetting *settings;         /* declared settings (section 11.5), in mod.json's order */
    int nsettings;
    ModSaveFlag *save_flags;      /* declared save flags ("saveFlags", spec 9.6), in mod.json's order */
    int nsave_flags;
    int nsites;                   /* (their contents are checked by the hook reader: section 8.3) */
} ModManifest;

enum {
    MOD_MANIFEST_BUILTIN = 1,  /* the engine's own content: a longshot/ id is allowed */
    MOD_MANIFEST_SYSTEM = 2    /* (longshot) a system mod, read from the game folder's system_mods/ by host/modapi/system.c:
                                  a system/ id is allowed (assets/modding/docs/system-mods.md) */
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
