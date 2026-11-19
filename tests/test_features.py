"""(longshot) The engine's features as modules, nx2/features.py, game-free: host/features/<name>/, a manifest each, and the
audit that keeps what they hook from conflicting.

  - the manifests: a valid one read; each kind of mistake refused, named (an unknown key, no summary, a folder's bad name,
    a file beside the folders, a folder with no manifest, a hook with no site or a bad handler, two hooks of one feature on
    one site, a handler its folder's C does not define, defines static or names only in a comment, what the lift reads from
    host/*.c itself in a feature's C); a file browser's own files and dotfiles left alone;
  - the audit, over made-up features and sites: features on one site run in the order `after` gives (a chain of three too),
    and with no order between two of them the audit stops; orders that go round, and an `after` naming itself, no feature,
    or one not on the site, stop it; a site no file of nx2/sites/ names, and a handler two features define, stop it; two
    features with sites in one function stop it unless a hook of one, in that function, acknowledges the other (`shares`
    or `after`), and an acknowledgement in one function does not hold in another, nor in another game build; a `shares`
    naming no feature stops it; a hooked function the text patches name is a warning; the hook map lists each function's
    sites and their features in order;
  - the objects: a feature's file named by its folder, a host file by itself;
  - the table the build writes (features.c): each site's handlers in their order, written again only when it changes and
    then as a new file (a hard link to an older one, as a pack's work folder holds, keeps its own); compiled with
    host/hook_sites.c and the a64_sites.c nx2/hooks.py writes, the handlers attach before main and run in the table's order;
  - the tree's own host/features/: audited clean, each feature's C named in the build (nx2/build.py compiles them, writes
    the table, stops on the audit, and names a feature's objects by its folder).

    python -I -B tests/test_features.py [--cc gcc]
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "nx2"))
import features  # noqa: E402
import hooks  # noqa: E402

B = "0123456789abcdef0123456789abcdef01234567"   # (a made-up game build)
B2 = "fedcba9876543210fedcba9876543210fedcba98"   # (another)
HANDLER = "int %s(Ctx *c, void *user) {\n    (void)c; (void)user;\n    return 0;\n}\n"
TREES = []   # (the temporary folders made: removed at the end)


def fail(msg):
    raise SystemExit("features: " + msg)


def site_file(address, function, when="after", other=None):
    """a site's file in build B (and, with other = (address, function), in B2)"""
    text = ('when = "%s"\nsignature = ["d503201f"]\n[builds.%s]\naddress = "%#x"\nfunction = "%#x"\n'
            % (when, B, address, function))
    if other:
        text += '[builds.%s]\naddress = "%#x"\nfunction = "%#x"\n' % ((B2,) + other)
    return text


# alpha (in both builds) and beta share f_80001000; gamma is f_80002000's (an entry site); delta is in f_80003000 in B but in f_80001000 in B2
SITES = {"alpha": site_file(0x80001010, 0x80001000, other=(0x80001010, 0x80001000)), "beta": site_file(0x80001020, 0x80001000),
         "gamma": site_file(0x80002000, 0x80002000, "entry"),
         "delta": site_file(0x80003010, 0x80003000, other=(0x80001030, 0x80001000))}


def manifest(summary="does a thing", hooks_=()):
    """hooks_: (site, handler, after, shares) each"""
    text = 'summary = "%s"\n' % summary
    for site, handler, after, shares in hooks_:
        text += '\n[[hook]]\nsite = "%s"\nhandler = "%s"\n' % (site, handler)
        if after:
            text += "after = [%s]\n" % ", ".join('"%s"' % a for a in after)
        if shares:
            text += "shares = [%s]\n" % ", ".join('"%s"' % x for x in shares)
    return text


