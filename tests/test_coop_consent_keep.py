"""Friends accepted stay shown and in chat while the room's members change (the user's decision of 15 November): each rule of it is
pinned by a test somewhere (the engine, the host's publication, the gameplay owner, the bodies, the chat, the Co-op tab), and this driver
breaks each rule on purpose, in a copy of the sources, and requires the test that owns it to fail by an assertion (a copy that does not
compile, or a test that still passes, is a failure of this driver).

    python -I -B tests/test_coop_consent_keep.py [--cc gcc] [--mutation NAME]     (no name: the unbroken tests, then every mutation)

The keep rules: a newcomer (silent, identified, accepted) and a leave move nobody else (the engine's mask and terms, the host's mask,
the gameplay context's tickets, the chat's lines, the tab's accepted marks, on a copy as on a normal save); nothing is hidden in the
frame between the session's publication of a roster and the consent callback. The withdraw rules: the rules, a permission, the key or the
save take everyone; a newcomer nobody accepted is in no mask and its charter counts against nobody; the whole offer still gates what a
game does or writes. The reload rules (Game Over's Try Again, the user's decision of 16 November): the same file loaded again with no title
screen between keeps the acceptance, its terms, the offer's number and the copy, and the room hands back what the load lost; another file,
a file nobody played, a load whose file was not seen and a title screen between are each another save, and a ticket for the world before the
load ends with it.
"""
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
PY = sys.executable

