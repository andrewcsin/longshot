"""(longshot) The engine's features as modules: host/features/<name>/, a folder each, holding the feature's host code and a
manifest of what it hooks, feature.toml. Built into the game as native code; the low tier of the Modding API Spec's mods
(section 8.3: a compiled mod declares its sites the same way), and what a feature PR changes is its own folder.

A manifest:

    summary = "The Insert menu's Text speed: dialogue's letters typed faster, or the page at once"

    [[hook]]                           # one per site the feature attaches to
    site = "textStep"                  # a site of nx2/sites/ (nx2/hooks.py)
    handler = "text_speed_step"        # int text_speed_step(Ctx *c, void *user), defined (not static) in the folder's C
    after = ["text-size"]              # optional: the features whose handlers on this site run first
    shares = ["camera-speed"]          # optional: other features with sites in this site's function, acknowledged there
                                       # (the audit stops on a pair neither acknowledges in a function they both hook)

The folder's C files are compiled into the game with the host's (nx2/build.py); the build writes features.c, the table
host/hook_sites.c attaches the handlers from (hos_feature_hooks), each site's in their order. A handler is attached only through
a manifest, so the manifests are the whole list of what the engine hooks.

The audit (`python -I nx2/features.py audit`, the build, tests/test_features.py), without the game, by the functions nx2/sites/
declares for each build (which the lift checks: nx2/hooks.py check_written). It stops on:
  - a manifest that is not valid, a site no file of nx2/sites/ names, a handler its folder's C does not define, or one two
    features define;
  - two features on one site with no order between them (`after`, either way), or orders that go round;
  - two features with sites in one function of a build, neither acknowledging the other there (a hook in that function
    naming the other in its `shares` or `after`): an acknowledgement holds for its own function only, so a second shared
    function is found again;
  - a feature's C that holds what the lift reads from host/*.c itself (ENTRY_HOOK_SYM, an HLE function): a feature reaches
    the game through its sites alone, and the lift does not read the features' folders;
  - two files of the features with one object name in the build.
It says, and does not stop on, a feature that hooks a function nx2/oot_patches.py's text patches still edit. And it prints the
hook map: for each build, each function hooked, its sites and the features on each, in their order.

What it does not see: two features (or a feature and other host code, a text patch, an entry hook) writing the same guest
memory or the same host state through different functions. That is the review's."""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
FEATURES_DIR = os.path.join(ROOT, "host", "features")
MANIFEST = "feature.toml"
PATCHES = os.path.join(HERE, "oot_patches.py")
GENERATED = "features.c"   # (in the build's folder: nx2/build.py)

NAME = re.compile(r"^(?=.{1,48}$)[a-z][a-z0-9]*(-[a-z0-9]+)*$")
C_NAME = re.compile(r"^[A-Za-z_][A-Za-z0-9_]{0,63}$")
KEYS = {"summary", "hook"}
HOOK_KEYS = {"site", "handler", "after", "shares"}
FOLDER_FILES = {"README.md"}   # (what host/features/ holds besides the features' folders)
OS_FILES = {"thumbs.db", "desktop.ini", ".ds_store"}   # (what a file browser leaves: not a feature, not a mistake)
# (what the lift reads from host/*.c itself, nx2/entry_hooks.py and nx2/standalone.py: in a feature folder it would not)
LIFT_MARKS = re.compile(r"^\s*ENTRY_HOOK_SYM|^void imp_\w+\(Ctx|^HLE\(", re.M)
COMMENTS = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)


class FeatureError(Exception):
    """manifests that are not valid, or an audit that stops: the build stops with it"""


class Hook:
    def __init__(self, feature, site, handler, after, shares=()):
        self.feature, self.site, self.handler, self.after, self.shares = feature, site, handler, after, list(shares)

    def __repr__(self):
        return "Hook(%s %s %s)" % (self.feature, self.site, self.handler)


class Feature:
    def __init__(self, name, folder, summary, hooks, sources):
        self.name, self.folder, self.summary, self.hooks, self.sources = name, folder, summary, hooks, sources


def strings(value):
    return isinstance(value, list) and all(isinstance(v, str) for v in value)


