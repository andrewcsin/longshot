/* host/options_read.h over an options file of the test's choosing: no game, window or Windows. tests/test_options_file.py builds
   it and runs it over options files it writes.

       options_file_test <options file> text <key>
       options_file_test <options file> int <key> <otherwise>
       options_file_test <options file> each <line buffer size>   (every key and value, as "key|value" lines) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *options_path;
static const char *hos_options_file(void) { return options_path; }   /* (host/options_path.c) */
#include "options_read.h"

static void print_pair(const char *key, const char *value, void *context) {
    (void)context;
    printf("%s|%s\n", key, value);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    options_path = argv[1];
    const char *command = argv[2];
    if (!strcmp(command, "text") && argc == 4) {
        char text[HOS_OPTIONS_LINE];
        if (!hos_options_text(argv[3], text, sizeof text)) return puts("not found"), 0;
        printf("found: %s\n", text);
    } else if (!strcmp(command, "int") && argc == 5) {
        printf("%d\n", hos_options_int(argv[3], atoi(argv[4])));
    } else if (!strcmp(command, "each") && argc == 4) {
        char line[1024];
        const size_t size = (size_t)atoi(argv[3]);
        if (size > sizeof line) return 2;
        if (!hos_options_each(line, size, print_pair, NULL)) return puts("no file"), 0;
    } else {
        return 2;
    }
    return 0;
}