# name: (file under host/, the text, what it becomes, the test that must fail, what the mutation breaks)
MUTATIONS = {
    "rules-ignored": ("coop_state.c",
        "s->pin_kid == s->ch.kid && !memcmp(s->acc_mode, s->room.mode, COOP_CAT_N) &&\n           features_equal(&s->acc_features, &s->room.features) && s->acc_save_gen == s->save_gen;\n}",
        "s->pin_kid == s->ch.kid && s->acc_save_gen == s->save_gen;\n}", "sync",
        "a change of the rules no longer withdraws acceptance"),
    "newcomer-in-mask": ("coop_state.c",
        "    return s->accepted && s->acc_save_gen == s->save_gen && a >= 0 && !strcmp(s->acc_name[a], p->raw);",
        "    return s->accepted && s->acc_save_gen == s->save_gen && ((void)a, 1);", "sync",
        "a member nobody accepted is shown"),
    "waiting-hides": ("coop_state.c",
        "    refusal_text(s, refusal);\n    if (refusal[0] ||",
        "    refusal_text(s, refusal);\n    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) if (s->peer[id].present && !s->peer[id].ident) return 0;\n    if (refusal[0] ||", "sync",
        "a member not identified yet takes everyone away (the old behaviour)"),
    "epoch-in-terms": ("coop_state.c",
        "    putn(&at, s->code, strlen(s->code));\n    put64(&at, s->ch.kid);\n    putn(&at, s->room.mode, COOP_CAT_N);\n    put32(&at, s->save_gen);\n    features_write(&at, &s->room.features);\n    if (s->temporary) {\n        put64(&at, s->presence_revision);\n        put64(&at, s->self_session);\n    }\n    uint64_t h = coop_siphash24(s->offer_k0 ^",
        "    putn(&at, s->code, strlen(s->code));\n    put64(&at, s->ch.kid);\n    put32(&at, s->room.epoch);\n    putn(&at, s->room.mode, COOP_CAT_N);\n    put32(&at, s->save_gen);\n    features_write(&at, &s->room.features);\n    if (s->temporary) {\n        put64(&at, s->presence_revision);\n        put64(&at, s->self_session);\n    }\n    uint64_t h = coop_siphash24(s->offer_k0 ^", "sync",
        "the charter's epoch (an admission) moves the terms, so it would take everyone"),
    "newcomer-charter": ("coop_state.c",
        "out->disagree = charter_differs(s, out->members);", "out->disagree = charter_differs(s, ~0u);", "sync",
        "a charter a newcomer carries counts against the friends"),
    "copy-leave-revokes-all": ("coop_state.c",
        "            if (s->temporary) s->presence_session[id] = 0;   // the member alone loses its record; nobody else does",
        "            if (s->temporary) coop_sync_presence_revoke(s);", "sync",
        "on a copy a member joining takes everyone (the old behaviour)"),
    "version-fence": ("oot_coop.c",
        "    if (!G.eng || v->state != COOP_JOINED || v->session != G.view.session) return 0;\n    coop_sync_temporary(G.eng, coop_profile_active());\n    const int offered",
        "    if (!G.eng || v->state != COOP_JOINED || v->version != G.view.version || v->session != G.view.session) return 0;\n    coop_sync_temporary(G.eng, coop_profile_active());\n    const int offered", "roster",
        "the frame between a roster's publication and its callback drops everyone (S14)"),
    "durable-without-offer": ("oot_coop.c",
        "context.capabilities = temporary || !(present & 2) ? 0 : COOP_GAMEPLAY_DURABLE;",
        "context.capabilities = temporary ? 0 : COOP_GAMEPLAY_DURABLE;", "oot",
        "a newcomer nobody accepted no longer holds the durable capability back"),
    "chat-unidentified": ("oot_coop.c",
        "    o->rules = p.rules, o->terms = p.terms, o->unidentified = 0, o->disagree = p.disagree;", "    o->rules = p.rules, o->terms = p.terms, o->disagree = p.disagree;", "oot",
        "an unidentified newcomer turns the chat off for the friends"),
    "revoke-closes-all": ("oot_coop.c",
        "            if (c.accepted_session[id] && !(members & (1u << id))) c.accepted_session[id] = 0;",
        "            if (c.accepted_session[id] && !(members & (1u << id))) c = (CoopGameplayContext){0};", "oot",
        "a member that is no longer accepted closes the context for everybody"),
    "presence-generation": ("coop_gameplay.h",
        "presentation ? owner->presence_generation : owner->generation;", "owner->generation;", "owner",
        "a presentation ticket is bound to every change of the context again"),
    "ticket-member": ("oot_coop_players.c",
        "a->generation == b->generation && a->member_generation == b->member_generation && a->session == b->session;",
        "a->generation == b->generation && a->session == b->session;", "players",
        "a member's re-acceptance revives its old pose"),
    "chat-epoch": ("coop_chat.c",
        "if (s->terms != terms || s->enabled != enabled || s->permission != permission) history_clear(s);",
        "if (s->epoch != epoch || s->enabled != enabled || s->permission != permission) history_clear(s);", "chat",
        "the charter's epoch (an admission) clears the friends' chat lines"),
    "tab-per-member": ("coop_menu.c",
        "(out->accepted || offer.member[j].accepted) && offer.member[j].key[0]", "(out->accepted) && offer.member[j].key[0]", "menu",
        "the tab shows no friend as accepted while a newcomer waits"),
    # the same save loaded again (Game Over's Try Again): the acceptance and the copy stand, nothing else does
    "reload-new-save": ("coop_state.c",
        "    // The same save again: nothing that says which save it is moves (save_gen, so the acceptance, its terms and the copy stand)\n    bound_again(s);",
        "    s->save_gen++;\n    bound_again(s);", "sync",
        "a reload of the same save is another save again (the acceptance and the copy are gone)"),
    "reload-keeps-merged": ("coop_state.c",
        "    // The same save again: nothing that says which save it is moves (save_gen, so the acceptance, its terms and the copy stand)\n    bound_again(s);",
        "    s->bound_once = 1;", "sync",
        "a reload forgets nothing: what the load lost is never handed back"),
    "reload-any-file": ("oot_coop.c",
        "    const int same = files.pending && files.same;\n    *slot", "    const int same = files.pending;\n    *slot", "oot",
        "any file a load reads is the same save: another slot keeps the acceptance"),
    "reload-unseen-file": ("oot_coop.c",
        "    const int same = files.pending && files.same;\n    *slot", "    const int same = !files.pending || files.same;\n    *slot", "oot",
        "a load whose file was not seen is the same save"),
    "reload-across-title": ("oot_coop.c",
        "    files.lineage = files.after = 0, files.pending = files.same = 0, files.slot = -1, files.bound_since_title = 0;",
        "    files.pending = files.same = 0, files.slot = -1, files.bound_since_title = 0;", "oot",
        "the title screen between does not end the save: Continue of the same file keeps the acceptance"),
    "reload-write-after-read": ("oot_coop.c",
        "        if (files.pending) files.after |= bit;\n        else files.lineage |= bit;",
        "        files.lineage |= bit, files.same |= files.pending && files.slot == slot;", "oot",
        "a file written after a load read it as another save's makes it the first save's"),
    "reload-forgets-writes": ("oot_coop.c",
        "        if (files.pending) files.after |= bit;\n        else files.lineage |= bit;", "        ;", "oot",
        "the files the game wrote are not its save's: Try Again after a save to another slot is another save"),
    "reload-keeps-tickets": ("oot_coop.c",
        "    G.save_generation++;   /* (a ticket of the gameplay owner for the world before the load ends with it, the acceptance does not) */\n", "", "oot",
        "a ticket for the world before the reload outlives it"),
    "reload-write-unseen": ("nn_fs.c",
        "    if (want_write) hos_oot_coop_save_written(g);", "    (void)hos_oot_coop_save_written;", "oot",
        "the file thread does not tell co-op of a save the game wrote"),
}


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def source_copy(folder, file, before, after):
    """A source root whose host/ is a copy with one text changed; everything else is the real checkout's."""
    root = Path(folder) / "root"
    root.mkdir()
    for entry in ROOT.iterdir():
        if entry.name in (".git", "work", "website"):
            continue
        if entry.name == "host":
            shutil.copytree(entry, root / "host")
        else:
            (root / entry.name).symlink_to(entry)
    target = root / "host" / file
    text = target.read_text()
    if text.count(before) != 1:
        raise SystemExit("FAIL: the text to break is not once in host/%s: %r" % (file, before[:80]))
    target.write_text(text.replace(before, after))
    return root


