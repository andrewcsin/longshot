"""The doc's account of how a game asks for a room the relay lost (docs/coop.md, "A relay that restarts") says what host/coop.c does.

host/coop.c: after the relay answers `no such room` to a room it lost, the first asks come after 1, 2 and 4 times BACKOFF_FIRST_MS
(NO_ROOM_QUICK of them); the one after the fourth is NO_ROOM_WAIT_MS later, and every later one BACKOFF_MAX_MS apart, because the
connect backoff (doubled at each ask up to BACKOFF_MAX_MS) is longer than NO_ROOM_WAIT_MS by then: `next_tx` is only moved out to
NO_ROOM_WAIT_MS when it is nearer. A two-game run (a relay restarted, the room's joiner asked 15 times in 120 s) saw them 1, 2, 4, 10,
15, 15 ... s apart; the doc said "then every 10 s".

    python -I -B tests/test_coop_rejoin_asks_doc.py
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
FAILS = []


def check(cond, what):
    if not cond:
        FAILS.append(what)
        print("FAIL: " + what)


def constant(text, name):
    m = re.search(r"\b%s\s*=\s*(\d+)" % name, text)
    return int(m.group(1)) if m else None


def main():
    coop = (ROOT / "host" / "coop.c").read_text()
    first, wait, top, quick = (constant(coop, n) for n in ("BACKOFF_FIRST_MS", "NO_ROOM_WAIT_MS", "BACKOFF_MAX_MS", "NO_ROOM_QUICK"))
    check(None not in (first, wait, top, quick), "the constants are in host/coop.c")
    if FAILS:
        return 1
    check(quick == 3, "three quick asks (1, 2 and 4 times the first backoff): %s" % quick)
    check(first == 1000 and wait == 10000 and top == 15000, "1 s, 10 s, 15 s: %s %s %s" % (first, wait, top))
    docs = (ROOT / "docs" / "coop.md").read_text()
    i = docs.index("### A relay that restarts")
    section = docs[i:docs.index("\n### ", i + 5)]
    flat = " ".join(section.split())
    quick_words = "ask again after %d, %d and %d s" % (first // 1000, 2 * first // 1000, 4 * first // 1000)
    check(quick_words in flat, "the doc names the quick asks (%r)" % quick_words)
    check("every 10 s" not in flat, "the doc no longer says the asks come every 10 s")
    later = "the next one %d s after the fourth, then every %d s" % (wait // 1000, top // 1000)
    check(later in flat, "the doc says the fifth ask comes %d s after the fourth and the rest every %d s (%r)" % (wait // 1000, top // 1000, later))
    if FAILS:
        return 1
    print("PASS: the doc's ask schedule is the code's (1, 2 and 4 s, then 10 s, then every 15 s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
