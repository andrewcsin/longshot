"""Go to friend and the maker's Room rules page between players already accepted (the second step of the user's decision of 15 November: what stands on
the room's terms and on one friend does not wait for the whole room). Each rule of it is pinned by a test somewhere (the engine's terms, the host's
publication, the gameplay owner, the Go to friend state machine, the Co-op tab), and this driver breaks each rule on purpose, in a copy of the sources,
and requires the test that owns it to fail by an assertion (a copy that does not compile, or a test that still passes, is a failure of this driver).

    python -I -B tests/test_coop_consent_relax.py [--cc gcc] [--mutation NAME]     (no name: the unbroken tests, then every mutation)

The relax rules: a newcomer (not heard of yet, silent, identified, accepted) and a leave of another member move neither the terms this player holds, nor
the temporary capability (Go to friend), nor the journey's ticket, nor the maker's Room rules page; the durable capability and the offer's numbers still go
with the whole offer. The withdraw rules: the rules, a permission, the key or the save, no acceptance, a refused room, and the friend's own binding still end
a journey and the terms; progress, pools and downloads (not touched here) still need the whole room.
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

# name: (file under the checkout, the text, what it becomes, the test that must fail, what the mutation breaks)
MUTATIONS = {
    "offer-terms-wait": ("host/coop_state.c",
        "    o->terms = terms_granted(s);",
        "    o->terms = waiting || o->unidentified ? 0 : terms_granted(s);", "sync",
        "a member that has not said who it is yet takes the terms of the offer"),
    "terms-without-acceptance": ("host/coop_state.c",
        "    } else if (!terms_accepted(s) || mode != COOP_ROOM_COOP || s->copy != 1 || s->copy_gen != s->save_gen) {",
        "    } else if (mode != COOP_ROOM_COOP || s->copy != 1 || s->copy_gen != s->save_gen) {", "sync",
        "a player that accepted nothing has terms (and a changed rule does not take them)"),
    "copy-terms-without-acceptance": ("host/coop_state.c",
        "        if (!presence_terms_ok(s)) return 0;\n    } else if",
        "        if (0) return 0;\n    } else if", "sync",
        "a copy has terms before its player accepted to see and talk"),
    "warp-whole-offer": ("host/oot_coop_warp.c",
        "    if (!offer.terms) return \"Accept this room and its rules first.\";",
        "    if (!offer.terms || !offer.accepted) return \"Accept this room and its rules first.\";", "warp",
        "Go to friend waits for the whole offer again"),
    "warp-needs-offer-made": ("host/oot_coop_warp.c",
        "(void)hos_oot_coop_offer(&offer);",
        "if (!hos_oot_coop_offer(&offer)) return \"Accept this room and its rules first.\";", "warp",
        "Go to friend refuses in the first seconds of a newcomer, when there is no offer yet"),
    "temporary-needs-whole": ("host/oot_coop.c",
        "        if ((!temporary && coop_feature_present(&offer.rules, COOP_RULE_WARP, &warp) && warp == 1) ||",
        "        if ((!temporary && (present & 2) && coop_feature_present(&offer.rules, COOP_RULE_WARP, &warp) && warp == 1) ||", "oot",
        "the temporary capability of a normal save (Go to friend) waits for the whole offer again"),
    "revoke-drops-temporary": ("host/oot_coop.c",
        "        const unsigned drop = (!whole || coop_profile_active() ? COOP_GAMEPLAY_DURABLE : 0) |",
        "        const unsigned drop = (!whole || coop_profile_active() ? COOP_GAMEPLAY_DURABLE | COOP_GAMEPLAY_TEMPORARY : 0) |", "oot",
        "the session thread takes Go to friend's capability when a newcomer or an admission changes the whole offer"),
    "revoke-keeps-durable": ("host/oot_coop.c",
        "(!whole || coop_profile_active() ? COOP_GAMEPLAY_DURABLE : 0)",
        "(coop_profile_active() ? COOP_GAMEPLAY_DURABLE : 0)", "oot",
        "a newcomer nobody accepted no longer takes the durable capability"),
    "travel-every-change": ("host/coop_gameplay.h",
        "        if ((((old->capabilities ^ context->capabilities) & COOP_GAMEPLAY_TEMPORARY) || terms_moved) && owner->travel_generation != UINT64_MAX)",
        "        if (owner->travel_generation != UINT64_MAX)", "owner",
        "a journey's ticket ends with every change of the context again (a newcomer, an admission, the area)"),
    "travel-terms-unbound": ("host/coop_gameplay.h",
        "old->room_session != context->room_session || old->terms != context->terms || old->save_generation",
        "old->room_session != context->room_session || old->save_generation", "owner",
        "a journey survives a change of the rules, a permission or the key"),
    "travel-member-unbound": ("host/coop_gameplay.h",
        "(presentation || slot == COOP_GAMEPLAY_TRAVEL) && member",
        "presentation && member", "owner",
        "a journey's ticket survives its friend's binding ending and coming back"),
    "temporary-needs-offer": ("host/coop_gameplay.h",
        "(!(context->capabilities & COOP_GAMEPLAY_DURABLE) || (context->offer && context->rules_epoch));",
        "(!(context->capabilities & (COOP_GAMEPLAY_TEMPORARY | COOP_GAMEPLAY_DURABLE)) || (context->offer && context->rules_epoch));", "owner",
        "the temporary capability needs the whole offer's number again"),
    "view-terms-whole": ("host/coop_menu.c",
        "out->terms = offer.terms;",
        "out->terms = offer.accepted ? offer.terms : 0;", "menu",
        "the tab's view carries the terms only while the whole offer is accepted"),
    "rules-readonly-whole": ("gpu/vk/vk_menu.cpp",
        "(!coop_now.remedies || !coop_now.terms)",
        "(!coop_now.remedies || !coop_now.accepted)", "menu",
        "the maker's Room rules page is read only while a newcomer waits"),
    "chat-rows-whole": ("gpu/vk/vk_menu.cpp",
        "case kCoopMute: return v.terms != 0;",
        "case kCoopMute: return v.accepted != 0;", "menu",
        "the Chat and Mute rows hide while a newcomer waits"),
    "friends-whole-offer": ("gpu/vk/vk_menu.cpp",
        "if (v.state != HOS_COOP_STATE_JOINED || !v.terms) return 0;",
        "if (v.state != HOS_COOP_STATE_JOINED || !v.accepted) return 0;", "menu",
        "the Go to friend row waits for the whole offer"),
    "friend-arm-ignores-terms": ("gpu/vk/vk_menu.cpp",
        "&& v.terms == coop_friend_terms;",
        ";", "menu",
        "a changed rule between the two presses no longer cancels the journey"),
}


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def source_copy(folder, file, before, after):
    """A source root whose one file (under host/ or gpu/vk/) is a copy with one text changed; everything else is the real checkout's."""
    root = Path(folder) / "root"
    root.mkdir()
    parts = Path(file).parts
    for entry in ROOT.iterdir():
        if entry.name in (".git", "work", "website"):
            continue
        if entry.name == parts[0] and len(parts) > 2:   # gpu/vk/x.cpp: gpu and gpu/vk are made of links but the file
            gpu = root / entry.name
            gpu.mkdir()
            for sub in entry.iterdir():
                if sub.name == parts[1]:
                    vk = gpu / sub.name
                    vk.mkdir()
                    for leaf in sub.iterdir():
                        if leaf.name == parts[2]:
                            shutil.copy2(leaf, vk / leaf.name)
                        else:
                            (vk / leaf.name).symlink_to(leaf)
                else:
                    (gpu / sub.name).symlink_to(sub)
        elif entry.name == parts[0]:                    # host/x.c: host is a copy
            shutil.copytree(entry, root / entry.name)
        else:
            (root / entry.name).symlink_to(entry)
    target = root / file
    text = target.read_text()
    if text.count(before) != 1:
        raise SystemExit("FAIL: the text to break is not once in %s: %r" % (file, before[:80]))
    target.write_text(text.replace(before, after))
    return root