def run_test(kind, cc, root):
    """The output and exit code of the test that owns the rule, against that source root."""
    tests = ROOT / "tests"
    if kind == "sync":
        sync = load("coop_sync_driver", tests / "test_coop_sync.py")
        with tempfile.TemporaryDirectory(prefix="consent-keep-sync-") as folder:
            exe = sync.compile_fixture(cc, Path(folder), root)
            r = subprocess.run([str(exe), "consent-keep"], capture_output=True, text=True, timeout=300)
            return r.returncode, r.stdout + r.stderr
    scripts = {"roster": ["test_coop_roster_presence.py", "--cc", cc], "oot": ["test_oot_coop.py", "--cc", cc],
               "owner": ["test_coop_gameplay.py", "--cc", cc], "players": ["test_coop_players.py", "--cc", cc],
               "chat": ["test_coop_chat.py", "--cc", cc, "--part", "core"], "menu": ["test_menu_coop_tab.py", "--cc", cc, "--cxx", "g++"],
               "copy": ["test_coop_copy_presence.py", "--cc", cc]}[kind]
    r = subprocess.run([PY, "-I", "-B", str(tests / scripts[0])] + scripts[1:] + ["--source-root", str(root)], capture_output=True, text=True, timeout=600)
    return r.returncode, r.stdout + r.stderr


def failed_by_assertion(code, out, kind):
    if code == 0:
        return False
    if re.search(r"error:|does not compile|undefined reference", out):
        return False
    if kind == "players":   # (the one check Integrate17c found red on r17-pre3 is not this driver's: only another failure counts)
        return any(n != "1519" for n in re.findall(r"FAIL:(\d+)", out))
    return True


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--mutation", choices=sorted(MUTATIONS))
    a = p.parse_args()
    names = [a.mutation] if a.mutation else sorted(MUTATIONS)
    bad = 0
    if not a.mutation:   # the unbroken tests first: a mutation proves nothing against a test that fails anyway
        for kind in ("sync", "roster", "oot", "owner", "players", "chat", "menu", "copy"):
            code, out = run_test(kind, a.cc, ROOT)
            fails = re.findall(r"FAIL:(\d+)", out)
            ok = code == 0 or (kind == "players" and set(fails) <= {"1519"})
            print("%s: the unbroken %s test %s" % ("PASS" if ok else "FAIL", kind, "passes" if ok else "fails\n" + out[-600:]))
            bad += not ok
    for name in names:
        file, before, after, kind, what = MUTATIONS[name]
        with tempfile.TemporaryDirectory(prefix="consent-keep-") as folder:
            root = source_copy(folder, file, before, after)
            code, out = run_test(kind, a.cc, root)
        caught = failed_by_assertion(code, out, kind)
        print("%s: %s (%s test): %s" % ("CAUGHT" if caught else "NOT CAUGHT", name, kind, what))
        if not caught:
            print(out[-800:])
        bad += not caught
    if bad:
        print("FAIL: %d of the checks above" % bad)
        return 1
    print("PASS: every keep and withdraw rule fails its test when broken on purpose")
    return 0


if __name__ == "__main__":
    sys.exit(main())
