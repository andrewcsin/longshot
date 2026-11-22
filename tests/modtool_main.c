/* `longshot mod` without the game: host/modtool/ (hos_modtool_main) with a version of the test's, for
   tests/test_modtool_shim.py and tests/test_modtool_cli.py (tests/modtool_build.py builds it). */
#include <stdio.h>

int hos_modtool_main(int argc, char **argv);
const char *hos_version(void) { return "0.0-test"; }
/* (host/mod_archive.c's log, which the shim's calls never reach) */
void hos_log(const char *fmt, ...) { (void)fmt; }
void hos_log_at(int level, const char *fmt, ...) { (void)level, (void)fmt; }

int main(int argc, char **argv) {
    const int code = hos_modtool_main(argc, argv);
    if (code < 0) fprintf(stderr, "modtool_test: not a command of longshot mod's (the game would start)\n");
    return code < 0 ? 99 : code;
}