def defines(text, handler):
    """whether C text (its comments left out) defines `int handler(Ctx *c, void *user)` with external linkage (a static one
    does not link)"""
    text = COMMENTS.sub(" ", text)
    pat = re.compile(r"^(?P<pre>[^\n;{}]*)\bint\s+%s\s*\(\s*Ctx\s*\*\s*\w*\s*,\s*void\s*\*\s*\w*\s*\)\s*\{" % re.escape(handler),
                     re.M)
    return any("static" not in m.group("pre") for m in pat.finditer(text))


def parse(name, table, folder, where):
    """the Feature of one manifest (read by tomllib)"""
    if not NAME.match(name):
        raise FeatureError("%s: the folder's name %r: lower-case letters, digits and -, starting with a letter" % (where, name))
    bad = set(table) - KEYS
    if bad:
        raise FeatureError("%s: unknown keys %s" % (where, sorted(bad)))
    summary = table.get("summary")
    if not isinstance(summary, str) or not summary.strip():
        raise FeatureError("%s: no summary (one line: what the feature does for a player)" % where)
    hooks_in = table.get("hook", [])
    if not isinstance(hooks_in, list):
        raise FeatureError("%s: hook: [[hook]] tables" % where)
    sources = sorted(os.path.join(folder, f) for f in os.listdir(folder) if f.endswith(".c"))
    text = "".join(open(p, encoding="utf-8").read() + "\n" for p in sources)
    mark = LIFT_MARKS.search(COMMENTS.sub(" ", text))
    if mark:
        raise FeatureError("%s: %r in the folder's C: the lift reads that from host/*.c alone, not from a feature "
                           "(a feature reaches the game through its sites)" % (where, mark.group(0).strip()))
    hooks = []
    for i, h in enumerate(hooks_in):
        label = "%s, hook %d" % (where, i + 1)
        if not isinstance(h, dict):
            raise FeatureError("%s: not a table" % label)
        bad = set(h) - HOOK_KEYS
        if bad:
            raise FeatureError("%s: unknown keys %s" % (label, sorted(bad)))
        site, handler, after, shares = h.get("site"), h.get("handler"), h.get("after", []), h.get("shares", [])
        if not isinstance(site, str) or not site:
            raise FeatureError("%s: no site" % label)
        if not isinstance(handler, str) or not C_NAME.match(handler):
            raise FeatureError("%s: handler: a C function's name" % label)
        if not strings(after):
            raise FeatureError("%s: after: a list of features' names" % label)
        if not strings(shares):
            raise FeatureError("%s: shares: a list of features' names" % label)
        if not defines(text, handler):
            raise FeatureError("%s: %s: no `int %s(Ctx *c, void *user) {` in %s's C (not static: the build's table calls it)"
                               % (label, handler, handler, name))
        if any(x.site == site for x in hooks):
            raise FeatureError("%s: a second hook on %s (one handler a site and feature)" % (label, site))
        hooks.append(Hook(name, site, handler, list(after), list(shares)))
    return Feature(name, folder, summary.strip(), hooks, sources)


def load(folder=None):
    """{name: Feature} of host/features/, in name order; stops with every manifest that is not valid"""
    import tomllib
    folder = folder or FEATURES_DIR
    out, errors = {}, []
    for f in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        path = os.path.join(folder, f)
        where = "host/features/%s" % f
        if f.startswith(".") or f.lower() in OS_FILES:
            continue
        if not os.path.isdir(path):
            if f not in FOLDER_FILES:
                errors.append("%s: a file beside the features' folders (a feature is a folder)" % where)
            continue
        manifest = os.path.join(path, MANIFEST)
        if not os.path.isfile(manifest):
            errors.append("%s: no %s" % (where, MANIFEST))
            continue
        try:
            with open(manifest, "rb") as fh:
                out[f] = parse(f, tomllib.load(fh), path, where + "/" + MANIFEST)
        except tomllib.TOMLDecodeError as e:
            errors.append("%s/%s: %s" % (where, MANIFEST, e))
        except FeatureError as e:
            errors.append(str(e))
    if errors:
        raise FeatureError("features that are not valid (host/features/, nx2/features.py):\n  " + "\n  ".join(errors))
    return out


