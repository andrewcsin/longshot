/* (longshot) The rule host/code_warm.c reads /proc/self/maps by, apart from the OS calls so that tests/test_code_warm.py
   checks it without the game. Plain C, no host dependency. */
#ifndef HOS_CODE_WARM_H
#define HOS_CODE_WARM_H
#include <stdint.h>
#include <string.h>

static inline int hos_code_warm_hex(const char **p, char end, uint64_t *out) {
    uint64_t v = 0;
    int digits = 0;
    for (; **p && **p != end; (*p)++, digits++) {
        const char c = **p;
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0 || digits >= 16) return 0;
        v = v << 4 | (uint64_t)d;
    }
    if (**p != end || !digits) return 0;
    (*p)++;
    *out = v;
    return 1;
}

/* One line of /proc/self/maps: 1 for an executable mapping of a file ("r-xp" and a path: the game's code, the renderer's,
   the libraries'), its range in *lo, *hi; 0 for anything else (data, anonymous code, [vdso], a line it cannot read) */
static inline int hos_maps_exec_line(const char *line, uint64_t *lo, uint64_t *hi) {
    const char *p = line;
    uint64_t a, b;
    if (!hos_code_warm_hex(&p, '-', &a) || !hos_code_warm_hex(&p, ' ', &b) || b <= a) return 0;
    if (strncmp(p, "r-xp ", 5)) return 0;
    p += 5;
    /* (then the offset, the device, the inode and the path: an inode of 0 is no file) */
    for (int field = 0; field < 3; field++) {
        while (*p && *p != ' ') p++;
        while (*p == ' ') p++;
        if (field == 1 && p[0] == '0' && p[1] == ' ') return 0;
    }
    if (*p != '/') return 0;
    *lo = a, *hi = b;
    return 1;
}

#endif
