"""The third_party rule (CONTRIBUTING.md): third_party/'s parts are unmodified upstream copies, with their notices in each
part's PROVENANCE.md. A change goes in a new folder with its own provenance note, not into a part.

    python -I scripts/check_third_party.py [--root <checkout>]
        every part's files against the tree-sha256 line its PROVENANCE.md ends with; a part with no PROVENANCE.md, or a note
        with no tree-sha256 line, fails too. A part that differs is named, with the files changed since its note was
    python -I scripts/check_third_party.py --base <ref>
        also: a pull request that changes files of a part without changing that part's PROVENANCE.md fails (against the merge
        base of <ref> and HEAD)
    python -I scripts/check_third_party.py --update [<part> ...]
        writes the tree-sha256 lines again (all parts, or the ones named), for a deliberate refresh from upstream: say what
        changed in the note in the same commit
    python -I scripts/check_third_party.py --upstream [<part> ...]
        downloads each part's upstream archive, where its note names one (upstream: <url>, upstream-sha256: <hex>,
        upstream-root: <folder in the archive>; local: <file> for a file of ours), checks the archive's SHA-256 and compares
        the kept files with the archive's byte for byte. A part with no archive line is skipped with a notice. A part of
        vendored Rust crates names its Cargo.lock instead (upstream-crates: <lock, from the checkout's root>,
        upstream-crates-dir: <folder in the part>): each crate's .crate is downloaded from crates.io, checked against the
        lock's checksum, and its files compared with <folder>/<name>-<version>/ (cargo vendor's .cargo-checksum.json
        aside, whose "package" must be that checksum)

A part of vendored crates is also checked without the network: its folder holds exactly the lock's crates, each with the
lock's checksum in its .cargo-checksum.json.

The tree hash: SHA-256 over the part's files but its own PROVENANCE.md, in the order of their paths (relative, with /), each
as its path, whether it is executable, its size and its bytes. Files the repository ignores (build output such as
a64emit.dll, __pycache__) are not part of it. Standard library only; no game data is involved.
"""
import argparse
import hashlib
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # (python -I leaves the script's folder off the path)
import helpers  # noqa: E402

NOTE = "PROVENANCE.md"
RULE = ("Don't modify third_party/: its parts are unmodified upstream copies with their notices in PROVENANCE.md. Add a new "
        "folder and a provenance note instead (CONTRIBUTING.md). For a deliberate refresh from upstream, change the part's "
        "PROVENANCE.md to say so and run python -I scripts/check_third_party.py --update <part>.")
TREE = re.compile(r"^tree-sha256: ([0-9a-f]{64})[ \t]*$", re.M)
FIELD = re.compile(r"^(upstream|upstream-sha256|upstream-root|upstream-crates|upstream-crates-dir|local): *(\S.*?)[ \t]*$",
                   re.M)
CRATES_IO = "https://static.crates.io/crates/%s/%s-%s.crate"
LOCK_PACKAGE = re.compile(r'^\[\[package\]\]\nname = "([^"]+)"\nversion = "([^"]+)"\n(?:source = "([^"]+)"\n)?'
                          r'(?:checksum = "([0-9a-f]{64})"\n)?', re.M)
VENDOR_CHECKSUM = ".cargo-checksum.json"


def git(root, *args):
    try:
        out = subprocess.run(["git", *args], cwd=root, capture_output=True, text=True, encoding="utf-8")
    except OSError:
        return None
    return out.stdout if out.returncode == 0 else None


def parts(root):
    tp = os.path.join(root, "third_party")
    return sorted(n for n in os.listdir(tp) if os.path.isdir(os.path.join(tp, n)) and not n.startswith("."))


def ignored(root, paths):
    """The paths (relative to root, with /) .gitignore leaves out: by its rules alone, tracked or not"""
    if not paths or git(root, "rev-parse", "--show-toplevel") is None:
        return set()
    # (-z and bytes, both ways: text mode on Windows adds a \r to each path, and without -z git quotes a non-ASCII one;
    # neither matches a rule, so an ignored file would be hashed with the part)
    out = subprocess.run(["git", "check-ignore", "--no-index", "-z", "--stdin"], cwd=root,
                         input="".join(p + "\0" for p in paths).encode("utf-8"), capture_output=True)
    return set(out.stdout.decode("utf-8").split("\0")) - {""}


def files(root, part):
    """[(path in the part, absolute path)] of its files, PROVENANCE.md at its top left out"""
    top = os.path.join(root, "third_party", part)
    found = []
    for d, dirs, names in os.walk(top):
        dirs[:] = sorted(x for x in dirs if x != "__pycache__")
        for n in names:
            full = os.path.join(d, n)
            rel = os.path.relpath(full, top).replace(os.sep, "/")
            if rel != NOTE and not n.endswith(".pyc"):
                found.append((rel, full))
    skip = ignored(root, ["third_party/%s/%s" % (part, rel) for rel, _ in found])
    return sorted(((rel, full) for rel, full in found if "third_party/%s/%s" % (part, rel) not in skip), key=lambda f: f[0])