def feature(hooks_=(), c=None, summary="does a thing"):
    """a made-up feature's files: its manifest and a C file defining its handlers (c: that file's text instead). hooks_:
    (site, handler[, after[, shares]]) each"""
    full = [tuple(h) + ((),) * (4 - len(h)) for h in hooks_]
    text = c if c is not None else "".join(HANDLER % h[1] for h in full)
    return {"feature.toml": manifest(summary, full), "main.c": '#include "hook_sites.h"\n' + text}


def tree(feats, sites=None, patches=""):
    """a temporary folder with features/ (feats: {name: {file: text}}, a None file a file only), sites/ and a patch file"""
    d = tempfile.mkdtemp(prefix="features-")
    TREES.append(d)
    os.makedirs(os.path.join(d, "features"))
    for name, files in feats.items():
        path = os.path.join(d, "features", name)
        if files is None:   # (a file beside the folders)
            open(path, "w").close()
            continue
        os.makedirs(path)
        for f, text in files.items():
            with open(os.path.join(path, f), "w", encoding="utf-8") as fh:
                fh.write(text)
    os.makedirs(os.path.join(d, "sites"))
    for name, text in (SITES if sites is None else sites).items():
        with open(os.path.join(d, "sites", name + ".toml"), "w", encoding="utf-8") as f:
            f.write(text)
    with open(os.path.join(d, "patches.py"), "w", encoding="utf-8") as f:
        f.write(patches)
    return d


def run(feats, **kw):
    d = tree(feats, **kw)
    return features.checked(os.path.join(d, "features"), os.path.join(d, "sites"), os.path.join(d, "patches.py"))


def stops(feats, expect, **kw):
    try:
        run(feats, **kw)
    except features.FeatureError as e:
        if expect not in str(e):
            fail("stopped, but not for %r: %s" % (expect, e))
        return str(e)
    fail("not stopped (expected: %s)" % expect)


def check_manifests():
    feats, table, warnings, lines = run({"speed": feature([("alpha", "speed_step")])})
    f = feats["speed"]
    if (f.summary, [(h.site, h.handler, h.after, h.shares) for h in f.hooks]) != ("does a thing",
                                                                                   [("alpha", "speed_step", [], [])]):
        fail("a valid manifest read wrong: %r" % vars(f))
    if [os.path.basename(p) for p in features.sources(feats)] != ["main.c"]:
        fail("a feature's C files not found: %r" % features.sources(feats))
    one = feature([("alpha", "a_step")])
    commented = "/* int a_step(Ctx *c, void *user) { return 0; } */\n// int a_step(Ctx *c, void *user) {\n"
    cases = [
        ({"x": dict(one, **{"feature.toml": one["feature.toml"] + 'colour = "red"\n'})}, "unknown keys ['colour']"),
        ({"x": dict(one, **{"feature.toml": one["feature.toml"].replace('summary = "does a thing"', 'summary = " "')})},
         "no summary"),
        ({"Bad_Name": one}, "the folder's name 'Bad_Name'"),
        ({"a--b": one}, "the folder's name 'a--b'"),
        ({"ab-": one}, "the folder's name 'ab-'"),
        ({"x": one, "notes.txt": None}, "a file beside the features' folders"),
        ({"x": {"main.c": ""}}, "no feature.toml"),
        ({"x": dict(one, **{"feature.toml": manifest(hooks_=[("", "a_step", (), ())])})}, "no site"),
        ({"x": dict(one, **{"feature.toml": manifest(hooks_=[("alpha", "a-step", (), ())])})}, "handler: a C function's name"),
        ({"x": feature([("alpha", "a_step"), ("alpha", "b_step")])}, "a second hook on alpha"),
        ({"x": feature([("alpha", "a_step")], c="int other_step(Ctx *c, void *user) { return 0; }\n")},
         "no `int a_step(Ctx *c, void *user) {`"),
        ({"x": feature([("alpha", "a_step")], c="static int a_step(Ctx *c, void *user) { return 0; }\n")},
         "no `int a_step(Ctx *c, void *user) {`"),
        ({"x": feature([("alpha", "a_step")], c=commented)}, "no `int a_step(Ctx *c, void *user) {`"),
        ({"x": feature([("alpha", "a_step")], c=HANDLER % "a_step" + "ENTRY_HOOK_SYM(memcpy)\n")}, "'ENTRY_HOOK_SYM'"),
        ({"x": feature([("alpha", "a_step")], c=HANDLER % "a_step" + "void imp_nnFoo(Ctx *c) {}\n")}, "'void imp_nnFoo(Ctx'"),
        ({"x": feature([("alpha", "a_step")], c=HANDLER % "a_step" + "HLE(nnBar)\n")}, "'HLE('"),
    ]
    for feats_, expect in cases:
        stops(feats_, expect)
    run({"x": one, ".git": None, "Thumbs.db": None, "desktop.ini": None, "README.md": None})   # (left alone)
    run({"x": feature([("alpha", "a_step")], c="/* ENTRY_HOOK_SYM(memcpy) is host/'s */\n" + HANDLER % "a_step")})
    e = stops({"x": dict(one, **{"feature.toml": one["feature.toml"] + "x = 1\n"}), "y": {"main.c": ""}}, "unknown keys")
    if "no feature.toml" not in e:
        fail("not every bad manifest is named at once: %s" % e)
    print("ok   manifests: a valid one read; %d kinds of mistake refused, every bad one named; OS files left alone"
          % len(cases))