def patch_functions(path=None):
    """the functions nx2/oot_patches.py's text patches name (f_<address> in its text): those they may edit"""
    path = path or PATCHES
    if not os.path.isfile(path):
        return set()
    return {int(a, 16) for a in re.findall(r"\bf_([0-9a-f]{8})\b", open(path, encoding="utf-8").read())}


def site_order(features, site):
    """the hooks on a site in the order they run: each after the features its `after` names, otherwise by feature name.
    Returns (hooks, errors)"""
    on = {f.name: h for f in features.values() for h in f.hooks if h.site == site}
    errors = []
    before = {n: set() for n in on}   # (n runs after each of before[n])
    for n, h in on.items():
        for a in h.after:
            if a == n:
                errors.append("%s: after names itself on %s" % (n, site))
            elif a not in features:
                errors.append("%s: after names %s on %s, which is no feature" % (n, a, site))
            elif a not in on:
                errors.append("%s: after names %s on %s, which does not hook %s" % (n, a, site, site))
            else:
                before[n].add(a)
    order, left = [], dict(before)
    while left:
        ready = sorted(n for n, b in left.items() if not b & set(left))
        if not ready:
            errors.append("%s: the orders of %s go round" % (site, ", ".join(sorted(left))))
            order += sorted(left)
            break
        order.append(ready[0])
        del left[ready[0]]
    # (each pair must be ordered by the declarations, not by the names: else the order is an accident)
    reach = {n: set() for n in on}
    for n in order:
        for a in before[n]:
            reach[n] |= {a} | reach[a]
    names = sorted(on)
    for i, a in enumerate(names):
        for b in names[i + 1:]:
            if a not in reach[b] and b not in reach[a]:
                errors.append("%s: %s and %s both hook it with no order between them (after, in one of the two)"
                              % (site, a, b))
    return [on[n] for n in order], errors


def audit(features, sites, patched=frozenset()):
    """(errors, warnings, hook map) of the features over the sites ({name: hooks.Declared}). The map: {build: {function:
    [(site, [feature, ...])]}}"""
    errors, warnings = [], []
    handlers = {}
    for f in features.values():
        for h in f.hooks:
            for x in h.shares:
                if x == f.name:
                    errors.append("%s: shares names itself on %s" % (f.name, h.site))
                elif x not in features:
                    errors.append("%s: shares names %s on %s, which is no feature" % (f.name, x, h.site))
            if h.site not in sites:
                errors.append("%s: hooks %s, which no file of nx2/sites/ names" % (f.name, h.site))
            if h.handler in handlers and handlers[h.handler] != f.name:
                errors.append("%s: the handler %s is %s's too (one name in the game: they would not link)"
                              % (f.name, h.handler, handlers[h.handler]))
            handlers.setdefault(h.handler, f.name)
    used = sorted({h.site for f in features.values() for h in f.hooks if h.site in sites})
    ordered = {}
    for site in used:
        hs, errs = site_order(features, site)
        errors += errs
        ordered[site] = [h.feature for h in hs]
    hooks_on = {}   # (site: the hooks on it)
    for f in features.values():
        for h in f.hooks:
            hooks_on.setdefault(h.site, []).append(h)
    hook_map = {}
    for site in used:
        for build, (_, function) in sites[site].builds.items():
            hook_map.setdefault(build, {}).setdefault(function, []).append((site, ordered[site]))
    for build, functions in sorted(hook_map.items()):
        for function, on in sorted(functions.items()):
            names = sorted({n for _, fs in on for n in fs})
            # (acknowledged here: a hook of one of the two on a site of this function names the other)
            related = set()
            for site, fs in on:   # (two on one site: the order rule above holds them, through any chain of `after`)
                related |= {(x, y) for x in fs for y in fs}
            for site, _ in on:
                for h in hooks_on.get(site, []):
                    for x in h.after + h.shares:
                        related |= {(h.feature, x), (x, h.feature)}
            for i, a in enumerate(names):
                for b in names[i + 1:]:
                    if (a, b) not in related:
                        errors.append("%s and %s both hook f_%08x (build %s: %s), neither acknowledging the other there "
                                      "(shares or after, on one of their hooks in it)" % (a, b, function, build[:12],
                                                              ", ".join(s for s, _ in on)))
            if function in patched:
                warnings.append("f_%08x (build %s), hooked by %s, is named by nx2/oot_patches.py's text patches too"
                                % (function, build[:12], ", ".join(names)))
    return errors, warnings, hook_map