def tree_hash(root, part):
    h = hashlib.sha256()
    for rel, full in files(root, part):
        with open(full, "rb") as f:
            data = f.read()
        executable = os.access(full, os.X_OK) and os.name != "nt"
        h.update(b"%s\0%s\0%d\0" % (rel.encode("utf-8"), b"x" if executable else b"-", len(data)))
        h.update(data)
    return h.hexdigest()


def note_path(root, part):
    return os.path.join(root, "third_party", part, NOTE)


def read_note(root, part):
    try:
        with open(note_path(root, part), encoding="utf-8") as f:
            return f.read()
    except OSError:
        return None


def recorded(text):
    m = TREE.findall(text or "")
    return m[-1] if m else None


def changed_files(root, part):
    """The part's files changed since the commit that last changed its note (and not committed yet), when git can say"""
    last = git(root, "log", "-1", "--format=%H", "--", "third_party/%s/%s" % (part, NOTE))
    if not last or not last.strip():
        return []
    out = git(root, "diff", "--name-only", last.strip(), "--", "third_party/%s" % part) or ""
    new = git(root, "ls-files", "--others", "--exclude-standard", "--", "third_party/%s" % part) or ""
    return sorted(set(out.split()) | set(new.split()))


def fields_of(text):
    fields = {}
    for k, v in FIELD.findall(text or ""):
        fields.setdefault(k, []).append(v)
    return fields


def locked_crates(root, lock):
    """[(name, version, checksum)] of a Cargo.lock's crates.io crates (its own packages, with no source, left out)"""
    with open(os.path.join(root, lock), encoding="utf-8") as f:
        text = f.read()
    out = []
    for name, version, source, checksum in LOCK_PACKAGE.findall(text):
        if source:
            if not source.startswith("registry+https://github.com/rust-lang/crates.io-index") or not checksum:
                raise ValueError("%s: %s %s is not a crates.io crate with a checksum" % (lock, name, version))
            out.append((name, version, checksum))
    return out


def crate_problems(root, part, fields):
    """A part of vendored crates against its lock, without the network: the same crates, each its checksum"""
    import json
    lock, folder = fields["upstream-crates"][0], fields.get("upstream-crates-dir", ["vendor"])[0].strip("/")
    try:
        want = {"%s-%s" % (n, v): c for n, v, c in locked_crates(root, lock)}
    except (OSError, ValueError) as e:
        return ["third_party/%s: %s" % (part, e)]
    top = os.path.join(root, "third_party", part, folder)
    have = sorted(d for d in os.listdir(top) if os.path.isdir(os.path.join(top, d))) if os.path.isdir(top) else []
    out = ["third_party/%s/%s/%s is not a crate of %s" % (part, folder, d, lock) for d in have if d not in want]
    out += ["third_party/%s/%s has no %s, which %s names (cargo vendor --versioned-dirs)" % (part, folder, d, lock)
            for d in sorted(want) if d not in have]
    for d in have:
        if d in want:
            try:
                with open(os.path.join(top, d, VENDOR_CHECKSUM), encoding="utf-8") as f:
                    package = json.load(f).get("package")
            except (OSError, ValueError):
                package = None
            if package != want[d]:
                out.append("third_party/%s/%s/%s: its %s says %s, %s's checksum is %s"
                           % (part, folder, d, VENDOR_CHECKSUM, package, lock, want[d]))
    return out


def check(root):
    problems = []
    for part in parts(root):
        text = read_note(root, part)
        if text is None:
            problems.append("third_party/%s has no %s: every part says where it comes from. %s" % (part, NOTE, RULE))
            continue
        want = recorded(text)
        if want is None:
            problems.append("third_party/%s/%s has no tree-sha256 line (python -I scripts/check_third_party.py --update %s)"
                            % (part, NOTE, part))
            continue
        fields = fields_of(text)
        if "upstream-crates" in fields:
            problems += crate_problems(root, part, fields)
        have = tree_hash(root, part)
        if have != want:
            names = changed_files(root, part)
            problems.append("third_party/%s differs from its note (tree-sha256 %s, recorded %s)%s. %s"
                            % (part, have, want, ": " + ", ".join(names) if names else "", RULE))
    return problems


def check_base(root, base):
    mb = git(root, "merge-base", base, "HEAD")
    if not mb:
        return ["no merge base of %s and HEAD (fetch it first)" % base]
    changed = set((git(root, "diff", "--name-only", mb.strip(), "--", "third_party") or "").split())
    by_part = {}
    for path in changed:
        bits = path.split("/")
        if len(bits) >= 3:
            by_part.setdefault(bits[1], set()).add("/".join(bits[2:]))
    return ["third_party/%s changed (%s) and its %s did not. %s" % (part, ", ".join(sorted(names)), NOTE, RULE)
            for part, names in sorted(by_part.items()) if NOTE not in names]


