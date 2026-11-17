"""Compile the real game-free duel observer and match driver (host/coop_pvp.c) with the production duel engine and drive two
receivers against each other on synthetic poses: swings, contact, shield, invulnerability, grace, rounds, interruptions,
adoption of the other game's match. No game, GPU, coordinates or real save.

--mutations runs deliberately broken disposable copies, each of which must fail a behavioral assertion.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
MUTATIONS = {
    "shield": ("coop_pvp.c", "out->shielded = l->guard == 1 && l->geo.shield_err_deg <= l->tune.shield_deg;", "out->shielded = 0;"),
    "shield-front": ("coop_pvp.c", "out->shielded = l->guard == 1 && l->geo.shield_err_deg <= l->tune.shield_deg;", "out->shielded = l->guard == 1;"),
    "range": ("coop_pvp.c", "if (!l->geo.in_reach) { l->why = \"range\"; return 1; }", "if (0) { l->why = \"range\"; return 1; }"),
    "facing": ("coop_pvp.c", "if (!l->geo.in_cone) { l->why = \"facing\"; return 1; }", "if (0) { l->why = \"facing\"; return 1; }"),
    "height": ("coop_pvp.c", "if (!l->geo.in_height) { l->why = \"height\"; return 1; }", "if (0) { l->why = \"height\"; return 1; }"),
    "kit": ("coop_pvp.c", "if (peer->sword != l->kit_sword || !(peer->hands & COOP_HAND_SWORD)) { l->why = \"kit\"; return 1; }",
            "if (0) { l->why = \"kit\"; return 1; }"),
    "native-unknown": ("coop_pvp.c", "l->guard < 0 || l->invulnerable < 0 ||", "l->invulnerable < 0 ||"),
    "invulnerable": ("coop_pvp.c", "out->invulnerable = l->invulnerable == 1;", "out->invulnerable = 0;"),
    "once-per-swing": ("coop_pvp.c", "if (st.in_window && !p->swing.resolved && (d->state == COOP_DUEL_ACTIVE || settling) && d->hp[self]) {",
                       "if (st.in_window && (d->state == COOP_DUEL_ACTIVE || settling) && d->hp[self]) {"),
    "window": ("coop_pvp.c", "out.in_window = frame >= t->window_lo && frame <= t->window_hi;", "out.in_window = frame >= t->window_lo;"),
    "new-swing": ("coop_pvp.c", "|| frame + 1.0f < s->frame) {", "|| 0) {"),
    "status": ("coop_pvp.c", "d->state == COOP_DUEL_FINISHED) && d->sequence != p->sent_sequence) {", "d->state == COOP_DUEL_FINISHED) && 0) {"),
    "cancel": ("coop_pvp.c", "if (d->state == COOP_DUEL_INTERRUPTED && !p->cancel_sent) cancel_message(p);", "(void)cancel_message;"),
    "stale-pose": ("coop_pvp.c", "if (!f->peer_valid || c->self > 1) return;", "if (c->self > 1) return;"),
    "adopt-digest": ("coop_pvp.c", "memcmp(t.digest, m->digest, 32)) return COOP_DUEL_STALE;", "0) return COOP_DUEL_STALE;"),
    "adopt-serial": ("coop_pvp.c", "const int opens = m->kind == COOP_DUEL_READY && idle && (m->duel >> 32) > p->serial;", "const int opens = m->kind == COOP_DUEL_READY && idle;"),
    "adopt-running": ("coop_pvp.c", "const int idle = !p->has || p->duel.state == COOP_DUEL_PREVIEW || p->duel.state == COOP_DUEL_ROUND_END || terminal(p);",
                      "const int idle = 1;"),
    "stranger": ("coop_pvp.c", "from != bound->member[peer] || session != bound->session[peer] || m->session != session)",
                 "((void)bound, (void)peer, 0))"),
    "tune-range": ("coop_pvp.c", "v < lo || v > hi", "((void)hi, v < lo)"),
    "drop-unparsed": ("coop_pvp.c", "dropped(p, c, p->in[i].from, NULL, 0, \"is not a duel control message\", now);", "(void)dropped;"),
    "drop-ignored": ("coop_pvp.c", "dropped(p, c, p->in[i].from, &m, why, wait ? \"was dropped after 10 s\" : \"was ignored\", now);", "(void)why;"),
    "drop-held": ("coop_pvp.c", "if (first) dropped(p, c, p->in[i].from, &m, why, \"is held for up to 10 s\", now);", "(void)first;"),
    "drop-limit": ("coop_pvp.c", "if (p->drop_any && now - p->drop_ms < DROP_LOG_MS) { p->drop_more++; return; }", "if (0) { p->drop_more++; return; }"),
    "drop-count": ("coop_pvp.c", "if (p->drop_more) snprintf(more, sizeof more, \" (+%u more)\", p->drop_more);", "(void)more;"),
    "ready-hold": ("coop_pvp.c", "if (m->kind == COOP_DUEL_READY && c->capabilities != COOP_DUEL_CAP_REQUIRED) return COOP_DUEL_CAPABILITY;", "(void)0;"),
    "ready-hold-wait": ("coop_pvp.c", "(why == COOP_DUEL_CAPABILITY && c->capabilities != COOP_DUEL_CAP_REQUIRED));", "0);"),
    "finished-stays": ("coop_pvp.c", "if (p->duel.state != COOP_DUEL_FINISHED) coop_duel_update(&p->duel, c, f->now_ms);   /* a result is not re-proven */",
                       "coop_duel_update(&p->duel, c, f->now_ms);"),
    "overlap": ("coop_pvp.c", "g->in_cone = g->facing_err_deg <= t->cone_deg || g->dist < t->overlap;", "g->in_cone = g->facing_err_deg <= t->cone_deg;"),
    "rejoin-terms": ("coop_pvp.c", "const CoopDuelTerms *bound = p->has && !opens ? &p->duel.terms : &p->base;", "const CoopDuelTerms *bound = p->has ? &p->duel.terms : &p->base;"),
    "settle-swing": ("coop_pvp.c", "(d->state == COOP_DUEL_ACTIVE || settling) && d->hp[self]) {", "d->state == COOP_DUEL_ACTIVE && d->hp[self]) {"),
    "settle-observed": ("coop_pvp.c", ".observed_ms = settling ? p->swing.started_ms : f->now_ms,", ".observed_ms = f->now_ms,"),
    "settle-start": ("coop_pvp.c", "p->swing.started_ms = f->now_ms;\n", "\n"),
    "overlap-wide": ("coop_pvp.c", "g->in_cone = g->facing_err_deg <= t->cone_deg || g->dist < t->overlap;",
                     "g->in_cone = g->facing_err_deg <= t->cone_deg || g->dist < t->reach[adult != 0];"),
    "overlap-default": ("coop_pvp.c", ".overlap = 0.3f,", ".overlap = 0.0f,"),
    "overlap-parse": ("coop_pvp.c", "n.overlap = v; }", "(void)v; }"),
    "overlap-range": ("coop_pvp.c", "if (!number(eq, 0.0f, 1.0f, &v)) return 0; n.overlap = v;", "if (!number(eq, 0.0f, 100.0f, &v)) return 0; n.overlap = v;"),
}


def run(cc, temp, mutation=None):
    paths = []
    for name in ["coop_pvp.c", "coop_duel.c", "coop_arena.c"]:
        text = (ROOT / "host" / name).read_text(encoding="utf-8")
        if mutation and name == MUTATIONS[mutation][0]:
            _, old, new = MUTATIONS[mutation]
            assert text.count(old) == 1, (mutation, "mutation anchor changed")
            text = text.replace(old, new)
        path = temp / name
        path.write_text(text, encoding="utf-8")
        paths.append(str(path))
    executable = temp / ("pvp.exe" if os.name == "nt" else "pvp")
    mono = ROOT / "third_party/monocypher"
    command = [cc, "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-D_CRT_SECURE_NO_WARNINGS", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
               "-I" + str(ROOT / "host"), "-I" + str(mono)]
    if os.name != "nt":
        command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie"]
    command += paths + [str(ROOT / "host/coop_state.c"), str(ROOT / "host/coop_proto.c"), str(temp / "mono.o"),
                        str(ROOT / "tests/coop_pvp_test.c"), "-o", str(executable)]
    if os.name != "nt":
        command += ["-lm"]
    print("COMMAND:", " ".join(command), flush=True)
    subprocess.run(command, check=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_COOP")}
    result = subprocess.run([str(executable)], env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(result.stdout, end="", flush=True)
    if mutation:
        assert result.returncode != 0 and "FAIL line" in result.stdout, (mutation, result.returncode, result.stdout)
        print("PASS: deliberately broken", mutation, "caught behaviorally", flush=True)
    else:
        assert result.returncode == 0, result.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    parser.add_argument("--mutations", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="longshot-pvp-") as name:
        temp = Path(name)
        subprocess.run([args.cc, "-std=c99", "-O1", "-c", str(ROOT / "third_party/monocypher/monocypher.c"),
                        "-o", str(temp / "mono.o")], check=True)
        run(args.cc, temp)
        if args.mutations:
            for mutation in MUTATIONS:
                run(args.cc, temp, mutation)


if __name__ == "__main__":
    main()
