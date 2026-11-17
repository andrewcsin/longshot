"""The native duel adapter (host/oot_coop_pvp.c) on a fake guest memory and the production duel engine/observer, without the game.

The fixture (tests/oot_coop_pvp_test.c) includes the production file from its first constant to its end, so the adapter's real code
runs: switch off and unsupported build do nothing, the native readings (guard-front bit, invulnerability counts, held sword) from
made-up memory, every refusal before Link moves, Ready placing Link at his spawn and waiting for him, the duel against a simulated
peer game over a lossless wire, a native shield block, interruptions, a cancel, retried sends. The adapter has no guest store, so a
native write would not link.

--mutations runs deliberately broken disposable copies, each of which must fail a behavioral assertion (a compile error is not a catch).
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
MARKER = '#define PVP_BUILD "'
WARP_STRUCT = """typedef struct {
    char map[80];
    float pos[3];
    int event, loading, child, safe, travelling;
} OotCoopWarpLocal;"""
MUTATIONS = {
    "guard-bit": ("(recomp_load8(c, player + PLAYER_GUARD_BYTE) >> 4) & 1", "(recomp_load8(c, player + PLAYER_GUARD_BYTE) >> 3) & 1"),
    "guard-unknown": ("return guard_trace(8, equipment, can, item, parts, player), -1;", "return guard_trace(8, equipment, can, item, parts, player), 0;"),
    "invulnerable-b": ("|| (int32_t)rd32(c, life + LIFE_INVULNERABLE_B) > 0;", ";"),
    "invulnerable-sign": ("return (int32_t)rd32(c, life + LIFE_INVULNERABLE_A) > 0 ||", "return rd32(c, life + LIFE_INVULNERABLE_A) > 0 ||"),
    "life-is-player": ("if (!rd_ok(life, LIFE_INVULNERABLE_A + 4) || !hos_oot_is_player(c, life)) return -1;",
                       "if (!rd_ok(life, LIFE_INVULNERABLE_A + 4)) return -1;"),
    "sword-generation": ("rd32(c, holder + 0x48) != generation) return 0;", "0) return 0;"),
    "placement": ("if (!at_spawn && !hos_oot_coop_warp_place(c, components, spawn)) {", "if (0) {"),
    "settle": ("if (D.settled_at && now - D.settled_at >= SETTLE_MS) D.placed = 1, go_ready = 1;", "if (D.settled_at) D.placed = 1, go_ready = 1;"),
    "ready-running": ("if (state == COOP_DUEL_COUNTDOWN || state == COOP_DUEL_ACTIVE || state == COOP_DUEL_SETTLING || waiting)", "if ((void)state, (void)waiting, 0)"),
    "power-owner": ("&& (owner == n.link_id || owner == n.sword_id);", ";"),
    "power-known": ("else if (!power) hos_log(\"coop: duel: Ready refused: swing your sword once", "else if (0) hos_log(\"coop: duel: Ready refused: swing your sword once"),
    "native-unknown": ("else if (n.guard < 0 || n.invulnerable < 0) hos_log(", "else if (0) hos_log("),
    "unsafe-link": ("if (!l->safe) return \"Link's controller is not reachable, or flight is on\";", "if (0) return \"Link's controller is not reachable, or flight is on\";"),
    "placement-event": ("if (l->event) return \"an event is playing\";", "if (0) return \"an event is playing\";"),
    "placement-loading": ("if (l->loading) return \"a map is loading\";", "if (0) return \"a map is loading\";"),
    "placement-refusal": ("else if (unplaceable(read, local_ok, &local)) hos_log(", "else if (0) hos_log("),
    "owners-idle": ("if (D.terms_ok && (!D.owner_at || now - D.owner_at >= SLOW_MS)) D.owner_at = now, owners_read(c, actor);", "(void)owners_read;"),
    "owners-cadence": ("if (D.terms_ok && (!D.owner_at || now - D.owner_at >= SLOW_MS)) D.owner_at = now, owners_read(c, actor);",
                       "if (D.terms_ok) D.owner_at = now, owners_read(c, actor);"),
    "owners-terms": ("if (D.terms_ok && (!D.owner_at || now - D.owner_at >= SLOW_MS)) D.owner_at = now, owners_read(c, actor);",
                     "if ((!D.owner_at || now - D.owner_at >= SLOW_MS)) D.owner_at = now, owners_read(c, actor);"),
    "owners-actor": ("if (strcmp(file, \"Player_Adult\") && strcmp(file, \"Player_Child\")) return;\n    hos_oot_hits_pvp_owner(", "hos_oot_hits_pvp_owner("),
    "arm-lost": ("        arm_lost(read);", "        (void)arm_lost;"),
    "arm-map": ("if (D.arm) hos_log(\"coop: duel: Ready refused: the map changed while Link was being placed\");", "(void)0;"),
    "unsupported-ready": ("if (__atomic_exchange_n(&D.want_ready, 0, __ATOMIC_ACQ_REL)) hos_log(\"coop: duel: Ready refused: this game build cannot run the native duel\");", "(void)0;"),
    "control-drop": ("if (say) hos_log(\"coop: duel: a control message from member %d was dropped before it was read", "if (0) hos_log(\"coop: duel: a control message from member %d was dropped before it was read"),
    "control-drop-limit": ("const int say = !queued && (!D.drop_at || now - D.drop_at >= 1000);", "const int say = !queued;"),
    "refusal-facts": ("            context_facts(&ctx, facts, sizeof facts);", "            facts[0] = 0;"),
    "arena-bound": ("if (D.placed && arena_known && read && coop_arena_contains(arena, n.pos)) ctx.capabilities |= COOP_DUEL_CAP_SPAWN;",
                    "if (D.placed && arena_known && read) ctx.capabilities |= COOP_DUEL_CAP_SPAWN;"),
    "map-change-unplace": ("        D.placed = 0, D.arm = 0;\n    }\n    uint32_t units = 0, owner = 0;", "        D.arm = 0;\n    }\n    uint32_t units = 0, owner = 0;"),
    "arena-map-ready": ("else if (strcmp(map, D.terms.arena.map))   /* the descriptor is for one map", "else if (0)   /* the descriptor is for one map"),
    "contact-cap": ("if (contact) ctx.capabilities |= COOP_DUEL_CAP_CONTACT;", "(void)contact; ctx.capabilities |= COOP_DUEL_CAP_CONTACT;"),
    "contact-hold": ("const int contact = peer_ok || (D.contact_at && now - D.contact_at < CONTACT_HOLD_MS);", "const int contact = peer_ok;"),
    "contact-hold-forever": ("(D.contact_at && now - D.contact_at < CONTACT_HOLD_MS);", "(D.contact_at != 0);"),
    "contact-say": ("if (!D.contact_lost_logged || now - D.contact_say_at >= 1000) {", "if (0) {"),
    "contact-say-rate": ("if (!D.contact_lost_logged || now - D.contact_say_at >= 1000) {", "if (1) {"),
    "contact-recovered": ("if (D.contact_lost_logged) hos_log(\"coop: duel: the other player's body is readable again", "if (0) hos_log(\"coop: duel: the other player's body is readable again"),
    "contact-age": ("else if (age > D.tune.fresh_ms) {", "else if (0) {"),
    "contact-quiet-idle": ("if ((D.pvp.has && D.pvp.duel.state >= COOP_DUEL_PREVIEW && D.pvp.duel.state <= COOP_DUEL_SETTLING) || D.arm) {", "if (1) {"),
    "interrupt-facts": ("if (interrupted) {   /* the engine's reason is one sentence", "if (0) {   /* the engine's reason is one sentence"),
    "interrupt-once": ("D.pvp.duel.terms.id != D.interrupt_id;", "1;"),
    "members-hold": ("else if (D.members && (D.members_epoch != D.offer.rules.epoch || now - D.members_at >= SLOW_HOLD_MS)) D.members = 0;", "else D.members = 0;"),
    "members-hold-forever": ("|| now - D.members_at >= SLOW_HOLD_MS)) D.members = 0;", "|| 0)) D.members = 0;"),
    "members-epoch": ("(D.members_epoch != D.offer.rules.epoch || now - D.members_at >= SLOW_HOLD_MS)", "(now - D.members_at >= SLOW_HOLD_MS)"),
    "terms-hold": ("if (D.terms_ok && now - D.terms_at >= SLOW_HOLD_MS) D.terms_ok = 0;", "D.terms_ok = 0;"),
    "terms-hold-forever": ("if (D.terms_ok && now - D.terms_at >= SLOW_HOLD_MS) D.terms_ok = 0;", "if (D.terms_ok && 0) D.terms_ok = 0;"),
    "held-say-rate": ("if (D.held_logged[which] && now - D.held_say_at[which] < 1000) return;", "(void)0;"),
    "held-recovered": ("if (D.held_logged[which]) hos_log(\"coop: duel: the room's %s can be read again", "if (0) hos_log(\"coop: duel: the room's %s can be read again"),
    "held-quiet-idle": ("|| D.arm || __atomic_load_n(&D.want_ready, __ATOMIC_ACQUIRE))) return;", "|| D.arm || 1)) return;"),
    "held-quiet-arm": ("|| D.arm || __atomic_load_n(&D.want_ready, __ATOMIC_ACQUIRE))) return;", "|| __atomic_load_n(&D.want_ready, __ATOMIC_ACQUIRE))) return;"),
    "held-quiet-ended": ("&& D.pvp.duel.state <= COOP_DUEL_SETTLING) || D.arm || __atomic_load_n", ") || D.arm || __atomic_load_n"),
    "held-reason": ("snprintf(D.terms_text, sizeof D.terms_text, \"%s\", terms_why ? terms_why : \"no reason given\");", "snprintf(D.terms_text, sizeof D.terms_text, \"%s\", \"no reason given\");"),
    "off-gate": ("if (!hos_oot_coop_pvp_enabled()) return;\n    if (!TryAcquireSRWLockExclusive(&D.update)) return;", "if (!TryAcquireSRWLockExclusive(&D.update)) return;"),
    "build-gate": ("D.known = !strcmp(hos_main_build_id, PVP_BUILD);", "D.known = 1;"),
    "cancel": ("coop_pvp_cancel(&D.pvp, &ctx, now);", "(void)ctx;"),
    "retry": ("if (D.retry_n) retry_sends(now);", "(void)retry_sends;"),
    "queue-trace-gate": ("if (D.trace && D.view.state == COOP_JOINED &&", "if (D.view.state == COOP_JOINED &&"),
    "queue-trace-room": ("D.trace && D.view.state == COOP_JOINED && D.queue_samples", "D.trace && D.queue_samples"),
    "queue-trace-cap": ("D.queue_samples < QUEUE_TRACE_SAMPLES && now - D.queue_at", "now - D.queue_at"),
    "queue-trace-rate": ("D.queue_samples < QUEUE_TRACE_SAMPLES && now - D.queue_at >= QUEUE_TRACE_MS", "D.queue_samples < QUEUE_TRACE_SAMPLES"),
    "consent-presence": ("if (!coop_profile_active() || !D.offer.presence_accepted) return;", "if (!coop_profile_active()) return;"),
    "consent-temporary": ("if (!coop_profile_active() || !D.offer.presence_accepted) return;", "if (!D.offer.presence_accepted) return;"),
    "consent-record": ('snprintf(D.consent_stamp, sizeof D.consent_stamp, "%s", stamp);', "(void)0;"),
    "consent-accept": ("if (!hos_oot_coop_kit_accept(stamp, D.offer.token)) return;", "(void)hos_oot_coop_kit_accept(stamp, D.offer.token);"),
    "playing-hold": ("const int playing = flag || (D.play_at && now - D.play_at < PLAYING_HOLD_MS);", "const int playing = flag;"),
    "playing-hold-forever": ("(D.play_at && now - D.play_at < PLAYING_HOLD_MS);", "(D.play_at != 0);"),
    "playing-hold-all": ("ctx.playing = playing && local_ok && !local.event && !local.loading;",
                         "ctx.playing = (playing && local_ok && !local.event && !local.loading) || (D.play_at && now - D.play_at < PLAYING_HOLD_MS);"),
    "playing-event": ("ctx.playing = playing && local_ok && !local.event && !local.loading;", "ctx.playing = playing && local_ok && !local.loading;"),
    "playing-loading": ("ctx.playing = playing && local_ok && !local.event && !local.loading;", "ctx.playing = playing && local_ok && !local.event;"),
    "playing-say": ("if (duel_live() && (!D.play_lost_logged || now - D.play_say_at >= 1000)) {", "if (0) {"),
    "playing-say-rate": ("if (duel_live() && (!D.play_lost_logged || now - D.play_say_at >= 1000)) {", "if (duel_live()) {"),
    "playing-say-idle": ("if (duel_live() && (!D.play_lost_logged || now - D.play_say_at >= 1000)) {", "if ((!D.play_lost_logged || now - D.play_say_at >= 1000)) {"),
    "playing-recovered": ("if (D.play_lost_logged) hos_log(\"coop: duel: the game's play flag is on again", "if (0) hos_log(\"coop: duel: the game's play flag is on again"),
    "playing-reset": ("D.play_at = now, D.play_lost_at = 0, D.play_lost_logged = 0;", "D.play_at = now;"),
}


def run(cc, temp, mutation=None):
    text = (ROOT / "host/oot_coop_pvp.c").read_text(encoding="utf-8")
    assert text.count(MARKER) == 1, "the production marker moved"
    assert "recomp_store" not in text, "the adapter must not write guest memory"
    warp = (ROOT / "host/oot_coop_warp.h").read_text(encoding="utf-8")
    assert WARP_STRUCT in warp, "oot_coop_warp.h's local struct changed: update the fixture's copy"
    body = text[text.index(MARKER):]
    if mutation:
        old, new = MUTATIONS[mutation]
        assert body.count(old) == 1, (mutation, "mutation anchor changed")
        body = body.replace(old, new)
    path = temp / "oot_coop_pvp_body.c"
    path.write_text(body, encoding="utf-8")
    exe = temp / "oot_coop_pvp_test.exe"
    host = ROOT / "host"
    command = [cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-D_POSIX_C_SOURCE=200809L", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
               "-Wno-unused-function", "-I" + str(host), '-DOOT_COOP_PVP_BODY="%s"' % path.as_posix(), str(ROOT / "tests/oot_coop_pvp_test.c"),
               str(host / "coop_pvp.c"), str(host / "coop_duel.c"), str(host / "coop_arena.c"), str(host / "coop_state.c"), str(host / "coop_proto.c"),
               str(ROOT / "third_party/monocypher/monocypher.c"), "-lm", "-o", str(exe)]
    if os.name != "nt":
        command[1:1] = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer"]
    print("COMMAND:", " ".join(command), flush=True)
    subprocess.run(command, check=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_COOP")}
    outputs = []
    for mode in ("off", "on"):
        result = subprocess.run([str(exe), mode], env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        print(result.stdout, end="", flush=True)
        outputs.append(result)
    failed = any(r.returncode for r in outputs)
    if mutation:
        assert failed and any("FAIL line" in r.stdout for r in outputs), (mutation, [r.returncode for r in outputs])
        print("PASS: deliberately broken", mutation, "caught behaviorally", flush=True)
    else:
        assert not failed, [r.returncode for r in outputs]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    parser.add_argument("--mutations", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="longshot-pvp-adapter-") as name:
        temp = Path(name)
        run(args.cc, temp)
        if args.mutations:
            for mutation in MUTATIONS:
                run(args.cc, temp, mutation)


if __name__ == "__main__":
    main()
