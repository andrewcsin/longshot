"""The script runtime's functions host/mods.c calls (host/modapi/modrt.h), as a game in which no folder or package is a
manifest mod: for the checks that build host/mods.c without host/modapi/ (tests/test_mods_list.py,
tests/test_mods_size_table.py, tests/test_mods_sizes.py). Not a test itself.

MODRT_STUBS is C: put it in a file of its own and link it, or put it ahead of a cut of mods.c (it declares what it defines)."""

MODRT_STUBS = r'''#include <stddef.h>
/* (host/modapi/modrt.h's functions host/mods.c calls, for a build without the script runtime: tests/modrt_stub.py. Nothing
   is a manifest mod: modrt_found finds none, so the loader is never asked anything else) */
const char *modrt_found(const char *path, const char *rel, int package) { (void)path; (void)rel; (void)package; return NULL; }
int modrt_broken(const char *id) { (void)id; return 0; }
void modrt_listed(const char *id, int enabled, const char *version_json, const char *granted_json) {
    (void)id; (void)enabled; (void)version_json; (void)granted_json;
}
void modrt_resolve(const char *cache_dir) { (void)cache_dir; }
int modrt_loads(const char *id) { (void)id; return 0; }
void modrt_start(void) {}
void modrt_tab(const char *id, char *detail, size_t detail_cap, char *note, size_t note_cap) {
    (void)id;
    if (detail_cap) detail[0] = 0;
    if (note_cap) note[0] = 0;
}
'''
