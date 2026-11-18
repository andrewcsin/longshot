// The log's lines about the co-op room, one rule for the reports that leave this PC. Those lines name the player (the nickname, the
// room's other members and their keys), the room (its first characters) and, when this game hosts, this PC's LAN addresses; a
// crash report is posted by the crash bot on a public issue and a bug report is attached to one by hand, so neither holds a line of
// them: the crash window's report and its text (host/hos_crash_dialog.c) and the Insert menu's Bug report (gpu/vk/vk_bug_report.cpp)
// ask each line of the log here before they redact, mask or read it, count the ones left out and write longshot_coop_note in
// their place, once. The game's own saved log keeps every line: it is the player's file, and the one a co-op problem is read from.
#ifndef LONGSHOT_COOP_LINES_H
#define LONGSHOT_COOP_LINES_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* (host/coop.c writes "coop: ...", and "coop[<tag>]: ..." for the tests' several sessions in one process; every other file of the
   co-op code that logs does it with "coop: " too: docs/coop.md, "The log") */
static inline int longshot_coop_at(const char *s, size_t n) {
    return n >= 5 && !memcmp(s, "coop", 4) && (s[4] == ':' || s[4] == '[');
}
/* Whether a line of the log (n bytes, not NUL-terminated: a log can hold NUL bytes) is a co-op line: "coop:" or "coop[" at its
   start, or after a "] " (the log's "[hos <thread>] " and its level tags: "[hos host] [warn] coop: ..."; a thread's name that
   holds a "]" cannot hide one). A word that merely holds it ("scoop:", "vk: cooperative matrix", "a line with coop: in it") is
   not one */
static inline int longshot_coop_line(const char *line, size_t n) {
    for (size_t i = 0; i < n; i++)
        if ((i == 0 || (i >= 2 && line[i - 2] == ']' && line[i - 1] == ' ')) && longshot_coop_at(line + i, n - i)) return 1;
    return 0;
}
/* The one line a report keeps of them, so that a reader still sees co-op was on (it is itself a co-op line: a report built from
   a report's log counts nothing twice). left_out: how many lines it stands for. The length written, as snprintf's */
static inline int longshot_coop_note(char *out, size_t cap, unsigned left_out) {
    return snprintf(out, cap, "coop: on; %u log %s left out of this report (player names, room codes and addresses)", left_out,
                    left_out == 1 ? "line" : "lines");
}

#endif