def check_audit():
    a = lambda after=(), shares=(): feature([("alpha", "a_step", after, shares)])   # noqa: E731
    b = lambda after=(), shares=(): feature([("alpha", "b_step", after, shares)])   # noqa: E731
    feats, table, warnings, lines = run({"one": a(), "two": b(["one"])})
    if [(h.site, h.feature) for h in table] != [("alpha", "one"), ("alpha", "two")] or warnings:
        fail("two features on one site, ordered: %r %r" % (table, warnings))
    feats, table, _, lines = run({"one": a(["two"]), "two": b()})
    if [h.feature for h in table] != ["two", "one"]:
        fail("the order `after` gives is not the order they run in: %r" % table)
    if not any("f_80001000" in ln and "alpha" in ln and ln.rstrip().endswith("two, one") for ln in lines):
        fail("the hook map does not list the site and its features in order: %r" % lines)
    # (a chain: three after two after one, each naming only the one before: ordered through it)
    c = feature([("alpha", "c_step", ["two"])])
    _, table, _, _ = run({"one": a(), "two": b(["one"]), "three": c})
    if [h.feature for h in table] != ["one", "two", "three"]:
        fail("a chain of orders: %r" % table)
    stops({"one": a(), "two": b()}, "alpha: one and two both hook it with no order between them")
    stops({"one": a(["two"]), "two": b(["three"]), "three": feature([("alpha", "c_step", ["one"])])}, "go round")
    stops({"one": a(["one"])}, "after names itself")
    stops({"one": a(["nobody"])}, "after names nobody on alpha, which is no feature")
    stops({"one": a(["two"]), "two": feature([("gamma", "b_step")])}, "which does not hook alpha")
    stops({"one": feature([("epsilon", "a_step")])}, "hooks epsilon, which no file of nx2/sites/ names")
    stops({"one": feature([("alpha", "x_step")]), "two": feature([("gamma", "x_step")])},
          "the handler x_step is one's too")
    # (two sites in one function, f_80001000: alpha and beta)
    beta = lambda shares=(): feature([("beta", "b_step", (), shares)])   # noqa: E731
    stops({"one": a(), "two": beta()}, "one and two both hook f_80001000")
    for one_, two_ in ((a(shares=["two"]), beta()), (a(), beta(shares=["one"]))):
        run({"one": one_, "two": two_})   # (acknowledged on either side)
    stops({"one": a(shares=["nobody"])}, "shares names nobody on alpha, which is no feature")
    stops({"one": a(shares=["one"])}, "shares names itself")
    run({"one": a(), "two": feature([("gamma", "b_step")])})   # (other functions: nothing to acknowledge)
    # (an acknowledgement holds where it is made: one and two meet in f_80001000 (alpha, beta: acknowledged there) and in
    # f_80004000 (epsilon, zeta: not): stopped, naming the second function alone)
    sites = dict(SITES, epsilon=site_file(0x80004010, 0x80004000), zeta=site_file(0x80004020, 0x80004000))
    one = feature([("alpha", "a_step", (), ["two"]), ("epsilon", "c_step")])
    e = stops({"one": one, "two": feature([("beta", "b_step"), ("zeta", "d_step")])},
              "one and two both hook f_80004000", sites=sites)
    if "f_80001000" in e:
        fail("an acknowledgement in f_80001000 did not hold there: %s" % e)
    run({"one": one, "two": feature([("beta", "b_step"), ("zeta", "d_step", (), ["one"])])}, sites=sites)
    # (another build: delta is in f_80003000 in B, alone, but in f_80001000 in B2, beside alpha)
    stops({"one": a(), "two": feature([("delta", "d_step")])}, "build fedcba987654")
    run({"one": a(), "two": feature([("delta", "d_step", (), ["one"])])})
    _, _, warnings, _ = run({"one": a()}, patches="TEXT_HEAD = 'void f_80001000(Ctx *c) {'\n")
    if not warnings or "f_80001000" not in warnings[0] or "one" not in warnings[0]:
        fail("a hooked function the text patches name is not warned of: %r" % warnings)
    print("ok   audit: orders kept (chains too) and required, cycles and bad names refused, shared functions acknowledged"
          " where they meet (per function, per build) or refused, text patches warned of")