def map_lines(hook_map, sites):
    lines = []
    for build, functions in sorted(hook_map.items()):
        lines.append("hook map, build %s:" % build[:12])
        for function, on in sorted(functions.items()):
            for site, names in on:
                lines.append("  f_%08x  %-24s %-5s  %s" % (function, site, sites[site].when, ", ".join(names)))
    return lines or ["hook map: no feature hooks a site"]


def checked(folder=None, sites_folder=None, patches=None):
    """the features, audited; stops (FeatureError) when the audit does. Returns (features, ordered hooks, warnings, map)"""
    import hooks
    features = load(folder)
    try:
        sites = hooks.catalogue(sites_folder)
    except hooks.SiteError as e:
        raise FeatureError(str(e)) from None
    errors, warnings, hook_map = audit(features, sites, patch_functions(patches))
    seen = {}
    host_dir = os.path.dirname(os.path.abspath(folder or FEATURES_DIR))
    for p in sorted(os.path.join(host_dir, f) for f in os.listdir(host_dir) if f.endswith(".c")) + sources(features):
        o = object_name(p, folder)
        if o in seen:
            errors.append("%s and %s: one object name in the build, %s" % (seen[o], os.path.relpath(p, host_dir), o))
        seen.setdefault(o, os.path.relpath(p, host_dir))
    if errors:
        raise FeatureError("the features' audit (nx2/features.py):\n  " + "\n  ".join(errors))
    table = []
    for site in sorted({h.site for f in features.values() for h in f.hooks}):
        table += site_order(features, site)[0]
    return features, table, warnings, map_lines(hook_map, sites)


def sources(features):
    """the features' C files, to compile with the host's"""
    return [p for f in features.values() for p in f.sources]


def object_name(path, features_dir=None):
    """(nx2/build.py) a host source's object's name: host_<file>.o; a feature's, host_<feature>__<file>.o, the feature's
    name with _ for - (two features may each have a file of one name; NAME keeps the names apart: no -- and no - at an end)"""
    folder = os.path.dirname(os.path.abspath(path))
    if os.path.normcase(os.path.dirname(folder)) == os.path.normcase(os.path.abspath(features_dir or FEATURES_DIR)):
        return "host_%s__%s.o" % (os.path.basename(folder).replace("-", "_"), os.path.basename(path)[:-2])
    return "host_" + os.path.basename(path)[:-2] + ".o"


def c_text(table):
    decls = "".join("int %s(Ctx *c, void *user);\n" % h for h in sorted({h.handler for h in table}))
    rows = "".join('    {"%s", "%s", %s},\n' % (h.site, h.feature, h.handler) for h in table)
    return ("/* Generated by nx2/features.py from host/features/<name>/feature.toml: the features' handlers, each site's in their order,\n"
            "   which host/hook_sites.c attaches. Do not edit. */\n"
            '#include "hook_sites.h"\n%s\nconst hos_feature_hook hos_feature_hooks[] = {\n%s    {0, 0, 0}\n};\n' % (decls, rows))


def write_c(out_dir, table):
    """features.c in out_dir, written only when it changes (as a new file put in place: a build folder may hold hard links)"""
    path = os.path.join(out_dir, GENERATED)
    text = c_text(table)
    if os.path.isfile(path) and open(path, encoding="utf-8").read() == text:
        return path
    tmp = path + ".new"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    os.replace(tmp, path)
    return path


def main():
    sys.path.insert(0, HERE)
    if sys.argv[1:] != ["audit"]:
        sys.exit("python -I nx2/features.py audit")
    try:
        features, table, warnings, lines = checked()
    except FeatureError as e:
        sys.exit(str(e))
    print("%d features, %d hooks" % (len(features), len(table)))
    print("\n".join(lines))
    for w in warnings:
        print("warning: " + w)


if __name__ == "__main__":
    main()
