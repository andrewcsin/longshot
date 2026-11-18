"""The shared world's ledgers (host/coop_ledger.c, compiled as it is), without a game, a socket or a clock.

tests/coop_ledger_test.c runs up to three ledgers over a fake roster, clock and network (every ledger message is a reliable event):
every codec and its refusals; damage totals merged per player by the highest and summed (two hits at once make both; late, repeated,
reordered and replayed totals change nothing; a total comes only from its own player; the plausibility cap; a hand-over that carries
the totals cannot heal); generations (a kill ends a life, a total of a life not yet known to be next is held until its kill); the
break and kill sets merged by union and by the highest in any order and any number of times, full sets, entries waiting for room;
the newcomer's ask (the lead, then everyone, one SET, unasked / repeated / forged / broken answers, the comparison in turn); made-object
counters (gap, late, repeat, too old, forged, the window, never wraps); and 40 random worlds of games that enter and leave an area,
hit, break and kill over a delayed network, which must agree once it drains.

    python -I -B tests/test_coop_ledger.py [--cc gcc] [--mutation NAME | --mutations]

--mutation breaks one production rule on purpose: the compiled fixture must fail. --mutations does that for every rule below, one
after the other, and fails when the fixture passes any of them.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

# name: (file under host/, text, replacement). The text must occur exactly once.
MUTATIONS = {
    "lower-total-wins": ("coop_ledger.c", "if (total <= d->total[slot]) return 0;", ""),
    "totals-added-not-merged": ("coop_ledger.c", "d->total[slot] = total;", "d->total[slot] += total;"),
    "total-from-anyone": ("coop_ledger.c", "if (m.e[i].session != l->session[from]) return l->stats.refused++, COOP_LEDGER_REFUSED;", "(void)from;"),
    "no-plausibility-cap": ("coop_ledger.c", "if (m->e[i].total > d->cap) return l->stats.refused++, COOP_LEDGER_REFUSED;", "(void)0;"),
    "hit-passes-the-cap": ("coop_ledger.c", "if (t > d->cap) t = d->cap;", ""),
    "ahead-dropped": ("coop_ledger.c", "for (unsigned i = 0; i < m->n; i++) ahead_hold(l, m, i);", ""),
    "ahead-never-merged": ("coop_ledger.c", "if (d && h->total <= d->cap) raise_total(l, d, h->session, h->total);", ""),
    "obsolete-total-taken": ("coop_ledger.c", "if (m->gen < gen) return l->stats.obsolete++, COOP_LEDGER_IGNORED;", ""),
    "kill-keeps-totals": ("coop_ledger.c", "e->id = id, e->value = value, e->pending = 0;\n    if (kind == COOP_LEDGER_KILL) damage_forget(l, a->area, id, gen_part(value)), ahead_release(l, a->area, id, gen_part(value) + 1);",
                          "e->id = id, e->value = value, e->pending = 0;"),
    "raised-kill-keeps-totals": ("coop_ledger.c", "e->value = value;\n        if (kind == COOP_LEDGER_KILL) damage_forget(l, a->area, id, gen_part(value)), ahead_release(l, a->area, id, gen_part(value) + 1);",
                                 "e->value = value;"),
    "kill-generation-lowered": ("coop_ledger.c", "if (gen_part(value) <= gen_part(e->value)) return PUT_SAME;", ""),
    "break-value-any": ("coop_ledger.c", "static int value_ok(int kind, uint32_t v) { return kind == COOP_LEDGER_BREAK ? v == 1 :", "static int value_ok(int kind, uint32_t v) { return kind == COOP_LEDGER_BREAK ? v >= 1 :"),
    "set-entry-without-key": ("coop_ledger.c", "if (!id_ok(id) || !set_value_ok(i < h.breaks ? COOP_LEDGER_BREAK : COOP_LEDGER_KILL, v)) return 0;",
                              "if (!set_value_ok(i < h.breaks ? COOP_LEDGER_BREAK : COOP_LEDGER_KILL, v)) return 0;"),
    "unasked-set-merged": ("coop_ledger.c", "CoopLedgerArea *a = l->ask_state == ASK_ASKING && (l->ask_to >> from & 1) && h.area == l->area ? area_find(l, h.area) : NULL;",
                           "CoopLedgerArea *a = h.area == l->area ? area_find(l, h.area) : NULL;"),
    "set-from-a-member-not-asked": ("coop_ledger.c", " && (l->ask_to >> from & 1) && h.area == l->area ?", " && h.area == l->area ?"),
    "answer-flood": ("coop_ledger.c", "if (!a || (l->answered_ms[from] && now - l->answered_ms[from] < COOP_LEDGER_ANSWER_MS)) return COOP_LEDGER_IGNORED;",
                     "if (!a) return COOP_LEDGER_IGNORED;"),
    "no-empty-answer": ("coop_ledger.c", "const int same = digest_of(a, m.kinds) == m.digest &&", "const int same = 0 && digest_of(a, m.kinds) == m.digest &&"),
    "no-periodic-comparison": ("coop_ledger.c", "} else if (l->ask_state == ASK_DONE && area_members && now - l->sync_ms >= COOP_LEDGER_SYNC_MS) {", "} else if (0) {"),
    "totals-kept-in-another-area": ("coop_ledger.c", "if (l->d[i].used && l->d[i].area != area) memset(&l->d[i], 0, sizeof l->d[i]);", ""),
    "pending-lost-when-full": ("coop_ledger.c", "if (!len || !l->sink.send(l->sink.user, 0, a->area, 1, buf, len)) return;   /* no room: the rest waits for the next tick */",
                               "if (!len) return;\n            l->sink.send(l->sink.user, 0, a->area, 1, buf, len);"),
    "total-sent-every-hit": ("coop_ledger.h", "COOP_LEDGER_FLUSH_MS = 100,", "COOP_LEDGER_FLUSH_MS = 0,"),
    "answer-every-ask": ("coop_ledger.h", "COOP_LEDGER_ANSWER_MS = 1000,", "COOP_LEDGER_ANSWER_MS = 0,"),
    # ---- the SEED (the owner's totals and the life's percentage)
    "seed-pct-below-100-taken": ("coop_ledger.c", "m->pct < COOP_LEDGER_PCT_MIN || ", ""),
    "seed-pct-above-800-taken": ("coop_ledger.c", "m->pct > COOP_LEDGER_PCT_MAX || ", ""),
    "seed-session-twice": ("coop_ledger.c", "        m->n > COOP_LEDGER_DAMAGE_MAX)\n        return 0;\n    for (unsigned i = 0; i < m->n; i++) {\n        if (!m->e[i].session || m->e[i].total > COOP_LEDGER_TOTAL_MAX) return 0;\n        for (unsigned j = 0; j < i; j++)\n            if (m->e[j].session == m->e[i].session) return 0;",
                           "        m->n > COOP_LEDGER_DAMAGE_MAX)\n        return 0;\n    for (unsigned i = 0; i < m->n; i++) {\n        if (!m->e[i].session || m->e[i].total > COOP_LEDGER_TOTAL_MAX) return 0;"),
    "seed-session-zero": ("coop_ledger.c", "        m->n > COOP_LEDGER_DAMAGE_MAX)\n        return 0;\n    for (unsigned i = 0; i < m->n; i++) {\n        if (!m->e[i].session || m->e[i].total > COOP_LEDGER_TOTAL_MAX) return 0;\n        for (unsigned j = 0; j < i; j++)\n            if (m->e[j].session == m->e[i].session) return 0;",
                          "        m->n > COOP_LEDGER_DAMAGE_MAX)\n        return 0;\n    for (unsigned i = 0; i < m->n; i++) {\n        if (m->e[i].total > COOP_LEDGER_TOTAL_MAX) return 0;\n        for (unsigned j = 0; j < i; j++)\n            if (m->e[j].session == m->e[i].session) return 0;"),
    "seed-total-above-the-maximum": ("coop_ledger.c", "        m->n > COOP_LEDGER_DAMAGE_MAX)\n        return 0;\n    for (unsigned i = 0; i < m->n; i++) {\n        if (!m->e[i].session || m->e[i].total > COOP_LEDGER_TOTAL_MAX) return 0;\n        for (unsigned j = 0; j < i; j++)\n            if (m->e[j].session == m->e[i].session) return 0;",
                                     "        m->n > COOP_LEDGER_DAMAGE_MAX)\n        return 0;\n    for (unsigned i = 0; i < m->n; i++) {\n        if (!m->e[i].session) return 0;\n        for (unsigned j = 0; j < i; j++)\n            if (m->e[j].session == m->e[i].session) return 0;"),
    "seed-pct-not-written": ("coop_ledger.c", "put32(&w, m->gen), put16(&w, m->pct), put8(&w, m->n);", "put32(&w, m->gen), put8(&w, m->n);"),
    "seed-with-trailing-bytes": ("coop_ledger.c", "if (r.bad || r.n || !seed_ok(&m)) return 0;", "if (r.bad || !seed_ok(&m)) return 0;"),
    "seed-type-not-known": ("coop_ledger.c", "bytes[1] <= COOP_LEDGER_SEED ? bytes[1] : 0;", "bytes[1] <= COOP_LEDGER_MADE_ASK ? bytes[1] : 0;"),
    "seed-taken-as-a-players-message": ("coop_ledger.c", " || type == COOP_LEDGER_SEED) return l->stats.refused++", ") return l->stats.refused++"),
    "seed-percentage-not-given": ("coop_ledger.c", "    if (pct_out) *pct_out = s.pct;\n", ""),
    "seed-percentage-of-a-refused-message-kept": ("coop_ledger.c", "    if (pct_out) *pct_out = 0;\n", ""),
    "seed-take-wrong-count": ("coop_ledger.c", "    return (int)(l->stats.damage_raised - before);\n}\n\n/* Send this game's own total", "    return (int)(l->stats.damage_raised - before) + 1;\n}\n\n/* Send this game's own total"),
    # ---- a life that ends without a death (RESET)
    "reset-kind-not-accepted": ("coop_ledger.c", " && m->kind != COOP_LEDGER_RESET)", ")"),
    "kill-takes-the-abandoned-flag": ("coop_ledger.c", "return gen & ABANDONED ? 0 : local_put(l, COOP_LEDGER_KILL, id, gen, now); }", "return local_put(l, COOP_LEDGER_KILL, id, gen, now); }"),
    "abandon-not-flagged": ("coop_ledger.c", "local_put(l, COOP_LEDGER_KILL, id, gen | ABANDONED, now);", "local_put(l, COOP_LEDGER_KILL, id, gen, now);"),
    "abandon-of-the-next-generation": ("coop_ledger.c", "int coop_ledger_abandon(CoopLedger *l, CoopObjectId id, uint64_t now) {\n    const uint32_t gen = coop_ledger_gen(l, id);",
                                       "int coop_ledger_abandon(CoopLedger *l, CoopObjectId id, uint64_t now) {\n    const uint32_t gen = coop_ledger_gen(l, id) + 1;"),
    "abandoned-ignored-by-the-generation": ("coop_ledger.c", "return (dead > gone ? dead : gone) + 1;", "return dead + 1;"),
    "abandoned-taken-as-a-kill": ("coop_ledger.c", "reset ? m.e[i].value | ABANDONED : m.e[i].value", "m.e[i].value"),
    "abandoned-sent-as-a-kill": ("coop_ledger.c", "(kind == COOP_LEDGER_BREAK || ((s[i].value & ABANDONED) != 0) == (kind == COOP_LEDGER_RESET))", "(kind == COOP_LEDGER_BREAK || kind == COOP_LEDGER_KILL)"),
    "kill-and-abandon-share-an-entry": ("coop_ledger.c", "(kind == COOP_LEDGER_BREAK || (s[i].value & ABANDONED) == flag)) return", "1) return"),
    "set-refuses-an-abandoned-generation": ("coop_ledger.c", "static int set_value_ok(int kind, uint32_t v) { return kind == COOP_LEDGER_BREAK ? v == 1 : gen_part(v) >= 1 && gen_part(v) <= COOP_LEDGER_GEN_MAX; }",
                                            "static int set_value_ok(int kind, uint32_t v) { return kind == COOP_LEDGER_BREAK ? v == 1 : v >= 1 && v <= COOP_LEDGER_GEN_MAX; }"),
    "set-accepts-a-stray-bit": ("coop_ledger.c", "gen_part(v) >= 1 && gen_part(v) <= COOP_LEDGER_GEN_MAX; }", "gen_part(v) >= 1; }"),
    "abandon-releases-no-held-total": ("coop_ledger.c", "e->value = value;\n        if (kind == COOP_LEDGER_KILL) damage_forget(l, a->area, id, gen_part(value)), ahead_release(l, a->area, id, gen_part(value) + 1);",
                                       "e->value = value;\n        if (kind == COOP_LEDGER_KILL) damage_forget(l, a->area, id, gen_part(value)), ahead_release(l, a->area, id, value + 1);"),
    "new-abandon-releases-no-held-total": ("coop_ledger.c", "e->id = id, e->value = value, e->pending = 0;\n    if (kind == COOP_LEDGER_KILL) damage_forget(l, a->area, id, gen_part(value)), ahead_release(l, a->area, id, gen_part(value) + 1);",
                                           "e->id = id, e->value = value, e->pending = 0;\n    if (kind == COOP_LEDGER_KILL) damage_forget(l, a->area, id, gen_part(value)), ahead_release(l, a->area, id, value + 1);"),
    "set-sink-told-a-kill-for-a-reset": ("coop_ledger.c", "kind == COOP_LEDGER_KILL && (value & ABANDONED) ? COOP_LEDGER_RESET : kind, id, gen_part(value));", "kind, id, gen_part(value));"),
    "made-by-anyone": ("coop_ledger.c", "|| !id.session || id.session != l->session[from] ||", "|| !id.session ||"),
    "gap-not-reported": ("coop_ledger.c", "if (d == 1) {", "if (d >= 1) {"),
    "made-counter-wraps": ("coop_ledger.c", "if (!m || !id || !m->session || m->last >= COOP_MADE_MAX) return 0;", "if (!m || !id || !m->session) return 0;"),
    "lost-counted-below-the-window": ("coop_ledger.c", "if (i + d >= 64 && i <= m->high && !(m->bits >> i & 1)", "if (i + d >= 64 && !(m->bits >> i & 1)"),
}


def compile_fixture(cc, root, folder, mutation=None):
    host = root / "host"
    sources = [host / "coop_ledger.c", host / "coop_owner.c"]
    includes = ["-I" + str(host)]
    if mutation:
        name, old, new = MUTATIONS[mutation]
        text = (host / name).read_text(encoding="utf-8")
        if text.count(old) != 1:
            raise SystemExit("mutation anchor missing or ambiguous: " + mutation)
        for f in ("coop_ledger.h", "coop_ledger.c"):
            shutil.copy(host / f, folder / f)
        (folder / name).write_text(text.replace(old, new, 1), encoding="utf-8")
        includes = ["-I" + str(folder), "-I" + str(host)]   # (a mutated header comes first; the ledger beside it takes that one)
        sources = [folder / "coop_ledger.c", host / "coop_owner.c"]
    exe = folder / "coop_ledger_test.exe"
    base = [cc, "-std=c11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra"] + ([] if mutation else ["-Werror"]) + includes + [
        str(root / "tests" / "coop_ledger_test.c")] + [str(s) for s in sources] + ["-lm", "-o", str(exe)]
    tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" and not mutation else [[]]
    for i, extra in enumerate(tries):
        r = subprocess.run(base[:1] + extra + base[1:], capture_output=True, text=True, timeout=300)
        if r.returncode == 0:
            return exe, " ".join(extra)
        if i + 1 == len(tries):
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture does not compile" + (" (mutation %s)" % mutation if mutation else ""))
    raise AssertionError


def run_fixture(exe, timeout=600):
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=timeout)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="deliberately break one production rule; the compiled fixture must fail")
    p.add_argument("--mutations", action="store_true", help="every mutation in turn; every one must fail the fixture")
    a = p.parse_args()
    root = a.source_root.resolve()
    with tempfile.TemporaryDirectory(prefix="longshot-coop-ledger-") as temp:
        temp = Path(temp)
        if a.mutations:
            alive = []
            for name in sorted(MUTATIONS):
                folder = temp / name
                folder.mkdir()
                exe, _ = compile_fixture(a.cc, root, folder, name)
                r = run_fixture(exe)
                print("mutation %-30s %s" % (name, "killed" if r.returncode else "SURVIVED"))
                if not r.returncode:
                    alive.append(name)
            if alive:
                print("FAIL: the fixture passed with these rules broken: " + ", ".join(alive))
                return 1
            print("PASS: the fixture fails with each of %d rules broken" % len(MUTATIONS))
            return 0
        exe, flags = compile_fixture(a.cc, root, temp, a.mutation)
        print("compiled" + (" with " + flags if flags else ""))
        r = run_fixture(exe)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            print("FAIL: tests/coop_ledger_test.c exited %d%s" % (r.returncode, " (mutation %s: expected)" % a.mutation if a.mutation else ""))
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