def run_test(kind, cc, root):
    """The output and exit code of the test that owns the rule, against that source root."""
    tests = ROOT / "tests"
    if kind == "sync":
        sync = load("coop_sync_driver", tests / "test_coop_sync.py")
        with tempfile.TemporaryDirectory(prefix="consent-relax-sync-") as folder:
            exe = sync.compile_fixture(cc, Path(folder), root)
            r = subprocess.run([str(exe), "consent-relax"], capture_output=True, text=True, timeout=300)
            return r.returncode, r.stdout + r.stderr
    scripts = {"oot": ["test_oot_coop.py", "--cc", cc], "owner": ["test_coop_gameplay.py", "--cc", cc],
               "warp": ["test_oot_coop_warp.py", "--cc", cc], "progress": ["test_coop_gameplay_progress.py", "--cc", cc],
               "menu": ["test_menu_coop_tab.py", "--cc", cc, "--cxx", "g++"]}[kind]
    r = subprocess.run([PY, "-I", "-B", str(tests / scripts[0])] + scripts[1:] + ["--source-root", str(root)], capture_output=True, text=True, timeout=600)
    return r.returncode, r.stdout + r.stderr


def failed_by_assertion(code, out):
    if code == 0:
        return False
    return not re.search(r"error:|does not compile|undefined reference", out)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--mutation", choices=sorted(MUTATIONS))
    a = p.parse_args()
    names = [a.mutation] if a.mutation else sorted(MUTATIONS)
    bad = 0
    if not a.mutation:   # the unbroken tests first: a mutation proves nothing against a test that fails anyway
        for kind in ("sync", "oot", "owner", "warp", "progress", "menu"):
            code, out = run_test(kind, a.cc, ROOT)
            ok = code == 0
            print("%s: the unbroken %s test %s" % ("PASS" if ok else "FAIL", kind, "passes" if ok else "fails\n" + out[-600:]))
            bad += not ok
    for name in names:
        file, before, after, kind, what = MUTATIONS[name]
        with tempfile.TemporaryDirectory(prefix="consent-relax-") as folder:
            root = source_copy(folder, file, before, after)
            code, out = run_test(kind, a.cc, root)
        caught = failed_by_assertion(code, out)
        print("%s: %s (%s test): %s" % ("CAUGHT" if caught else "NOT CAUGHT", name, kind, what))
        if not caught:
            print(out[-800:])
        bad += not caught
    if bad:
        print("FAIL: %d of the checks above" % bad)
        return 1
    print("PASS: every relax and withdraw rule fails its test when broken on purpose")
    return 0


if __name__ == "__main__":
    sys.exit(main())