def check_objects():
    fd = os.path.join(ROOT, "host", "features")
    cases = ((os.path.join(fd, "text-speed", "text_speed.c"), "host_text_speed__text_speed.o"),
             (os.path.join(fd, "a-b", "c.c"), "host_a_b__c.o"),
             (os.path.join(ROOT, "host", "nn_vi.c"), "host_nn_vi.c"[:-2] + ".o"),
             (os.path.join(ROOT, "host", "posix", "prof.c"), "host_prof.o"))
    for path, want in cases:
        if features.object_name(path) != want:
            fail("object_name(%s) is %s, not %s" % (path, features.object_name(path), want))
    print("ok   objects: a feature's file named by its folder, a host file by itself")


RUN_FIXTURE = r'''#include <stdio.h>
#include <stdlib.h>
#include "hook_sites.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
extern volatile unsigned char *const a64_site_bytes[];
static int order[8], n;
int two_step(Ctx *c, void *user) { (void)c; (void)user; order[n++] = 2; return 0; }
int one_step(Ctx *c, void *user) { (void)c; (void)user; order[n++] = 1; return 0; }
int three_step(Ctx *c, void *user) { (void)c; (void)user; order[n++] = 3; return 0; }
int main(void) {
    Ctx c;
    CHECK(*a64_site_bytes[0] == 1 && *a64_site_bytes[1] == 1);   /* both sites attached before main */
    CHECK(hos_site_call(&c, 0) == 0 && n == 2 && order[0] == 2 && order[1] == 1);   /* alpha: two, then one */
    n = 0;
    CHECK(hos_site_call(&c, 1) == 0 && n == 1 && order[0] == 3);
    printf("PASS\n");
    return 0;
}
'''