def update(root, which):
    for part in which or parts(root):
        text = read_note(root, part)
        if text is None:
            raise SystemExit("third_party/%s has no %s: write one first (where it comes from, its version and licence)"
                             % (part, NOTE))
        line = "tree-sha256: %s" % tree_hash(root, part)
        body = TREE.sub("", text).rstrip("\n")
        helpers.write_text(note_path(root, part), body + "\n\n" + line + "\n")
        print("third_party/%s: %s" % (part, line))


def upstream(root, which, fetch=None):
    fetch = fetch or helpers.read_url
    problems = []
    for part in which or parts(root):
        fields = fields_of(read_note(root, part))
        if "upstream-crates" in fields:
            problems += upstream_crates(root, part, fields, fetch)
            continue
        if "upstream" not in fields or "upstream-sha256" not in fields:
            print("third_party/%s: no upstream archive in its note, skipped" % part)
            continue
        url, want = fields["upstream"][0], fields["upstream-sha256"][0].lower()
        prefix = fields.get("upstream-root", [""])[0].strip("/")
        data = fetch(url)
        if hashlib.sha256(data).hexdigest() != want:
            problems.append("third_party/%s: %s is not the archive its note names (sha256 %s, want %s)"
                            % (part, url, hashlib.sha256(data).hexdigest(), want))
            continue
        archive = helpers.archive_files(data)
        ours = set(fields.get("local", []))
        differ = []
        for rel, full in files(root, part):
            if rel in ours:
                continue
            with open(full, "rb") as f:
                mine = f.read()
            theirs = archive.get((prefix + "/" if prefix else "") + rel)
            if theirs is None:
                differ.append(rel + " (not in the archive)")
            elif theirs != mine:
                differ.append(rel)
        if differ:
            problems.append("third_party/%s differs from upstream %s: %s. %s" % (part, url, ", ".join(differ), RULE))
        else:
            print("third_party/%s: the same as %s" % (part, url))
    return problems


def upstream_crates(root, part, fields, fetch):
    """Each vendored crate against crates.io's .crate: its SHA-256 the lock's checksum, its files the same bytes"""
    problems = crate_problems(root, part, fields)
    if problems:
        return problems
    folder = fields.get("upstream-crates-dir", ["vendor"])[0].strip("/")
    ours = set(fields.get("local", []))
    crates = locked_crates(root, fields["upstream-crates"][0])
    inside = set()
    for name, version, checksum in crates:
        d = "%s-%s" % (name, version)
        url = CRATES_IO % (name, name, version)
        data = fetch(url)
        if hashlib.sha256(data).hexdigest() != checksum:
            problems.append("third_party/%s: %s is not the crate the lock names (sha256 %s, want %s)"
                            % (part, url, hashlib.sha256(data).hexdigest(), checksum))
            continue
        archive = helpers.archive_files(data, d + "/")
        mine = {}
        for rel, full in helpers.walk_files(os.path.join(root, "third_party", part, folder, d)):
            if rel != VENDOR_CHECKSUM:
                with open(full, "rb") as f:
                    mine[rel] = f.read()
        inside |= {"%s/%s/%s" % (folder, d, rel) for rel in mine} | {"%s/%s/%s" % (folder, d, VENDOR_CHECKSUM)}
        differ = sorted(r for r in mine if archive.get(r) != mine[r])
        # (cargo vendor leaves out a crate's .gitignore and .gitattributes files, and .cargo-ok)
        missing = sorted(r for r in archive if r not in mine and r != ".cargo-ok"
                         and r.rsplit("/", 1)[-1] not in (".gitignore", ".gitattributes"))
        if differ or missing:
            problems.append("third_party/%s/%s/%s differs from %s: %s. %s" % (
                part, folder, d, url, ", ".join([r + (" (not in the crate)" if r not in archive else "") for r in differ] +
                                                 [r + " (left out)" for r in missing])[:2000], RULE))
    stray = [rel for rel, _ in files(root, part) if rel not in inside and rel not in ours]
    if stray:
        problems.append("third_party/%s: %s neither a vendored crate's nor a local file of its note. %s"
                        % (part, ", ".join(stray[:20]), RULE))
    if not problems:
        print("third_party/%s: the %d crates of %s, the same as crates.io's" % (part, len(crates), fields["upstream-crates"][0]))
    return problems


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--root", default=helpers.ROOT)
    p.add_argument("--base")
    p.add_argument("--update", nargs="*")
    p.add_argument("--upstream", nargs="*")
    a = p.parse_args(argv)
    root = os.path.abspath(a.root)
    if a.update is not None:
        update(root, a.update)
        return 0
    problems = upstream(root, a.upstream) if a.upstream is not None else check(root)
    if a.base:
        problems += check_base(root, a.base)
    for line in problems:
        print("error: " + line, file=sys.stderr)
    if not problems:
        print("third_party: %d parts checked" % len(a.upstream or parts(root)) if a.upstream is not None
              else "third_party: %d parts as their notes say" % len(parts(root)))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