def check_table(cc):
    feats = {"one": feature([("alpha", "one_step", ["two"])]), "two": feature([("alpha", "two_step")]),
             "three": feature([("gamma", "three_step")])}
    _, table, _, _ = run(feats)
    text = features.c_text(table)
    rows = [ln.strip() for ln in text.split("\n") if ln.strip().startswith('{"')]
    if rows != ['{"alpha", "two", two_step},', '{"alpha", "one", one_step},', '{"gamma", "three", three_step},']:
        fail("the table's rows: %r" % rows)
    with tempfile.TemporaryDirectory(prefix="features-c-") as d:
        path = features.write_c(d, table)
        stamp = os.stat(path).st_mtime_ns
        os.utime(path, ns=(stamp - 10 ** 9, stamp - 10 ** 9))
        features.write_c(d, table)
        if os.stat(path).st_mtime_ns != stamp - 10 ** 9 or os.path.exists(path + ".new"):
            fail("features.c was written again with nothing changed (every build would compile it)")
        linked = os.path.join(d, "linked.c")   # (a pack's work folder holds the base's files as hard links)
        os.link(path, linked)
        features.write_c(d, table[:1])
        if open(linked, encoding="utf-8").read() != text:
            fail("features.c was written in place: a hard link to it (the base's file) changed too")
        os.remove(linked)
        features.write_c(d, table)
        with open(os.path.join(d, "hos.h"), "w", encoding="utf-8") as f:
            f.write("#pragma once\n#include <stdint.h>\ntypedef struct { uint64_t x[32]; } Ctx;\n")
        for name in ("hook_sites.h", "hook_sites.c"):
            shutil.copy(os.path.join(ROOT, "host", name), d)
        made = [hooks.Site(i, n, "after", [], 0, "main", None, None, "") for i, n in enumerate(("alpha", "gamma"))]
        sites_c = hooks.write(d, made)
        with open(os.path.join(d, "fixture.c"), "w", encoding="utf-8") as f:
            f.write(RUN_FIXTURE)
        exe = os.path.join(d, "fixture.exe")
        r = subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", os.path.join(d, "fixture.c"),
                            os.path.join(d, "hook_sites.c"), sites_c, path, "-o", exe], capture_output=True, text=True)
        if r.returncode:
            fail("the table does not compile with host/hook_sites.c:\n%s" % r.stderr[-1500:])
        r = subprocess.run([exe], capture_output=True, text=True)
        if r.returncode:
            fail("the table's handlers: %s" % (r.stderr or r.stdout).strip())
    print("ok   table: each site's handlers in their order, written only when it changes and then as a new file, attached"
          " before main and run so")


def check_tree():
    try:
        feats, table, warnings, lines = features.checked()
    except features.FeatureError as e:
        fail(str(e))
    if not feats:
        fail("host/features/ has no feature")
    sites = hooks.catalogue()
    for f in feats.values():
        if not f.sources:
            fail("host/features/%s has no C" % f.name)
    used = {h.site for h in table}
    if not used <= set(sites):
        fail("hooks on sites nx2/sites/ lacks: %s" % sorted(used - set(sites)))
    build = open(os.path.join(ROOT, "nx2", "build.py"), encoding="utf-8").read()
    for needed, why in (("features.checked()", "the build does not audit the features"),
                        ("features.sources(feats)", "the build does not compile the features' C"),
                        ("features.write_c(out, feat_table)", "the build does not write the handlers' table"),
                        ("os.path.join(obj_dir, features.object_name(s))", "the build names the features' objects by their file alone")):
        if needed not in build:
            fail("nx2/build.py: %s (%s)" % (why, needed))
    print("ok   tree: %d features, %d hooks, audited clean%s; the build compiles and audits them"
          % (len(feats), len(table), " (%d warnings)" % len(warnings) if warnings else ""))


RUN_ALL_ARGS = ["--cc", "gcc"]


def main():
    import argparse
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    try:
        check_manifests()
        check_audit()
        check_objects()
        check_table(a.cc)
        check_tree()
    finally:
        for d in TREES:
            shutil.rmtree(d, ignore_errors=True)
    print("PASS: features: the manifests, the audit and the handlers' table")


if __name__ == "__main__":
    main()
